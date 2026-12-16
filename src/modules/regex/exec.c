#include "regex_internal.h"

static bool regexp_result_shape_init(
  ant_t *js, regexp_result_shape_t *cache,
  ant_object_t *array,
  bool with_indices
) {
  if (!array || !array->shape) return false;
  if (cache->shape && ant_shape_proto(cache->shape) == ant_object_proto(array)) return true;
  if (ant_shape_proto(array->shape) != ant_object_proto(array)) return false;

  const char *index_key = intern_string(js, "index", 5);
  const char *input_key = intern_string(js, "input", 5);
  const char *groups_key = intern_string(js, "groups", 6);
  const char *indices_key = with_indices
    ? intern_string(js, "indices", 7)
    : NULL;
  if (!index_key || !input_key || !groups_key || (with_indices && !indices_key))
    return false;

  ant_shape_t *shape = ant_shape_clone(array->shape);
  if (!shape) return false;

  if (cache->shape) ant_shape_release(cache->shape);
  *cache = (regexp_result_shape_t){0};
  regexp_result_shape_t built = { .shape = shape };
  bool ok =
    ant_shape_add_interned(js, shape, index_key, ANT_PROP_ATTR_DEFAULT, &built.index_slot) &&
    ant_shape_add_interned(js, shape, input_key, ANT_PROP_ATTR_DEFAULT, &built.input_slot) &&
    ant_shape_add_interned(js, shape, groups_key, ANT_PROP_ATTR_DEFAULT, &built.groups_slot);
  
  if (ok && with_indices) 
    ok = ant_shape_add_interned(js, shape, indices_key, ANT_PROP_ATTR_DEFAULT, &built.indices_slot);
  
  if (!ok) {
    ant_shape_release(shape);
    return false;
  }

  *cache = built;
  return true;
}

static __attribute__((noinline)) bool regexp_result_apply_shape(ant_t *js, const regexp_exec_result_ctx_t *ctx) {
  ant_regex_state_t *state = js->regex_state;
  ant_object_t *array = js_obj_ptr(ctx->array);
  bool with_indices = ctx->with_indices;
  if (!state || !array || array->type_tag != kTypeArray) return false;

  regexp_result_shape_t *cache = with_indices
    ? &state->result_indices_shape
    : &state->result_shape;
  if (!regexp_result_shape_init(js, cache, array, with_indices)) return false;

  if (array->shape != cache->shape) {
    ant_shape_retain(cache->shape);
    ant_shape_release(array->shape);
    array->shape = cache->shape;
  }
  
  if (!js_obj_ensure_prop_capacity(js, array, with_indices ? 4 : 3)) return false;

  ant_object_prop_set_unchecked(array, cache->index_slot, ctx->index);
  ant_object_prop_set_unchecked(array, cache->input_slot, ctx->input);
  ant_object_prop_set_unchecked(array, cache->groups_slot, ctx->groups);
  gc_write_barrier(js, array, ctx->input);
  gc_write_barrier(js, array, ctx->groups);

  if (with_indices) {
    ant_object_prop_set_unchecked(array, cache->indices_slot, ctx->indices);
    gc_write_barrier(js, array, ctx->indices);
  }
  return true;
}

void regexp_note_replace_property_write(ant_t *js) {
  if (js->regexp.write_guard_armed) js->regexp.replace_written = true;
  if (__builtin_expect(!ant_realm_multiple(js), 1)) return;

  for (ant_realm_t *realm = js->realms; realm; realm = realm->next)
    if (realm != js->realm && realm->regexp.write_guard_armed) realm->regexp.replace_written = true;
}

bool regexp_pos_last_index(utf16_pos_t *pos, double index, uint8_t flags, size_t *start) {
  if (!(index > 0)) index = 0;
  if (index >= (double)pos->len + 1) return false;
  size_t units = (size_t)index;
  *start = utf16_pos_seek(pos, units);
  if (pos->units == units) return true;
  if (pos->byte >= pos->len) return false;
  if (flags & (REGEXP_FLAG_UNICODE | REGEXP_FLAG_UNICODE_SET)) return true;
  if (flags & REGEXP_FLAG_STICKY) return false;
  *start = pos->byte + utf8_char_len_at(pos->str, pos->len, pos->byte);
  utf16_pos_units(pos, *start);
  return true;
}

