#include <stddefer.h>
#include "regex_internal.h"

typedef struct {
  size_t *items;
  size_t len;
  size_t cap;
} regexp_ovector_list_t;

static __attribute__((noinline)) bool regexp_ovector_list_grow(regexp_ovector_list_t *list, size_t count) {
  size_t cap = list->cap ? list->cap * 2 : 64;
  while (cap < list->len + count) cap *= 2;
  size_t *items = realloc(list->items, cap * sizeof(*items));
  if (!items) return false;
  list->items = items;
  list->cap = cap;
  return true;
}

static inline bool regexp_ovector_list_push(
  regexp_ovector_list_t *list, const size_t *ovector, size_t count, size_t index
) {
  if (list->len + count + 1 > list->cap && !regexp_ovector_list_grow(list, count + 1)) return false;
  size_t *slot = list->items + list->len;
  memcpy(slot, ovector, count * sizeof(*ovector));
  slot[count] = index;
  list->len += count + 1;
  return true;
}

static __attribute__((noinline, cold)) bool regexp_out_units_exceeded(const regexp_out_t *out) {
  size_t units = out->ascii ? out->len : utf16_strlen(out->buf, out->len);
  return units > (size_t)ANT_STRING_MAX_LENGTH;
}

__attribute__((noinline, cold)) bool regexp_out_grow(repl_buf_t *sink, size_t needed) {
  regexp_out_t *out = (regexp_out_t *)sink;
  size_t limit = (out->ascii ? (size_t)ANT_STRING_MAX_LENGTH : REGEXP_OUT_MAX_BYTES) + 1;
  if (needed > limit) return false;
  size_t cap = needed > limit / 2 ? limit : needed * 2;
  char *buf = realloc(out->buf, cap);
  if (!buf) {
    out->alloc_failed = true;
    return false;
  }
  out->buf = buf;
  out->cap = cap;
  return true;
}

bool regexp_out_begin(ant_t *js, regexp_out_t *out, size_t need) {
  ant_regex_state_t *state = js->regex_state;
  if (need > (size_t)ANT_STRING_MAX_LENGTH + 1) need = (size_t)ANT_STRING_MAX_LENGTH + 1;
  *out = (regexp_out_t){ .cap = need };
  if (state->out_busy) {
    out->buf = malloc(need);
    return out->buf != NULL;
  }
  if (state->out_cap < need) {
    char *buf = realloc(state->out_buf, need);
    if (!buf) return false;
    state->out_buf = buf;
    state->out_cap = need;
  }
  state->out_busy = true;
  *out = (regexp_out_t){ .buf = state->out_buf, .cap = state->out_cap, .scratch = true };
  return true;
}

bool regexp_out_append(regexp_out_t *out, const char *data, size_t n) {
  if (n == 0) return true;
  if (out->len + n >= out->cap && !regexp_out_grow(&out->sink, out->len + n + 1)) return false;
  char *dst = out->buf + out->len;
  if (n <= 8) {
    for (size_t i = 0; i < n; i++) dst[i] = data[i];
  } else memcpy(dst, data, n);
  out->len += n;
  return true;
}

void regexp_out_end(ant_t *js, regexp_out_t *out) {
  ant_regex_state_t *state = js->regex_state;
  if (!out->scratch) free(out->buf);
  else if (out->cap > REGEXP_OUT_SCRATCH_MAX) {
    free(out->buf);
    state->out_buf = NULL;
    state->out_cap = 0;
  } else {
    state->out_buf = out->buf;
    state->out_cap = out->cap;
  }
  if (out->scratch) state->out_busy = false;
  out->buf = NULL;
}

static ant_value_t regexp_out_joined(ant_t *js, const regexp_out_t *out) {
  char *bytes;
  ant_value_t result = js_mkstr_utf8_reserve(js, out->len, &bytes);
  if (is_err(result)) return result;

  ant_flat_string_t *flat = ant_str_flat_ptr(result);
  flat->len = (ant_offset_t)Ant_RegExp_JoinPairs(out->buf, out->len, bytes);
  flat->bytes[flat->len] = '\0';
  return result;
}

ant_value_t regexp_out_finish(ant_t *js, regexp_out_t *out, const char *tail, size_t tail_len) {
  bool ok = regexp_out_append(out, tail, tail_len);
  if (ok && __builtin_expect(out->len > (size_t)ANT_STRING_MAX_LENGTH, 0)) ok = !regexp_out_units_exceeded(out);
  ant_value_t result = !ok
    ? regexp_out_error(js, out)
    : out->ascii ? js_mkstr_ascii(js, out->buf, out->len)
    : out->pairs && out->len ? regexp_out_joined(js, out)
    : js_mkstr(js, out->buf, out->len);
  regexp_out_end(js, out);
  return result;
}

