#include "regex_internal.h"

static __attribute__((always_inline)) inline ant_value_t regexp_split_fast_on(
  ant_t *js, const regexp_fast_t *fast, ant_value_t subject, ant_value_t str, uint32_t limit
) {
  ant_value_t result = Ant_Array_Create(js);
  if (is_err(result) || limit == 0) return result;

  ant_offset_t str_len, str_off = regexp_vstr(js, subject, &str_len);
  const char *str_ptr = (const char *)(uintptr_t)str_off;
  compiled_regex_cache_entry_t *compiled = fast->compiled;
  regex_match_scope_t scope = {0};

  size_t *ovector;
  uint32_t ovcount;
  size_t size = (size_t)str_len;
  if (size == 0) {
    int rc = regexp_match(js, compiled, str_ptr, str_len, 0, true, &scope, &ovector, &ovcount);
    ant_value_t error = Ant_Value_Undefined;
    if (rc >= 0) update_regexp_statics(js, subject, ovector, ovcount);
    else if (!is_err(error = regexp_scan_error(js, rc))) js_arr_push(js, result, str);
    Ant_RegExp_ScopeEnd(&scope);
    return is_err(error) ? error : result;
  }

  size_t p = 0, q = 0, last_index = 0;
  uint32_t result_len = 0;
  while (q < size) {
    int rc = regexp_match(js, compiled, str_ptr, str_len, q, false, &scope, &ovector, &ovcount);
    if (rc < 0) {
      ant_value_t error = regexp_scan_error(js, rc);
      if (is_err(error)) { result = error; goto done; }
    }
    if (rc < 0 || ovector[0] >= size) {
      last_index = 0;
      break;
    }

    size_t start = ovector[0], end = ovector[1];
    update_regexp_statics(js, subject, ovector, ovcount);
    last_index = end;
    if (end == p) {
      q = regexp_advance_empty_match(str_ptr, str_len, start);
      continue;
    }

    ant_value_t piece = js_mkstr_byte_range(js, str_ptr, p, start - p);
    if (is_err(piece)) { result = piece; goto done; }
    js_arr_push(js, result, piece);
    if (++result_len == limit) goto done;

    for (uint32_t i = 1; i < ovcount; i++) {
      ant_value_t capture = regexp_capture_value(js, str_ptr, ovector, i);
      if (is_err(capture)) { result = capture; goto done; }
      js_arr_push(js, result, capture);
      if (++result_len == limit) goto done;
    }
    p = q = end;
  }

  {
    ant_value_t trailing = p == 0 ? str : js_mkstr_byte_range(js, str_ptr, p, size - p);
    if (is_err(trailing)) result = trailing;
    else js_arr_push(js, result, trailing);
  }

done:
  Ant_RegExp_ScopeEnd(&scope);
  if (fast->obj && !is_err(result)) {
    str_off = regexp_vstr(js, subject, &str_len);
    regexp_fast_set_last_index(js, Ant_Value_Undefined, fast, (double)byte_offset_to_utf16((const char *)(uintptr_t)str_off, last_index));
  }
  return result;
}

static ant_value_t regexp_split_fast(ant_t *js, const regexp_fast_t *fast, ant_value_t str, uint32_t limit) {
  ant_value_t subject;
  if (!regexp_subject_select(js, fast->compiled, str, &subject)) return subject;
  return regexp_split_fast_on(js, fast, subject, str, limit);
}

ant_value_t regexp_split_limit(ant_t *js, ant_value_t limit, uint32_t *out) {
  *out = UINT32_MAX;
  if (vtype(limit) == kTypeUndefined) return Ant_Value_Undefined;
  if (vtype(limit) == kTypeNumber) {
    *out = js_to_uint32(Ant_Value_AsNumberUnchecked(limit));
    return Ant_Value_Undefined;
  }
  ant_value_t primitive = limit;
  if (is_object_type(limit) || vtype(limit) == kTypeBuiltin) {
    primitive = js_to_primitive(js, limit, 2);
    if (is_err(primitive)) return primitive;
  }
  if (vtype(primitive) == kTypeBigInt || vtype(primitive) == kTypeSymbol)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Cannot convert value to a number");
  *out = js_to_uint32(js_to_number(js, primitive));
  return Ant_Value_Undefined;
}