double regexp_advance_string_index(
  ant_t *js, const char *str, ant_offset_t len, double index, bool full_unicode
) {
  if (!(index > 0)) index = 0;
  index = floor(index);
  if (!full_unicode || index >= (double)len) return index + 1;
  utf16_pos_t pos;
  utf16_pos_init(&pos, str, len);
  if (pos.ascii) return index + 1;
  size_t byte = utf16_pos_seek(&pos, (size_t)index);
  bool pair = pos.units == (size_t)index && byte < pos.len && (unsigned char)str[byte] >= 0xF0;
  return index + (pair ? 2 : 1);
}

static ant_value_t regexp_build_indices_pair(ant_t *js, utf16_pos_t *pos, size_t start, size_t end) {
  if (start == ANT_REGEXP_UNSET) return Ant_Value_Undefined;

  ant_value_t pair = Ant_Array_Create(js);
  if (is_err(pair)) return pair;
  js_arr_push(js, pair, Ant_Value_FromNumber((double)utf16_pos_units(pos, start)));
  js_arr_push(js, pair, Ant_Value_FromNumber((double)utf16_pos_units(pos, end)));
  
  return pair;
}

static bool regexp_group_name_repeats(const compiled_regex_cache_entry_t *compiled, uint32_t index, uint32_t *first) {
  const regexp_group_name_t *entry = &compiled->re.names[index];
  for (uint32_t i = 0; i < index; i++) {
    const regexp_group_name_t *other = &compiled->re.names[i];
    if (other->length != entry->length || memcmp(other->name, entry->name, entry->length) != 0) continue;
    *first = i;
    return true;
  }
  return false;
}

static bool regexp_groups_shape_prepare(ant_t *js, compiled_regex_cache_entry_t *compiled, ant_object_t *groups) {
  if (compiled->groups_shape) return true;
  ant_shape_t *shape = groups->shape ? ant_shape_clone(groups->shape) : NULL;
  uint32_t *slot = shape ? malloc(sizeof(*slot) * compiled->re.name_count) : NULL;
  uint32_t slots = 0;
  bool ok = slot != NULL;

  for (uint32_t i = 0; ok && i < compiled->re.name_count; i++) {
    const regexp_group_name_t *entry = &compiled->re.names[i];
    uint32_t first;
    if (regexp_group_name_repeats(compiled, i, &first)) {
      slot[i] = slot[first];
      continue;
    }
    const char *key = intern_string(js, entry->name, entry->length);
    ok = key && ant_shape_add_interned(js, shape, key, ANT_PROP_ATTR_DEFAULT, &slot[i]);
    slots++;
  }

  if (!ok) {
    ant_shape_release(shape);
    free(slot);
    return false;
  }

  compiled->groups_shape = shape;
  compiled->groups_slot = slot;
  compiled->groups_slots = slots;
  return true;
}

__attribute__((noinline)) ant_value_t regexp_groups_from(
  ant_t *js, compiled_regex_cache_entry_t *compiled, const ant_value_t *values, uint32_t count
) {
  ant_value_t groups = Ant_Object_CreateBare(js);
  if (is_err(groups)) return groups;
  js_set_proto_init(groups, Ant_Value_Null);

  ant_object_t *object = js_obj_ptr(groups);
  bool shaped = object->prop_count == 0 && regexp_groups_shape_prepare(js, compiled, object) &&
    js_obj_ensure_prop_capacity(js, object, compiled->groups_slots);
  if (shaped) {
    ant_shape_retain(compiled->groups_shape);
    ant_shape_release(object->shape);
    object->shape = compiled->groups_shape;
    for (uint32_t i = 0; i < compiled->re.name_count; i++)
      ant_object_prop_set_unchecked(object, compiled->groups_slot[i], Ant_Value_Undefined);
  }

  for (uint32_t i = 0; i < compiled->re.name_count; i++) {
    const regexp_group_name_t *entry = &compiled->re.names[i];
    ant_value_t value = entry->group < count ? values[entry->group] : Ant_Value_Undefined;
    bool unset = vtype(value) == kTypeUndefined;
    if (shaped) {
      if (unset) continue;
      ant_object_prop_set_unchecked(object, compiled->groups_slot[i], value);
      gc_write_barrier(js, object, value);
      continue;
    }
    uint32_t first;
    if (unset && regexp_group_name_repeats(compiled, i, &first)) continue;
    ant_value_t status = setprop_cstr(js, groups, entry->name, entry->length, value);
    if (is_err(status)) return status;
  }

  return groups;
}