static __attribute__((noinline)) bool regexp_replace_append_template(
  const regexp_fast_t *fast, const regexp_fast_scan_t *scan,
  const char *repl_ptr, size_t repl_len,
  const size_t *ovector, uint32_t ovcount, regexp_out_t *out
) {
  int capture_count = ovcount > 1 ? (int)(ovcount - 1) : 0;
  repl_capture_t captures_inline[REGEXP_INLINE_CAPTURES];
  repl_capture_t *captures = capture_count <= REGEXP_INLINE_CAPTURES
    ? captures_inline
    : malloc(sizeof(*captures) * (size_t)capture_count);
  if (!captures) {
    out->alloc_failed = true;
    return false;
  }

  for (int i = 0; i < capture_count; i++) {
    size_t capture_start = ovector[2 * (i + 1)];
    captures[i] = capture_start == ANT_REGEXP_UNSET
      ? (repl_capture_t){ NULL, 0 }
      : (repl_capture_t){ scan->str_ptr + capture_start, (size_t)(ovector[2 * (i + 1) + 1] - capture_start) };
  }

  size_t start = ovector[0];
  regexp_named_ctx_t named_ctx = { fast->compiled, scan->str_ptr, ovector, ovcount };
  repl_named_t named = { regexp_named_capture, &named_ctx };
  bool ok = repl_template(&(repl_template_t){
    .repl = repl_ptr, .repl_len = repl_len,
    .matched = scan->str_ptr + start, .matched_len = ovector[1] - start,
    .str = scan->str_ptr, .str_len = (size_t)scan->str_len,
    .position = start, .tail = ovector[1],
    .caps = captures, .ncaptures = capture_count,
    .named = fast->compiled->re.name_count ? &named : NULL,
    .out = &out->sink, .grow = regexp_out_grow,
  });
  if (captures != captures_inline) free(captures);
  return ok;
}

static __attribute__((always_inline)) inline ant_value_t regexp_replace_fast_template(
  ant_t *js, const regexp_fast_t *fast, ant_value_t subject, ant_value_t str,
  const char *repl_ptr, ant_offset_t repl_len
) {
  regexp_fast_scan_t scan;
  regexp_fast_scan_begin(js, &scan, fast, subject);

  regexp_out_t out = {0};
  size_t next_src_pos = 0;
  ant_value_t error = Ant_Value_Undefined;

  for (;;) {
    size_t *ovector;
    uint32_t ovcount;
    int rc = regexp_fast_scan_next(js, &scan, &ovector, &ovcount);
    if (rc < 0) { error = regexp_scan_error(js, rc); break; }

    size_t start = ovector[0];
    if (!out.buf) {
      if (!regexp_out_begin(js, &out, (size_t)scan.str_len + (size_t)repl_len + 256)) {
        error = js_mkerr(js, "oom");
        break;
      }
      out.ascii = regexp_bytes_known_ascii(scan.str_ptr) && regexp_bytes_known_ascii(repl_ptr);
      out.pairs = subject != str;
    }
    if (
      !regexp_out_append(&out, scan.str_ptr + next_src_pos, start - next_src_pos) ||
      !regexp_replace_append_template(fast, &scan, repl_ptr, (size_t)repl_len, ovector, ovcount, &out)
    ) {
      error = regexp_out_error(js, &out);
      break;
    }
    next_src_pos = ovector[1];
    if (scan.done) break;
  }

  regexp_fast_scan_end(js, &scan);
  if (is_err(error)) {
    if (out.buf) regexp_out_end(js, &out);
    return error;
  }
  if (scan.count == 0) return str;
  return regexp_out_finish(js, &out, scan.str_ptr + next_src_pos, (size_t)scan.str_len - next_src_pos);
}

static constexpr size_t REGEXP_INLINE_SPANS = 16;
static constexpr size_t REGEXP_COPY_RUN_MAX = 128;

typedef struct {
  size_t *items;
  size_t len;
  size_t cap;
  regexp_out_t out;
  size_t inline_items[REGEXP_INLINE_SPANS * 2];
} regexp_spans_t;

static inline void regexp_spans_init(regexp_spans_t *spans) {
  spans->items = spans->inline_items;
  spans->len = 0;
  spans->cap = REGEXP_INLINE_SPANS * 2;
}

static inline void regexp_spans_end(ant_t *js, regexp_spans_t *spans) {
  if (spans->items != spans->inline_items) regexp_out_end(js, &spans->out);
}

static __attribute__((noinline)) bool regexp_spans_grow(ant_t *js, regexp_spans_t *spans) {
  size_t bytes = spans->cap * 2 * sizeof(*spans->items);
  if (spans->items == spans->inline_items) {
    if (!regexp_out_begin(js, &spans->out, bytes)) return false;
    memcpy(spans->out.buf, spans->inline_items, spans->len * sizeof(*spans->items));
  } else {
    char *buf = realloc(spans->out.buf, bytes);
    if (!buf) return false;
    spans->out.buf = buf;
    spans->out.cap = bytes;
  }
  spans->items = (size_t *)(void *)spans->out.buf;
  spans->cap = spans->out.cap / sizeof(*spans->items) & ~(size_t)1;
  return true;
}