bool regexp_split_try_fast(ant_t *js, ant_value_t rx, ant_value_t str, ant_value_t limit, ant_value_t *out) {
  uint32_t lim = UINT32_MAX;
  if (vtype(limit) == kTypeNumber) lim = js_to_uint32(Ant_Value_AsNumberUnchecked(limit));
  else if (vtype(limit) != kTypeUndefined) return false;

  regexp_fast_t fast;
  if (!regexp_fast_get(js, rx, REGEXP_FAST_PRISTINE, &fast)) return false;

  fast.obj = NULL;
  *out = regexp_split_fast(js, &fast, str, lim);
  return true;
}

static ant_value_t regexp_split_piece(ant_t *js, ant_value_t str, size_t from, size_t to) {
  ant_offset_t len, off = regexp_units_vstr(js, str, &len);
  utf16_pos_t pos;
  utf16_pos_init(&pos, (const char *)(uintptr_t)off, len);
  size_t start = utf16_pos_seek(&pos, from);
  size_t end = to == SIZE_MAX ? (size_t)len : utf16_pos_seek(&pos, to);
  return js_mkstr_byte_range(js, (const char *)(uintptr_t)off, start, end - start);
}

ant_value_t builtin_regexp_symbol_split(ant_params_t) {
  if (!is_object_type(call_this))
    return js_mkerr_typed(js, JS_ERR_TYPE, "RegExp.prototype[@@split] called on non-object");

  ant_value_t str = nargs > 0 ? js_template_to_string(js, args[0]) : js_mkstr(js, "", 0);
  if (is_err(str)) return str;

  ant_value_t limit = nargs >= 2 ? args[1] : Ant_Value_Undefined;
  ant_value_t pieces;
  if (regexp_split_try_fast(js, call_this, str, limit, &pieces)) return pieces;

  ant_value_t flags;
  ant_value_t splitter = regexp_species_copy(js, call_this, "RegExp.prototype[@@split]", true, &flags);
  if (is_err(splitter)) return splitter;
  bool full_unicode = regexp_flags_have(js, flags, 'u') || regexp_flags_have(js, flags, 'v');

  pieces = Ant_Array_Create(js);
  if (is_err(pieces)) return pieces;

  uint32_t lim, count = 0;
  ant_value_t status = regexp_split_limit(js, limit, &lim);
  if (is_err(status)) return status;
  if (lim == 0) return pieces;

  size_t size = (size_t)str_utf16_len(js, str);
  if (size == 0) {
    ant_value_t z = regexp_exec_abstract(js, splitter, str);
    if (is_err(z)) return z;
    if (vtype(z) == kTypeNull) js_arr_push(js, pieces, str);
    return pieces;
  }

  regexp_fast_t fast;
  if (regexp_fast_get(js, splitter, REGEXP_FAST_BUILTIN_EXEC, &fast) && (fast.flags & REGEXP_FLAG_STICKY))
    return regexp_split_fast(js, &fast, str, lim);

  size_t p = 0, q = 0;
  while (q < size) {
    status = regexp_last_index_put(js, splitter, (double)q);
    if (is_err(status)) return status;

    ant_value_t z = regexp_exec_abstract(js, splitter, str);
    if (is_err(z)) return z;

    size_t e = p;
    if (vtype(z) != kTypeNull) {
      double last_index;
      status = regexp_last_index_get(js, splitter, &last_index);
      if (is_err(status)) return status;
      e = (size_t)(ant_offset_t)(last_index > (double)size ? (double)size : last_index);
    }
    if (e == p) {
      ant_offset_t len, off = vstr(js, str, &len);
      q = (size_t)regexp_advance_string_index(js, (const char *)(uintptr_t)off, len, (double)q, full_unicode);
      continue;
    }

    ant_value_t piece = regexp_split_piece(js, str, p, q);
    if (is_err(piece)) return piece;
    js_arr_push(js, pieces, piece);
    if (++count == lim) return pieces;

    size_t captures = 0;
    status = regexp_result_length(js, z, &captures);
    if (is_err(status)) return status;
    for (size_t i = 1; i < captures; i++) {
      ant_value_t capture = regexp_result_get(js, z, i);
      if (is_err(capture)) return capture;
      js_arr_push(js, pieces, capture);
      if (++count == lim) return pieces;
    }
    p = q = e;
  }

  ant_value_t trailing = regexp_split_piece(js, str, p, SIZE_MAX);
  if (is_err(trailing)) return trailing;
  js_arr_push(js, pieces, trailing);
  return pieces;
}