static ant_value_t regexp_groups_from_array(
  ant_t *js, compiled_regex_cache_entry_t *compiled, ant_value_t array, uint32_t count
) {
  ant_value_t inline_values[REGEXP_INLINE_CAPTURES];
  ant_value_t *values = count <= REGEXP_INLINE_CAPTURES ? inline_values : malloc(sizeof(*values) * count);
  if (!values) return js_mkerr(js, "oom");

  for (uint32_t i = 0; i < count; i++) values[i] = js_arr_get(js, array, (ant_offset_t)i);
  ant_value_t groups = regexp_groups_from(js, compiled, values, count);
  if (values != inline_values) free(values);
  return groups;
}

static ant_value_t regexp_build_indices_result(
  ant_t *js,
  compiled_regex_cache_entry_t *compiled,
  utf16_pos_t *pos,
  const size_t *ovector,
  uint32_t ovcount
) {
  ant_value_t indices_arr = Ant_Array_Create(js);
  if (is_err(indices_arr)) return indices_arr;

  for (uint32_t i = 0; i < ovcount; i++) {
    ant_value_t pair = regexp_build_indices_pair(js, pos, ovector[2*i], ovector[2*i+1]);
    if (is_err(pair)) return pair;
    js_arr_push(js, indices_arr, pair);
  }

  ant_value_t groups = Ant_Value_Undefined;
  if (compiled->re.name_count) groups = regexp_groups_from_array(js, compiled, indices_arr, ovcount);
  if (is_err(groups)) return groups;
  if (is_err(setprop_cstr(js, indices_arr, "groups", 6, groups))) return js_mkerr(js, "oom");
  return indices_arr;
}

static ant_value_t regexp_attach_exec_result(ant_t *js,const regexp_exec_result_ctx_t *ctx) {
  if (regexp_result_apply_shape(js, ctx)) return ctx->array;

  bool failed =
    is_err(setprop_cstr(js, ctx->array, "index", 5, ctx->index)) ||
    is_err(setprop_cstr(js, ctx->array, "input", 5, ctx->input)) ||
    is_err(setprop_cstr(js, ctx->array, "groups", 6, ctx->groups)) ||
    (ctx->with_indices && is_err(setprop_cstr(js, ctx->array, "indices", 7, ctx->indices)));
  return failed ? js_mkerr(js, "oom") : ctx->array;
}

__attribute__((noinline)) bool regexp_subject_has_js_line_breaks(const char *str, size_t len) {
  static _Thread_local struct {
    const char *str;
    size_t len;
    uint64_t epoch;
    bool found;
  } cache;

  uint64_t epoch = gc_strings_sweep_epoch();
  if (cache.str == str && cache.len == len && cache.epoch == epoch) return cache.found;

  bool found = memchr(str, '\r', len) != NULL;
  if (!found && !str_is_ascii(str)) {
    const char *at = str, *end = str + len;
    while (!found && (at = memchr(at, 0xE2, (size_t)(end - at))) && end - at >= 3) {
      found = (unsigned char)at[1] == 0x80 && ((unsigned char)at[2] == 0xA8 || (unsigned char)at[2] == 0xA9);
      at++;
    }
  }

  cache.str = str;
  cache.len = len;
  cache.epoch = epoch;
  cache.found = found;
  return found;
}

ant_value_t regexp_exec_result(
  ant_t *js, ant_value_t regexp, const compiled_regex_cache_entry_t *compiled, ant_value_t str_arg,
  utf16_pos_t *pos, double index, const size_t *ovector, uint32_t ovcount
) {
  const char *str_ptr = pos->str;
  bool has_indices = (compiled->re.tag & REGEXP_FLAG_HAS_INDICES) != 0;
  compiled_regex_cache_entry_t *named = (compiled_regex_cache_entry_t *)compiled;
  ant_value_t result_arr = Ant_Array_Create(js);
  if (is_err(result_arr)) return result_arr;
  for (uint32_t i = 0; i < ovcount; i++) {
    ant_value_t capture = regexp_capture_value(js, str_ptr, ovector, i);
    if (is_err(capture)) return capture;
    js_arr_push(js, result_arr, capture);
  }

  ant_value_t indices = Ant_Value_Undefined;
  if (has_indices) {
    indices = regexp_build_indices_result(js, named, pos, ovector, ovcount);
    if (is_err(indices)) return indices;
  }

  ant_value_t groups = Ant_Value_Undefined;
  if (compiled->re.name_count && compiled->re.names) {
    groups = regexp_groups_from_array(js, named, result_arr, ovcount);
    if (is_err(groups)) return groups;
  }

  return regexp_attach_exec_result(js, &(regexp_exec_result_ctx_t) {
    .array = result_arr,
    .index = Ant_Value_FromNumber(index),
    .input = str_arg,
    .groups = groups,
    .indices = indices,
    .with_indices = has_indices,
  });
}