static __attribute__((always_inline)) inline char *regexp_copy_run(
  char *dst, const char *dst_end, const char *src, const char *src_end, size_t n
) {
  if (__builtin_expect(
    n <= REGEXP_COPY_RUN_MAX && n + 16 <= (size_t)(src_end - src) && n + 16 <= (size_t)(dst_end - dst), 1
  )) {
    size_t i = 0;
    do {
      memcpy(dst + i, src + i, 16);
      __asm__ volatile("");
      i += 16;
    } while (i < n);
  } else if (n > REGEXP_COPY_RUN_MAX) memcpy(dst, src, n);
  else if (n >= 16) {
    for (size_t i = 0; i + 16 < n; i += 16) {
      memcpy(dst + i, src + i, 16);
      __asm__ volatile("");
    }
    memcpy(dst + n - 16, src + n - 16, 16);
  } else if (n >= 8) {
    uint64_t head, tail;
    memcpy(&head, src, 8); memcpy(&tail, src + n - 8, 8);
    memcpy(dst, &head, 8); memcpy(dst + n - 8, &tail, 8);
  } else if (n >= 4) {
    uint32_t head, tail;
    memcpy(&head, src, 4); memcpy(&tail, src + n - 4, 4);
    memcpy(dst, &head, 4); memcpy(dst + n - 4, &tail, 4);
  } else if (n >= 2) {
    uint16_t head, tail;
    memcpy(&head, src, 2); memcpy(&tail, src + n - 2, 2);
    memcpy(dst, &head, 2); memcpy(dst + n - 2, &tail, 2);
  } else if (n) *dst = *src;
  return dst + n;
}

typedef struct {
  ant_value_t subject;
  ant_value_t replace_str;
  const char *str_ptr;
  size_t str_len;
  const char *repl_ptr;
  size_t repl_len;
} regexp_replace_parts_t;

static __attribute__((always_inline)) inline regexp_replace_parts_t regexp_replace_parts(
  ant_value_t subject, const char *str_ptr, ant_offset_t str_len,
  ant_value_t replace_str, const char *repl_ptr, ant_offset_t repl_len
) {
  return (regexp_replace_parts_t){
    .subject = subject, .replace_str = replace_str,
    .str_ptr = str_ptr, .str_len = (size_t)str_len,
    .repl_ptr = repl_ptr, .repl_len = (size_t)repl_len,
  };
}

static __attribute__((noinline, cold)) bool regexp_replace_units_exceeded(
  regexp_replace_parts_t parts, const size_t *spans, size_t count
) {
  size_t matches = count / 2;
  double units = (double)utf16_strlen(parts.str_ptr, parts.str_len);
  units += (double)matches * (double)utf16_strlen(parts.repl_ptr, parts.repl_len);
  for (size_t i = 0; i < count; i += 2)
    units -= (double)utf16_strlen(parts.str_ptr + spans[i], spans[i + 1] - spans[i]);
  return units > ANT_STRING_MAX_LENGTH;
}

static __attribute__((noinline)) ant_value_t regexp_replace_build(
  ant_t *js, regexp_replace_parts_t parts, const size_t *spans, size_t count, size_t removed
) {
  size_t out_len = parts.str_len - removed + (count / 2) * parts.repl_len;
  if (out_len == 0) return js_mkstr(js, "", 0);
  if (__builtin_expect(out_len > (size_t)ANT_STRING_MAX_LENGTH, 0) && regexp_replace_units_exceeded(parts, spans, count))
    return regexp_out_too_long(js);

  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, parts.subject);
  GC_ROOT_PIN(js, parts.replace_str);

  char *bytes;
  ant_value_t result = js_mkstr_utf8_reserve(js, out_len, &bytes);
  if (is_err(result)) return result;

  const char *str_ptr = parts.str_ptr, *str_end = str_ptr + parts.str_len;
  const char *repl_ptr = parts.repl_ptr, *repl_end = repl_ptr + parts.repl_len;
  char *dst = bytes, *dst_end = bytes + out_len;
  size_t pos = 0;
  for (size_t i = 0; i < count; i += 2) {
    dst = regexp_copy_run(dst, dst_end, str_ptr + pos, str_end, spans[i] - pos);
    if (parts.repl_len) dst = regexp_copy_run(dst, dst_end, repl_ptr, repl_end, parts.repl_len);
    pos = spans[i + 1];
  }
  regexp_copy_run(dst, dst_end, str_ptr + pos, str_end, parts.str_len - pos);

  bool ascii = regexp_bytes_known_ascii(str_ptr) && regexp_bytes_known_ascii(repl_ptr);
  str_flat_finish(str_flat_from_bytes(bytes), ascii ? STR_ASCII_YES : str_detect_ascii_bytes(bytes, out_len));
  return result;
}

