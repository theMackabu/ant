#include <stddefer.h>
#include "regex_internal.h"

bool str_buf_append(char **buf, size_t *len, size_t *cap, const char *data, size_t n) {
  if (n == 0) return true;
  if (*len + n >= *cap) {
    size_t new_cap = (*len + n + 1) * 2;
    char *nb = (char *)realloc(*buf, new_cap);
    if (!nb) return false;
    *buf = nb;
    *cap = new_cap;
  }
  memcpy(*buf + *len, data, n);
  *len += n;
  return true;
}

typedef struct {
  ant_value_t value;
  const char *ptr;
  ant_offset_t len;
  bool is_func;
  bool is_template;
} string_replacement_t;

typedef struct {
  ant_value_t str;
  const char *ptr;
  size_t len;
  bool detached;
} string_subject_t;

static __attribute__((always_inline)) inline ant_value_t emit_str_replacement(
  ant_t *js, const string_replacement_t *repl, const string_subject_t *subject,
  size_t pos, size_t position, size_t match_len,
  char **buf, size_t *buf_len, size_t *buf_cap
) {
  if (__builtin_expect(!repl->is_func && !repl->is_template, 1))
    return str_buf_append(buf, buf_len, buf_cap, repl->ptr, (size_t)repl->len) ? Ant_Value_Undefined : js_mkerr(js, "oom");

  if (repl->is_func) {
    ant_value_t matched = subject->detached
      ? js_mkstr(js, subject->ptr + pos, match_len)
      : js_mkstr_byte_range(js, subject->ptr, (ant_offset_t)pos, (ant_offset_t)match_len);
    ant_value_t cb_args[3] = { matched, Ant_Value_FromNumber((double)position), subject->str };
    ant_value_t r = sv_vm_call(js->vm, js, repl->value, Ant_Value_Undefined, cb_args, 3, NULL, Ant_Value_Undefined);
    if (vtype(r) == kTypeError) return r;

    ant_value_t r_str = js_template_to_string(js, r);
    if (is_err(r_str)) return r_str;

    ant_offset_t rlen, roff = vstr(js, r_str, &rlen);
    if (!str_buf_append(buf, buf_len, buf_cap, (const char *)(uintptr_t)roff, rlen)) return js_mkerr(js, "oom");
    return Ant_Value_Undefined;
  }

  bool ok = repl_template(&(repl_template_t){
    .repl = repl->ptr, .repl_len = (size_t)repl->len,
    .matched = subject->ptr + pos, .matched_len = match_len,
    .str = subject->ptr, .str_len = subject->len,
    .position = pos, .tail = pos + match_len,
    .buf = buf, .buf_len = buf_len, .buf_cap = buf_cap,
  });
  return ok ? Ant_Value_Undefined : js_mkerr(js, "oom");
}

typedef struct {
  utf16_pos_t cursor;
  size_t units;
  size_t at;
} string_position_t;

static inline size_t string_position_at(string_position_t *position, const string_subject_t *subject, size_t pos) {
  if (!subject->detached) return utf16_pos_units(&position->cursor, pos);
  position->units += utf16_strlen(subject->ptr + position->at, pos - position->at);
  position->at = pos;
  return position->units;
}

static __attribute__((always_inline)) inline ant_value_t string_replace_needle(
  ant_t *js, const string_replacement_t *replacement, const string_subject_t *source,
  const char *needle, size_t needle_len, bool replace_all
) {
  const string_replacement_t repl = *replacement;
  const string_subject_t subject = *source;
  const char *match = Ant_RegExp_Find(subject.ptr, subject.len, needle, needle_len);
  if (!match) return subject.str;

  size_t cap = subject.len + (size_t)repl.len + 256, len = 0, pos = 0;
  char *buf = malloc(cap);
  defer { free(buf); }
  if (!buf) return js_mkerr(js, "oom");

  string_position_t position = {0};
  if (repl.is_func && !subject.detached) utf16_pos_init(&position.cursor, subject.ptr, (ant_offset_t)subject.len);

  for (; match; match = Ant_RegExp_Find(subject.ptr + pos, subject.len - pos, needle, needle_len)) {
    size_t match_pos = (size_t)(match - subject.ptr);
    if (!str_buf_append(&buf, &len, &cap, subject.ptr + pos, match_pos - pos)) return js_mkerr(js, "oom");
    ant_value_t err = emit_str_replacement(
      js, &repl, &subject, match_pos,
      repl.is_func ? string_position_at(&position, &subject, match_pos) : 0, needle_len, &buf, &len, &cap
    );
    if (is_err(err)) return err;

    pos = match_pos + needle_len;
    if (!replace_all) break;
  }

  if (!str_buf_append(&buf, &len, &cap, subject.ptr + pos, subject.len - pos)) return js_mkerr(js, "oom");
  return js_mkstr(js, buf, len);
}