static __attribute__((noinline))
ant_value_t regexp_exec_general(ant_t *js, ant_value_t regexp, ant_value_t str_arg, bool truthy_only) {
  if (!regexp_has_internal_slots(js, regexp))
    return js_mkerr_typed(js, JS_ERR_TYPE, "RegExp.prototype.exec called on incompatible receiver");

  compiled_regex_cache_entry_t *compiled_hint;
  uint8_t flags_mask = regexp_flags_mask(js, regexp, &compiled_hint);

  double li = 0;
  ant_object_t *lastindex_obj = js_obj_ptr(regexp);
  uint32_t lastindex_slot = REGEXP_LAST_INDEX_SLOT;
  ant_value_t li_val = Ant_Value_Undefined;
  bool known = lastindex_obj && !lastindex_obj->flags.is_exotic && js->regex_state &&
    lastindex_obj->shape == js->regex_state->instance_shape.shape;
  if (!known) known = regexp_lastindex_fast_location(compiled_hint, regexp, &lastindex_obj, &lastindex_slot);
  if (known && !is_tagged(li_val = ant_object_prop_get_unchecked(lastindex_obj, lastindex_slot))) li = Ant_Value_AsNumberUnchecked(li_val);
  else {
    ant_value_t status = regexp_read_lastindex_slow(js, compiled_hint, regexp, str_arg, &li);
    if (is_err(status)) return status;
    flags_mask = regexp_flags_mask(js, regexp, &compiled_hint);
  }

  regexp_fast_t fast = {
    .compiled = regex_get_or_compile(js, regexp, flags_mask, compiled_hint),
    .flags = flags_mask,
  };
  if (!fast.compiled) {
    if (!(flags_mask & (REGEXP_FLAG_GLOBAL | REGEXP_FLAG_STICKY))) return Ant_Value_Null;
    ant_value_t stored = regexp_set_lastindex(js, NULL, regexp, Ant_Value_FromNumber(0));
    return is_err(stored) ? stored : Ant_Value_Null;
  }
  regexp_lastindex_cache_location(js, fast.compiled, regexp);
  return regexp_exec_run(js, regexp, &fast, li, str_arg, truthy_only);
}

__attribute__((aligned(16)))
ant_value_t regexp_exec_internal(ant_t *js, ant_value_t regexp, ant_value_t str_arg, bool truthy_only) {
  ant_regex_state_t *state = js->regex_state;
  if (!state || vtype(regexp) != kTypeObject) return regexp_exec_general(js, regexp, str_arg, truthy_only);
  ant_object_t *obj = (ant_object_t *)vptr(regexp);
  if (obj->shape != state->instance_shape.shape || obj->flags.is_exotic)
    return regexp_exec_general(js, regexp, str_arg, truthy_only);
  compiled_regex_cache_entry_t *compiled = obj->native_tag == REGEXP_NATIVE_TAG
    ? obj->native_ptr
    : js_get_native(regexp, REGEXP_NATIVE_TAG);
  if (!compiled) compiled = regex_get_or_compile(js, regexp, regexp_flags_mask(js, regexp, NULL), NULL);
  if (!compiled) return regexp_exec_general(js, regexp, str_arg, truthy_only);
  ant_value_t li_val = ant_object_prop_get_unchecked(obj, REGEXP_LAST_INDEX_SLOT);
  if (vtype(li_val) != kTypeNumber) return regexp_exec_general(js, regexp, str_arg, truthy_only);

  regexp_fast_t fast = {
    .obj = obj, .compiled = compiled,
    .li_slot = REGEXP_LAST_INDEX_SLOT, .flags = compiled->re.tag,
  };
  return regexp_exec_run(js, regexp, &fast, Ant_Value_AsNumberUnchecked(li_val), str_arg, truthy_only);
}