static __attribute__((noinline)) ant_value_t regexp_replace_fast_literal(
  ant_t *js, const regexp_fast_t *fast, ant_value_t subject, ant_value_t str,
  ant_value_t replace_str, const char *repl_ptr, ant_offset_t repl_len
) {
  regexp_fast_scan_t scan;
  regexp_fast_scan_begin(js, &scan, fast, subject);

  size_t *ovector;
  uint32_t ovcount;
  int rc = regexp_fast_scan_first(js, &scan, &ovector, &ovcount);
  if (rc < 0) {
    regexp_fast_scan_end(js, &scan);
    ant_value_t error = regexp_scan_error(js, rc);
    return is_err(error) ? error : str;
  }

  regexp_spans_t spans;
  regexp_spans_init(&spans);
  size_t *items = spans.items;
  size_t len = 0, cap = spans.cap, removed = 0;
  bool empty_repl = repl_len == 0, ok = true;

  do {
    size_t start = ovector[0], end = ovector[1];
    if (start != end || !empty_repl) {
      if (__builtin_expect(len == cap, 0)) {
        spans.len = len;
        if (!(ok = regexp_spans_grow(js, &spans))) break;
        items = spans.items;
        cap = spans.cap;
      }
      items[len] = start;
      items[len + 1] = end;
      len += 2;
      removed += end - start;
    }
    rc = regexp_fast_scan_resume(js, &scan, &ovector, &ovcount);
  } while (rc >= 0);

  spans.len = len;
  regexp_fast_scan_end(js, &scan);
  ant_value_t error = ok ? regexp_scan_error(js, rc) : js_mkerr(js, "oom");
  ant_value_t result = is_err(error) ? error
    : len == 0 ? str
    : regexp_replace_build(
        js, regexp_replace_parts(subject, scan.str_ptr, scan.str_len, replace_str, repl_ptr, repl_len),
        items, len, removed
      );
  regexp_spans_end(js, &spans);
  return result;
}

static __attribute__((noinline)) bool regexp_plain_spans_more(
  ant_t *js, regexp_spans_t *spans, const char *s, size_t len,
  const char *needle, size_t needle_len, size_t cursor
) {
  for (size_t found = REGEXP_INLINE_SPANS, room = found; found == room;) {
    if (spans->len == spans->cap && !regexp_spans_grow(js, spans)) return false;
    room = (spans->cap - spans->len) / 2;
    found = Ant_RegExp_FindSpans(s, len, needle, needle_len, &cursor, spans->items + spans->len, room);
    spans->len += found * 2;
  }
  return true;
}

static __attribute__((always_inline)) inline bool regexp_plain_spans(
  ant_t *js, regexp_spans_t *spans, const char *s, size_t len,
  const char *needle, size_t needle_len
) {
  size_t cursor = 0;
  size_t found = Ant_RegExp_FindSpans(s, len, needle, needle_len, &cursor, spans->inline_items, REGEXP_INLINE_SPANS);
  spans->len = found * 2;
  if (__builtin_expect(found < REGEXP_INLINE_SPANS, 1)) return true;
  return regexp_plain_spans_more(js, spans, s, len, needle, needle_len, cursor);
}

static ant_value_t regexp_replace_fast_plain(
  ant_t *js, const regexp_fast_t *fast, ant_value_t subject, ant_value_t str,
  ant_value_t replace_str, const char *repl_ptr, ant_offset_t repl_len
) {
  const compiled_regex_cache_entry_t *compiled = fast->compiled;
  bool global = (fast->flags & REGEXP_FLAG_GLOBAL) != 0;
  ant_offset_t str_len, str_off = regexp_vstr(js, subject, &str_len);
  regexp_replace_parts_t parts = regexp_replace_parts(
    subject, (const char *)(uintptr_t)str_off, str_len, replace_str, repl_ptr, repl_len
  );

  if (!global) {
    size_t span[2], cursor = 0;
    if (!Ant_RegExp_FindSpans(parts.str_ptr, parts.str_len, compiled->re.literal, compiled->re.literal_len, &cursor, span, 1)) return str;
    update_regexp_statics(js, subject, span, 1);
    return regexp_replace_build(js, parts, span, 2, compiled->re.literal_len);
  }

  regexp_spans_t spans;
  regexp_spans_init(&spans);
  bool ok = regexp_plain_spans(
    js, &spans, parts.str_ptr, parts.str_len,
    compiled->re.literal, compiled->re.literal_len
  );

  regexp_fast_set_last_index(js, Ant_Value_Undefined, fast, 0);
  ant_value_t result = str;
  if (!ok) result = js_mkerr(js, "oom");
  else if (spans.len) {
    update_regexp_statics(js, parts.subject, spans.items + spans.len - 2, 1);
    result = regexp_replace_build(js, parts, spans.items, spans.len, (spans.len / 2) * (size_t)compiled->re.literal_len);
  }
  regexp_spans_end(js, &spans);
  return result;
}