static ant_value_t string_replace_between_units(
  ant_t *js, const string_replacement_t *repl, const string_subject_t *subject, bool replace_all
) {
  size_t cap = subject->len + (size_t)repl->len + 256, len = 0, pos = 0, position = 0;
  char *buf = malloc(cap);
  defer { free(buf); }
  if (!buf) return js_mkerr(js, "oom");

  for (;;) {
    ant_value_t err = emit_str_replacement(js, repl, subject, pos, position, 0, &buf, &len, &cap);
    if (is_err(err)) return err;
    if (pos >= subject->len || !replace_all) break;

    size_t width = (size_t)utf8_char_len_at(subject->ptr, subject->len, pos);
    if (!str_buf_append(&buf, &len, &cap, subject->ptr + pos, width)) return js_mkerr(js, "oom");
    pos += width;
    position++;
  }

  if (!str_buf_append(&buf, &len, &cap, subject->ptr + pos, subject->len - pos)) return js_mkerr(js, "oom");
  return js_mkstr(js, buf, len);
}

static __attribute__((noinline, cold)) ant_value_t string_replace_on_units(
  ant_t *js, const string_replacement_t *repl, const string_subject_t *subject,
  const char *needle, size_t needle_len, bool replace_all
) {
  string_subject_t view = { .str = subject->str, .detached = true };
  char *units = wtf8_split_pairs_dup(subject->ptr, subject->len, &view.len);
  size_t split_len = 0;
  char *split_needle = units ? wtf8_split_pairs_dup(needle, needle_len, &split_len) : NULL;
  defer {
    free(split_needle);
    free(units);
  }
  if (!split_needle) return js_mkerr(js, "oom");

  view.ptr = units;
  ant_value_t result = needle_len
    ? string_replace_needle(js, repl, &view, split_needle, split_len, replace_all)
    : string_replace_between_units(js, repl, &view, replace_all);
  return result;
}

static ant_value_t string_replace_impl(ant_native_params_t, ant_value_t call_this, bool replace_all) {
  regexp_fast_t direct;
  if (
    nargs > 1 && vtype(call_this) == kTypeString && vtype(args[1]) == kTypeString &&
    regexp_fast_get_pristine(js, args[0], &direct) && (!replace_all || (direct.flags & REGEXP_FLAG_GLOBAL))
  ) return regexp_replace_fast_string(js, &direct, call_this, args[1]);

  const char *method_name = replace_all ? "replaceAll" : "replace";
  uint8_t this_type = vtype(call_this);
  if (this_type == kTypeUndefined || this_type == kTypeNull)
    return Ant_String_CoerceThis(js, call_this, method_name);

  ant_value_t search = nargs > 0 ? args[0] : Ant_Value_Undefined;
  ant_value_t replacement = nargs > 1 ? args[1] : Ant_Value_Undefined;

  if (is_object_type(search)) {
    regexp_fast_t fast;
    if (this_type == kTypeString && regexp_fast_get(js, search, REGEXP_FAST_PRISTINE, &fast)) {
      if (replace_all && !(fast.flags & REGEXP_FLAG_GLOBAL))
        return js_mkerr_typed(js, JS_ERR_TYPE, "String.prototype.replaceAll called with a non-global RegExp");
      return regexp_symbol_replace_impl(js, search, call_this, replacement, &fast);
    }
    if (replace_all) {
      ant_value_t global_status = regexp_require_global(js, search, "replaceAll");
      if (is_err(global_status)) return global_status;
    }
    
    bool called = false;
    ant_value_t call_args[2] = { call_this, replacement };
    
    ant_value_t result = maybe_call_symbol_method(js, search, js->sym.replace_sym, search, call_args, 2, &called);
    if (is_err(result)) return result;
    if (called) return result;
  }

  ant_value_t str = Ant_String_CoerceThis(js, call_this, method_name);
  if (is_err(str)) return str;

  search = js_template_to_string(js, search);
  if (is_err(search)) return search;

  string_replacement_t repl = { .value = replacement, .is_func = is_callable(replacement) };
  if (!repl.is_func) {
    repl.value = js_template_to_string(js, replacement);
    if (is_err(repl.value)) return repl.value;
    repl.ptr = (const char *)(uintptr_t)vstr(js, repl.value, &repl.len);
    repl.is_template = repl.len && memchr(repl.ptr, '$', (size_t)repl.len) != NULL;
  }

  ant_offset_t str_len, search_len;
  string_subject_t subject = { .str = str, .ptr = (const char *)(uintptr_t)vstr(js, str, &str_len) };
  const char *needle = (const char *)(uintptr_t)vstr(js, search, &search_len);
  subject.len = (size_t)str_len;

  bool astral = !str_is_ascii(subject.ptr) && wtf8_has_supplementary(subject.ptr, subject.len);
  if (astral && (search_len == 0 ? replace_all : wtf8_needle_splits_pairs(needle, (size_t)search_len)))
    return string_replace_on_units(js, &repl, &subject, needle, (size_t)search_len, replace_all);

  if (search_len == 0) return string_replace_between_units(js, &repl, &subject, replace_all);
  return replace_all
    ? string_replace_needle(js, &repl, &subject, needle, (size_t)search_len, true)
    : string_replace_needle(js, &repl, &subject, needle, (size_t)search_len, false);
}

ant_value_t builtin_string_replace(ant_params_t) {
  return string_replace_impl(js, args, nargs, call_this, false);
}

ant_value_t builtin_string_replaceAll(ant_params_t) {
  return string_replace_impl(js, args, nargs, call_this, true);
}