ant_value_t builtin_regexp_exec(ant_params_t) {
  ant_value_t str_arg = nargs > 0 ? args[0] : js_mkstr(js, "undefined", 9);
  if (vtype(str_arg) != kTypeString) {
    if (!regexp_has_internal_slots(js, call_this))
      return js_mkerr_typed(js, JS_ERR_TYPE, "RegExp.prototype.exec called on incompatible receiver");
    str_arg = js_template_to_string(js, str_arg);
    if (is_err(str_arg)) return str_arg;
  }

  return regexp_exec_internal(js, call_this, str_arg, false);
}

bool regexp_named_capture(void *ctx, const char *name, size_t len, repl_capture_t *out) {
  const regexp_named_ctx_t *named = ctx;
  const compiled_regex_cache_entry_t *compiled = named->compiled;
  for (uint32_t i = 0; i < compiled->re.name_count; i++) {
    const regexp_group_name_t *entry = &compiled->re.names[i];
    if (entry->length != len || memcmp(entry->name, name, len) != 0) continue;
    if (entry->group >= named->ovcount) continue;
    size_t start = named->ovector[2 * entry->group];
    if (start == ANT_REGEXP_UNSET) continue;
    *out = (repl_capture_t){ named->str + start, (size_t)(named->ovector[2 * entry->group + 1] - start) };
    return true;
  }
  return true;
}

static ant_value_t regexp_exec_with_exec_fn(ant_t *js, ant_value_t rx, ant_value_t str, ant_value_t exec_fn) {
  if (vtype(exec_fn) == kTypeFunction || vtype(exec_fn) == kTypeBuiltin) {
    ant_value_t call_args[1] = { str };
    ant_value_t result = sv_vm_call(js->vm, js, exec_fn, rx, call_args, 1, NULL, Ant_Value_Undefined);
    if (is_err(result)) return result;
    if (!is_object_type(result) && vtype(result) != kTypeNull)
      return js_mkerr_typed(js, JS_ERR_TYPE, "RegExp exec returned non-object");
    return result;
  }

  ant_value_t call_args[1] = { str };
  return sv_call_native_this(js, builtin_regexp_exec, rx, call_args, 1);
}

ant_value_t regexp_exec_abstract(ant_t *js, ant_value_t rx, ant_value_t str) {
  ant_value_t exec_fn = js_getprop_fallback(js, rx, "exec");
  if (is_err(exec_fn)) return exec_fn;
  return regexp_exec_with_exec_fn(js, rx, str, exec_fn);
}

ant_value_t regexp_read_flags(ant_t *js, ant_value_t rx, bool *global, bool *full_unicode) {
  ant_value_t flags_val = js_getprop_fallback(js, rx, "flags");
  if (is_err(flags_val)) return flags_val;
  ant_value_t flags_str = js_template_to_string(js, flags_val);
  if (is_err(flags_str)) return flags_str;
  if (global) *global = regexp_flags_have(js, flags_str, 'g');
  if (full_unicode) *full_unicode = regexp_flags_have(js, flags_str, 'u') || regexp_flags_have(js, flags_str, 'v');
  return flags_str;
}

static inline const regexp_result_shape_t *regexp_result_plain(ant_t *js, ant_value_t result, ant_object_t **array) {
  if (vtype(result) != kTypeArray) return NULL;
  ant_regex_state_t *state = js->regex_state;
  const ant_shape_t *shape = (*array = js_obj_ptr(result))->shape;
  if (shape == state->result_shape.shape) return &state->result_shape;
  return shape == state->result_indices_shape.shape ? &state->result_indices_shape : NULL;
}

bool regexp_result_strings(ant_t *js, ant_value_t result, ant_offset_t ncaptures) {
  ant_object_t *array;
  if (!regexp_result_plain(js, result, &array) || js_arr_len(js, result) != ncaptures + 1) return false;
  for (ant_offset_t i = 0; i <= ncaptures; i++) {
    uint8_t type = vtype(js_arr_get(js, result, i));
    if (type != kTypeString && (i == 0 || type != kTypeUndefined)) return false;
  }
  return true;
}

ant_value_t regexp_result_get(ant_t *js, ant_value_t result, size_t index) {
  ant_object_t *array;
  if (regexp_result_plain(js, result, &array)) {
    ant_value_t value = js_arr_get(js, result, (ant_offset_t)index);
    if (vtype(value) != kTypeUndefined) return value;
  }

  char key[24];
  size_t at = sizeof(key);
  do key[--at] = (char)('0' + index % 10); while ((index /= 10) != 0);
  return js_getprop_fallback_len(js, result, key + at, sizeof(key) - at);
}