static __attribute__((always_inline)) inline bool regexp_template_has_dollar(const char *repl, size_t len) {
  if (len > 8) return memchr(repl, '$', len) != NULL;
  for (size_t i = 0; i < len; i++)
    if (repl[i] == '$') return true;
  return false;
}

ant_value_t regexp_replace_fast_string(
  ant_t *js, const regexp_fast_t *fast, ant_value_t str, ant_value_t replace_str
) {
  ant_offset_t repl_len, repl_off = regexp_vstr(js, replace_str, &repl_len);
  const char *repl_ptr = (const char *)(uintptr_t)repl_off;
  bool literal = !regexp_template_has_dollar(repl_ptr, (size_t)repl_len);
  ant_value_t subject;
  if (!regexp_subject_select(js, fast->compiled, str, &subject)) return subject;
  if (!literal) return regexp_replace_fast_template(js, fast, subject, str, repl_ptr, repl_len);
  return fast->compiled->re.plain_literal
    ? regexp_replace_fast_plain(js, fast, subject, str, replace_str, repl_ptr, repl_len)
    : regexp_replace_fast_literal(js, fast, subject, str, replace_str, repl_ptr, repl_len);
}

static ant_value_t regexp_replace_fast_function_on(
  ant_t *js, const regexp_fast_t *fast, ant_value_t subject, ant_value_t str, ant_value_t replace_fn
) {
  regexp_fast_scan_t scan;
  regexp_fast_scan_begin(js, &scan, fast, subject);
  scan.collected = true;

  utf16_pos_t pos;
  utf16_pos_init(&pos, scan.str_ptr, scan.str_len);
  regexp_ovector_list_t matches = {0};
  defer free(matches.items);
  uint32_t stride = 0;
  ant_value_t error = Ant_Value_Undefined;
  for (;;) {
    size_t *ovector;
    uint32_t ovcount;
    int rc = regexp_fast_scan_next(js, &scan, &ovector, &ovcount);
    if (rc < 0) { error = regexp_scan_error(js, rc); break; }
    stride = ovcount * 2 + 1;
    if (!regexp_ovector_list_push(&matches, ovector, stride - 1, utf16_pos_units(&pos, ovector[0]))) {
      error = js_mkerr(js, "oom");
      break;
    }
  }
  if (scan.global && scan.captures)
    update_regexp_statics(js, scan.str, matches.items + (scan.count - 1) * stride, stride / 2);
  regexp_fast_scan_end(js, &scan);

  if (is_err(error) || scan.count == 0) return is_err(error) ? error : str;

  compiled_regex_cache_entry_t *compiled = fast->compiled;
  bool has_groups = compiled->re.name_count != 0 && compiled->re.names;
  uint32_t ovcount = stride / 2;
  
  int argc = (int)ovcount + 2 + (has_groups ? 1 : 0);
  ant_value_t call_args_inline[REGEXP_INLINE_CAPTURES + 3];
  
  ant_value_t *call_args = argc <= REGEXP_INLINE_CAPTURES + 3
    ? call_args_inline
    : malloc(sizeof(*call_args) * (size_t)argc);
  
  if (!call_args) return js_mkerr(js, "oom");
  compiled->re.refs++;

  regexp_out_t out = {0};
  size_t next_src_pos = 0;
  defer {
    if (out.buf) regexp_out_end(js, &out);
    if (call_args != call_args_inline) free(call_args);
    Ant_RegExp_Release(&compiled->re);
  }

  sv_callback_t cb = sv_callback_prepare(js, replace_fn, Ant_Value_Undefined);
  for (size_t m = 0; m < scan.count; m++) {
    const size_t *ovector = matches.items + m * stride;
    ant_offset_t str_len, str_off = regexp_vstr(js, subject, &str_len);
    const char *str_ptr = (const char *)(uintptr_t)str_off;
    int ca = 0;
    for (uint32_t i = 0; i < ovcount; i++) {
      ant_value_t capture = regexp_capture_value(js, str_ptr, ovector, i);
      if (is_err(capture)) return capture;
      call_args[ca++] = capture;
    }
    call_args[ca++] = Ant_Value_FromNumber((double)ovector[2 * ovcount]);
    call_args[ca++] = str;
    if (has_groups) {
      ant_value_t groups = regexp_groups_from(js, compiled, call_args, ovcount);
      if (is_err(groups)) return groups;
      call_args[ca++] = groups;
    }

    ant_value_t replacement = sv_callback_call(js->vm, js, &cb, call_args, ca);
    if (is_err(replacement)) return replacement;
    ant_value_t rep_str = js_template_to_string(js, replacement);
    if (is_err(rep_str)) return rep_str;

    str_off = regexp_vstr(js, subject, &str_len);
    str_ptr = (const char *)(uintptr_t)str_off;
    ant_offset_t rep_len, rep_off = vstr(js, rep_str, &rep_len);
    if (!out.buf) {
      if (!regexp_out_begin(js, &out, (size_t)str_len + (size_t)rep_len + 256)) return js_mkerr(js, "oom");
      out.ascii = regexp_bytes_known_ascii(str_ptr);
      out.pairs = subject != str;
    }
    out.ascii = out.ascii && regexp_bytes_known_ascii((const char *)(uintptr_t)rep_off);
    if (
      !regexp_out_append(&out, str_ptr + next_src_pos, ovector[0] - next_src_pos) ||
      !regexp_out_append(&out, (const char *)(uintptr_t)rep_off, (size_t)rep_len)
    ) return regexp_out_error(js, &out);
    next_src_pos = ovector[1];
  }

  ant_offset_t str_len, str_off = regexp_vstr(js, subject, &str_len);
  return regexp_out_finish(js, &out, (const char *)(uintptr_t)str_off + next_src_pos, (size_t)str_len - next_src_pos);
}

ant_value_t regexp_replace_fast_function(
  ant_t *js, const regexp_fast_t *fast, ant_value_t str, ant_value_t replace_fn
) {
  ant_value_t subject;
  if (!regexp_subject_select(js, fast->compiled, str, &subject)) return subject;
  if (__builtin_expect(subject == str, 1)) return regexp_replace_fast_function_on(js, fast, str, str, replace_fn);

  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, subject);
  ant_value_t result = regexp_replace_fast_function_on(js, fast, subject, str, replace_fn);
  return result;
}

typedef struct {
  ant_t *js;
  ant_value_t groups;
  ant_value_t error;
} regexp_named_object_ctx_t;

static bool regexp_named_object_capture(void *ctx, const char *name, size_t len, repl_capture_t *out) {
  regexp_named_object_ctx_t *named = ctx;
  ant_value_t value = js_getprop_fallback_len(named->js, named->groups, name, len);
  if (!is_err(value) && vtype(value) == kTypeUndefined) return true;
  if (!is_err(value)) value = js_template_to_string(named->js, value);
  if (is_err(value)) {
    named->error = value;
    return false;
  }
  ant_offset_t value_len, value_off = vstr(named->js, value, &value_len);
  *out = (repl_capture_t){ (const char *)(uintptr_t)value_off, (size_t)value_len };
  return true;
}

typedef struct {
  ant_value_t matched;
  ant_value_t captures;
  ant_value_t groups;
  ant_offset_t ncaptures;
  ant_offset_t first;
  double units;
} regexp_generic_match_t;

static ant_value_t regexp_replace_collect(
  ant_t *js, ant_value_t rx, ant_value_t str, bool global, bool full_unicode,
  ant_value_t results, ant_offset_t *count
) {
  for (;;) {
    ant_value_t result = regexp_exec_abstract(js, rx, str);
    if (is_err(result)) return result;
    if (vtype(result) == kTypeNull) return Ant_Value_Undefined;
    js_arr_push(js, results, result);
    (*count)++;
    if (!global) return Ant_Value_Undefined;

    ant_value_t first = regexp_result_get(js, result, 0);
    if (is_err(first)) return first;
    ant_value_t match_str = js_template_to_string(js, first);
    if (is_err(match_str)) return match_str;

    ant_offset_t mlen;
    vstr(js, match_str, &mlen);
    if (mlen != 0) continue;
    ant_value_t advanced = regexp_advance_last_index(js, rx, str, full_unicode);
    if (is_err(advanced)) return advanced;
  }
}

static ant_value_t regexp_result_position(ant_t *js, ant_value_t result, double limit, double *out) {
  ant_value_t value = regexp_result_index(js, result);
  if (is_err(value)) return value;
  if (is_object_type(value) || vtype(value) == kTypeBuiltin) {
    value = js_to_primitive(js, value, 2);
    if (is_err(value)) return value;
  }
  if (vtype(value) == kTypeBigInt || vtype(value) == kTypeSymbol) return js_mkerr_typed(
    js, JS_ERR_TYPE, "Cannot convert a %s value to a number",
    vtype(value) == kTypeSymbol ? "Symbol" : "BigInt"
  );

  double units = js_to_number(js, value);
  units = isnan(units) ? 0 : trunc(units);
  *out = units < 0 ? 0 : units > limit ? limit : units;
  return Ant_Value_Undefined;
}