ant_value_t regexp_result_length(ant_t *js, ant_value_t result, size_t *out) {
  ant_object_t *array;
  if (regexp_result_plain(js, result, &array)) {
    *out = (size_t)js_arr_len(js, result);
    return Ant_Value_Undefined;
  }
  ant_value_t length = js_getprop_fallback(js, result, "length");
  if (is_err(length)) return length;
  return js_to_length_fast(js, length, out);
}

ant_value_t regexp_result_index(ant_t *js, ant_value_t result) {
  ant_object_t *array;
  const regexp_result_shape_t *plain = regexp_result_plain(js, result, &array);
  return plain ? ant_object_prop_get_unchecked(array, plain->index_slot) : js_getprop_fallback(js, result, "index");
}

ant_value_t regexp_result_groups(ant_t *js, ant_value_t result) {
  ant_object_t *array;
  const regexp_result_shape_t *plain = regexp_result_plain(js, result, &array);
  return plain ? ant_object_prop_get_unchecked(array, plain->groups_slot) : js_getprop_fallback(js, result, "groups");
}

ant_value_t regexp_last_index_get(ant_t *js, ant_value_t rx, double *out) {
  ant_value_t value = js_getprop_fallback(js, rx, "lastIndex");
  if (is_err(value)) return value;

  size_t length = 0;
  ant_value_t status = js_to_length_fast(js, value, &length);
  if (is_err(status)) return status;

  *out = (double)length;
  return Ant_Value_Undefined;
}

ant_value_t regexp_last_index_put(ant_t *js, ant_value_t rx, double value) {
  ant_value_t stored = js_setprop_throw(js, rx, js_mkstr(js, "lastIndex", 9), false, 0, Ant_Value_FromNumber(value));
  return is_err(stored) ? stored : Ant_Value_Undefined;
}

ant_value_t regexp_advance_last_index(ant_t *js, ant_value_t rx, ant_value_t str, bool full_unicode) {
  double index;
  ant_value_t status = regexp_last_index_get(js, rx, &index);
  if (is_err(status)) return status;

  ant_offset_t len, off = vstr(js, str, &len);
  double next = regexp_advance_string_index(js, (const char *)(uintptr_t)off, len, index, full_unicode);
  return regexp_last_index_put(js, rx, next);
}

bool regexp_exec_truthy_try_fast(
  ant_t *js,
  ant_value_t call_func,
  ant_value_t regexp,
  ant_value_t arg,
  ant_value_t *out_result
) {
  if (!out_result || vtype(call_func) != kTypeBuiltin) return false;
  if (!js_cfunc_same_entrypoint(call_func, builtin_regexp_exec)) return false;
  if (!is_object_type(regexp) || vtype(arg) != kTypeString) return false;

  ant_value_t result = regexp_exec_internal(js, regexp, arg, true);
  if (is_err(result)) {
    *out_result = result;
    return true;
  }

  *out_result = mkval(kTypeBool, vtype(result) != kTypeNull ? 1 : 0);
  return true;
}

ant_value_t builtin_regexp_test(ant_params_t) {
  if (!is_object_type(call_this))
    return js_mkerr_typed(js, JS_ERR_TYPE, "test called on non-object");
  ant_value_t str_arg = nargs > 0 ? args[0] : js_mkstr(js, "undefined", 9);
  if (vtype(str_arg) != kTypeString) str_arg = js_template_to_string(js, str_arg);
  if (is_err(str_arg)) return str_arg;
  regexp_fast_t fast;
  if (regexp_fast_get(js, call_this, REGEXP_FAST_PRISTINE, &fast)) {
    ant_value_t result = regexp_exec_internal(js, call_this, str_arg, true);
    return is_err(result) ? result : mkval(kTypeBool, vtype(result) != kTypeNull ? 1 : 0);
  }
  ant_value_t exec_fn = js_getprop_fallback(js, call_this, "exec");
  if (is_err(exec_fn)) return exec_fn;

  ant_value_t result;
  if (vtype(exec_fn) == kTypeBuiltin && js_cfunc_same_entrypoint(exec_fn, builtin_regexp_exec)) {
    result = regexp_exec_internal(js, call_this, str_arg, true);
  } else result = regexp_exec_with_exec_fn(js, call_this, str_arg, exec_fn);
  
  if (is_err(result)) return result;
  return mkval(kTypeBool, vtype(result) != kTypeNull ? 1 : 0);
}