static ant_value_t regexp_generic_match_read(
  ant_t *js, ant_value_t results, ant_value_t result, double limit, regexp_generic_match_t *match
) {
  size_t length = 0;
  ant_value_t status = regexp_result_length(js, result, &length);
  if (is_err(status)) return status;
  if (length > INT_MAX - 3) return js_mkerr(js, "too many regexp captures");
  match->ncaptures = length ? (ant_offset_t)length - 1 : 0;

  match->matched = regexp_result_get(js, result, 0);
  if (!is_err(match->matched)) match->matched = js_template_to_string(js, match->matched);
  if (is_err(match->matched)) return match->matched;

  status = regexp_result_position(js, result, limit, &match->units);
  if (is_err(status)) return status;

  match->captures = result;
  match->first = 1;
  if (!regexp_result_strings(js, result, match->ncaptures)) {
    match->captures = Ant_Array_Create(js);
    match->first = 0;
    if (is_err(match->captures)) return match->captures;
    js_arr_push(js, results, match->captures);
  }
  for (ant_offset_t c = 1; match->first == 0 && c <= match->ncaptures; c++) {
    ant_value_t capture = regexp_result_get(js, result, (size_t)c);
    if (!is_err(capture) && vtype(capture) != kTypeUndefined) capture = js_template_to_string(js, capture);
    if (is_err(capture)) return capture;
    js_arr_push(js, match->captures, capture);
  }

  match->groups = regexp_result_groups(js, result);
  return is_err(match->groups) ? match->groups : Ant_Value_Undefined;
}

static ant_value_t regexp_generic_call(
  ant_t *js, ant_value_t replace_fn, ant_value_t str, const regexp_generic_match_t *match
) {
  int capacity = (int)match->ncaptures + 4, ca = 0;
  ant_value_t call_args_inline[REGEXP_INLINE_CAPTURES];
  ant_value_t *call_args = capacity <= REGEXP_INLINE_CAPTURES
    ? call_args_inline
    : malloc(sizeof(*call_args) * (size_t)capacity);
  if (!call_args) return js_mkerr(js, "oom");
  defer { if (call_args != call_args_inline) free(call_args); }

  call_args[ca++] = match->matched;
  for (ant_offset_t c = 0; c < match->ncaptures; c++) call_args[ca++] = js_arr_get(js, match->captures, match->first + c);
  call_args[ca++] = Ant_Value_FromNumber(match->units);
  call_args[ca++] = str;
  if (vtype(match->groups) != kTypeUndefined) call_args[ca++] = match->groups;
  return sv_vm_call(js->vm, js, replace_fn, Ant_Value_Undefined, call_args, ca, NULL, Ant_Value_Undefined);
}

static ant_value_t regexp_generic_expand(
  ant_t *js, ant_value_t str, ant_value_t template, const regexp_generic_match_t *match,
  size_t position, size_t tail, regexp_out_t *out
) {
  int count = (int)match->ncaptures;
  repl_capture_t caps_inline[16];
  repl_capture_t *caps = count <= 16 ? caps_inline : malloc(sizeof(*caps) * (size_t)count);
  if (!caps) return js_mkerr(js, "oom");
  defer { if (caps != caps_inline) free(caps); }

  for (int i = 0; i < count; i++) {
    ant_value_t capture = js_arr_get(js, match->captures, match->first + (ant_offset_t)i);
    caps[i] = (repl_capture_t){ NULL, 0 };
    if (vtype(capture) != kTypeString) continue;
    ant_offset_t len, off = vstr(js, capture, &len);
    caps[i] = (repl_capture_t){ (const char *)(uintptr_t)off, (size_t)len };
  }

  ant_offset_t rep_len, rep_off = vstr(js, template, &rep_len);
  ant_offset_t mlen, moff = vstr(js, match->matched, &mlen);
  ant_offset_t str_len, str_off = regexp_units_vstr(js, str, &str_len);
  regexp_named_object_ctx_t named_ctx = { js, match->groups, Ant_Value_Undefined };
  repl_named_t named = { regexp_named_object_capture, &named_ctx };
  bool ok = repl_template(&(repl_template_t){
    .repl = (const char *)(uintptr_t)rep_off, .repl_len = (size_t)rep_len,
    .matched = (const char *)(uintptr_t)moff, .matched_len = (size_t)mlen,
    .str = (const char *)(uintptr_t)str_off, .str_len = (size_t)str_len,
    .position = position, .tail = tail,
    .caps = caps, .ncaptures = count,
    .named = vtype(match->groups) != kTypeUndefined ? &named : NULL,
    .out = &out->sink, .grow = regexp_out_grow,
  });
  if (ok) return Ant_Value_Undefined;
  return is_err(named_ctx.error) ? named_ctx.error : regexp_out_error(js, out);
}

static size_t regexp_units_to_bytes(ant_t *js, ant_value_t str, double units) {
  ant_offset_t str_len, str_off = regexp_units_vstr(js, str, &str_len);
  int bytes = utf16_index_to_byte_offset((const char *)(uintptr_t)str_off, (size_t)str_len, (size_t)units, NULL);
  return bytes < 0 ? (size_t)str_len : (size_t)bytes;
}

ant_value_t regexp_symbol_replace_impl(
  ant_t *js, ant_value_t rx, ant_value_t str, ant_value_t replace_value, const regexp_fast_t *known
) {
  bool func_replace = (vtype(replace_value) == kTypeFunction || vtype(replace_value) == kTypeBuiltin);
  ant_value_t replace_str = Ant_Value_Undefined;
  if (!func_replace) {
    if (vtype(replace_value) != kTypeString) known = NULL;
    replace_str = js_template_to_string(js, replace_value);
    if (is_err(replace_str)) return replace_str;
  }

  regexp_fast_t fast;
  if (known) fast = *known;
  if (known || regexp_fast_get(js, rx, REGEXP_FAST_PRISTINE, &fast))
    return regexp_replace_fast(js, &fast, str, func_replace ? replace_value : replace_str, func_replace);

  bool global = false;
  bool full_unicode = false;
  ant_value_t flags_status = regexp_read_flags(js, rx, &global, &full_unicode);
  if (is_err(flags_status)) return flags_status;

  if (global) {
    ant_value_t stored = regexp_last_index_put(js, rx, 0);
    if (is_err(stored)) return stored;
  }

  if (
    regexp_fast_get(js, rx, REGEXP_FAST_BUILTIN_EXEC, &fast) &&
    regexp_fast_matches_flags(&fast, global, full_unicode)
  ) return regexp_replace_fast(js, &fast, str, func_replace ? replace_value : replace_str, func_replace);

  ant_value_t results = Ant_Array_Create(js);
  if (is_err(results)) return results;
  ant_offset_t nresults = 0;
  ant_value_t collected = regexp_replace_collect(js, rx, str, global, full_unicode, results, &nresults);
  if (is_err(collected)) return collected;

  ant_offset_t str_len;
  regexp_units_vstr(js, str, &str_len);
  double str_units = (double)str_utf16_len(js, str);
  size_t next_src_pos = 0;
  regexp_out_t out;
  if (!regexp_out_begin(js, &out, (size_t)str_len + 256)) return js_mkerr(js, "oom");
  defer { if (out.buf) regexp_out_end(js, &out); }

  for (ant_offset_t i = 0; i < nresults; i++) {
    regexp_generic_match_t match;
    ant_value_t status = regexp_generic_match_read(js, results, js_arr_get(js, results, i), str_units, &match);
    if (is_err(status)) return status;

    ant_value_t replacement = replace_str;
    if (func_replace) replacement = regexp_generic_call(js, replace_value, str, &match);
    else if (vtype(match.groups) == kTypeNull)
      return js_mkerr_typed(js, JS_ERR_TYPE, "RegExp result groups is not an object");
    if (is_err(replacement)) return replacement;
    ant_value_t rep_str = js_template_to_string(js, replacement);
    if (is_err(rep_str)) return rep_str;

    size_t position = regexp_units_to_bytes(js, str, match.units);
    if (position < next_src_pos) continue;

    double end_units = match.units + (double)str_utf16_len(js, match.matched);
    size_t match_end = regexp_units_to_bytes(js, str, end_units > str_units ? str_units : end_units);
    ant_offset_t str_off = regexp_units_vstr(js, str, &str_len);
    if (!regexp_out_append(&out, (const char *)(uintptr_t)str_off + next_src_pos, position - next_src_pos))
      return regexp_out_error(js, &out);

    if (func_replace) {
      ant_offset_t rep_len, rep_off = vstr(js, rep_str, &rep_len);
      if (!regexp_out_append(&out, (const char *)(uintptr_t)rep_off, (size_t)rep_len)) return regexp_out_error(js, &out);
    } else {
      status = regexp_generic_expand(js, str, rep_str, &match, position, match_end, &out);
      if (is_err(status)) return status;
    }
    next_src_pos = match_end;
  }

  ant_offset_t str_off = regexp_units_vstr(js, str, &str_len);
  size_t rest = next_src_pos < (size_t)str_len ? (size_t)str_len - next_src_pos : 0;
  return regexp_out_finish(js, &out, (const char *)(uintptr_t)str_off + next_src_pos, rest);
}

ant_value_t builtin_regexp_symbol_replace(ant_params_t) {
  if (!is_object_type(call_this))
    return js_mkerr_typed(js, JS_ERR_TYPE, "RegExp.prototype[@@replace] called on non-object");

  ant_value_t str = nargs > 0 ? js_template_to_string(js, args[0]) : js_mkstr(js, "undefined", 9);
  if (is_err(str)) return str;
  return regexp_symbol_replace_impl(js, call_this, str, nargs > 1 ? args[1] : Ant_Value_Undefined, NULL);
}
