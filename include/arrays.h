#pragma once

#include <limits.h>
#include "internal.h"

#include "gc.h"
#include "gc/objects.h"

#define PROXY_AWARE_LENGTH_OR_RETURN(obj_expr, out_var)                       \
  ant_offset_t out_var = 0;                                                   \
  do {                                                                        \
    ant_value_t _len_result = proxy_aware_length(js, (obj_expr), &(out_var)); \
    if (is_err(_len_result)) return _len_result;                              \
  } while (0)

static constexpr ant_offset_t ARRAY_LIKE_MAX_LENGTH = 9007199254740991;
static constexpr ant_offset_t ARRAY_DENSE_GAP = 1024;
static constexpr ant_offset_t ARRAY_DENSE_MAX_JUMP = 1 << 18;
static constexpr ant_value_t JS_SETPROP_ARRAY_NOT_HANDLED = Ant_SentinelTag("SPNH");

typedef enum {
  OBJECT_FILL_NONE,
  OBJECT_FILL_DONE,
  OBJECT_FILL_RESUME,
} object_fill_t;

ant_value_t array_method_has_index(ant_t *js, ant_value_t arr, ant_offset_t idx);
ant_value_t array_method_get_index(ant_t *js, ant_value_t arr, ant_offset_t idx);
ant_value_t array_method_ordered_element(ant_t *js, ant_value_t arr, ant_offset_t idx, ant_value_t *out);

bool is_array_index(const char *key, ant_offset_t klen);
bool parse_array_index(const char *key, size_t klen, ant_offset_t max_len, unsigned long *out_idx);

ant_object_t *array_obj_ptr(ant_value_t obj);
ant_object_t *real_array_obj_ptr(ant_value_t obj);

bool array_may_have_holes(ant_value_t obj);
bool array_may_have_dense_elements(ant_value_t obj);

void array_mark_may_have_holes(ant_value_t obj);
void array_mark_packed(ant_value_t obj);
void array_define_or_set_index(ant_t *js, ant_value_t obj, const char *key, size_t klen);

ant_offset_t get_array_length(ant_t *js, ant_value_t arr);
ant_value_t array_like_length_checked(ant_t *js, ant_value_t obj, ant_offset_t *out);

ant_offset_t get_dense_buf(ant_value_t arr);
ant_object_t *dense_obj(ant_offset_t doff);
ant_value_t *dense_data(ant_offset_t doff);
ant_offset_t dense_capacity(ant_offset_t doff);
ant_value_t dense_get(ant_offset_t doff, ant_offset_t idx);
object_fill_t arr_fill_object_values(ant_t *js, ant_object_t *ptr, ant_value_t *out, uint32_t *resume);

ant_value_t Ant_Array_CreateFromBlock(ant_t *js, gc_shared_elements_t *block, bool copy);
ant_value_t Ant_Array_CreateFromElements(ant_t *js, const ant_value_t *values, uint32_t count, uint32_t capacity, bool has_holes);
__attribute__((cold)) bool Ant_Array_UnshareSlow(ant_t *js, ant_object_t *ptr, uint32_t min_cap);
__attribute__((cold)) bool Ant_Array_TryUnshare(ant_t *js, ant_object_t *ptr);

static inline bool Ant_Array_Unshare(ant_t *js, ant_object_t *ptr) {
  return !ptr || __builtin_expect(!ant_array_is_shared(ptr), 1) || Ant_Array_UnshareSlow(js, ptr, 0);
}

static inline bool Ant_Array_UnshareValue(ant_t *js, ant_value_t value) {
  uint8_t type = vtype(value);
  return (type != kTypeArray && type != kTypeObject) || Ant_Array_Unshare(js, (ant_object_t *)vptr(value));
}

static inline bool Ant_Array_UnshareForAppend(ant_t *js, ant_value_t value, uint32_t added) {
  uint8_t type = vtype(value);
  if (type != kTypeArray && type != kTypeObject) return true;
  ant_object_t *ptr = (ant_object_t *)vptr(value);
  return __builtin_expect(!ant_array_is_shared(ptr), 1) || Ant_Array_UnshareSlow(js, ptr, ptr->u.array.len + added);
}

void dense_set(ant_t *js, ant_offset_t doff, ant_offset_t idx, ant_value_t val);
void dense_set_owned(ant_t *js, ant_offset_t doff, ant_offset_t idx, ant_value_t val);
ant_offset_t dense_grow(ant_t *js, ant_value_t arr, ant_offset_t needed);

ant_value_t arr_get(ant_t *js, ant_value_t arr, ant_offset_t idx);
void arr_set_owned(ant_t *js, ant_value_t arr, ant_offset_t idx, ant_value_t val);

static inline void arr_set(ant_t *js, ant_value_t arr, ant_offset_t idx, ant_value_t val) {
  if (Ant_Array_UnshareValue(js, arr)) arr_set_owned(js, arr, idx, val);
}

bool arr_own_dense_element(ant_t *js, ant_value_t arr, const char *key, size_t klen, ant_value_t *out);
bool arr_has_own(ant_t *js, ant_value_t arr, ant_offset_t idx);

bool array_length_readonly(ant_t *js, ant_value_t arr);
bool array_result_extensible(ant_value_t result);
bool array_result_plain(ant_value_t result);

ant_value_t array_result_set_slow(ant_t *js, ant_value_t result, bool fresh, ant_offset_t idx, ant_value_t val);
ant_value_t mkarr_dense_literal_capacity(ant_t *js, const ant_value_t *elements, uint32_t count, bool exact_capacity);

void arr_del(ant_t *js, ant_value_t arr, ant_offset_t idx);
ant_value_t array_alloc_intrinsic(ant_t *js, ant_value_t source, ant_offset_t length_hint);
ant_value_t array_alloc_from_ctor_with_length(ant_t *js, ant_value_t ctor, ant_offset_t length_hint);
ant_value_t array_alloc_from_ctor(ant_t *js, ant_value_t ctor);
ant_value_t array_species_create(ant_t *js, ant_value_t receiver, ant_offset_t length, bool *intrinsic);

__attribute__((noinline)) bool array_length_readonly_slow(ant_t *js, ant_value_t arr);
__attribute__((noinline, cold)) ant_value_t array_length_write_ignored(ant_t *js, ant_value_t value, bool *declined);
__attribute__((noinline)) bool array_store_reaches_proto_slow(ant_t *js, ant_value_t arr, uint64_t idx);

ant_value_t array_length_readonly_error(ant_t *js);
ant_value_t set_declined(bool *declined, ant_value_t value);
ant_value_t array_grow_readonly_result(ant_t *js, uint64_t idx, ant_value_t value, bool *declined);
ant_value_t validate_array_length(ant_t *js, ant_value_t v);
ant_value_t array_length_range_error(ant_t *js);

static inline bool array_length_is_valid(double length) {
  return length >= 0 && length < 4294967296.0 && length == (uint32_t)length;
}

ant_value_t check_object_extensibility(ant_t *js, ant_value_t obj, const char *key, size_t len);
ant_value_t check_object_extensibility_index(ant_t *js, ant_value_t obj, uint64_t idx);
ant_value_t check_object_extensibility_symbol(ant_t *js, ant_value_t obj, ant_value_t sym);

void array_len_set(ant_t *js, ant_value_t obj, ant_offset_t new_len);
bool array_length_has_guarded_elements(ant_object_t *ptr);
void array_length_set_unguarded(ant_t *js, ant_value_t obj, ant_offset_t new_len);
bool array_length_set_shared(ant_t *js, ant_value_t obj, ant_object_t *ptr, ant_offset_t new_len);
bool array_proto_chain_plain(ant_t *js, ant_object_t *arr);
bool array_elements_proto_plain(ant_t *js, ant_object_t *ptr);
bool array_like_lacks_elements(ant_t *js, ant_value_t obj);

ant_object_t *array_dense_source(ant_t *js, ant_value_t arr);
bool array_search_eq(ant_t *js, ant_value_t elem, ant_value_t search);
bool array_store_reaches_proto(ant_t *js, ant_value_t arr, ant_object_t *ptr, uint64_t idx);
bool own_key_is_array_index(const char *key, size_t key_len, unsigned long *out_idx);

ant_value_t array_truncate_length(ant_t *js, ant_value_t obj, ant_offset_t new_len, ant_offset_t *out_len);
ant_value_t array_truncate_stopped_error(ant_t *js, ant_offset_t final_len);

bool arr_fill_numeric_typed(ant_t *js, ant_value_t arr, const TypedArrayData *ta);
bool arr_fill_dense_values(ant_value_t arr, ant_offset_t doff, ant_offset_t len);

ant_value_t proxy_read_target(ant_t *js, ant_value_t obj);
ant_value_t proxy_aware_length_slow(ant_t *js, ant_value_t obj, ant_offset_t *out_len);

bool js_arr_get_own_slow(ant_t *js, ant_value_t arr, ant_offset_t idx, ant_value_t *out);
bool array_method_dense_element(ant_value_t arr, ant_offset_t idx, ant_value_t *out);
ant_object_t *array_method_elements(ant_value_t arr);

ant_value_t array_method_element_slow(
  ant_t *js, ant_value_t arr,
  ant_offset_t idx, ant_value_t *out
);

ant_value_t mkarr_dense_shaped(
  ant_t *js, ant_shape_t *shape,
  const ant_value_t *elements, uint32_t count
);

ant_value_t alloc_array_with_proto_capacity(
  ant_t *js, ant_value_t proto, uint32_t minimum_capacity,
  uint32_t overwritten_prefix, bool exact_capacity
);

static inline bool array_dense_storage(const ant_object_t *ptr) {
  return ptr && ptr->flags.fast_array && !ptr->flags.is_exotic && ptr->u.array.data;
}

static inline bool array_dense_covers(const ant_object_t *ptr, ant_offset_t n) {
  return array_dense_storage(ptr) && n <= ptr->u.array.len && n <= ptr->u.array.cap;
}

static inline bool array_index_within_dense_reach(uint64_t idx, uint64_t dense_len) {
  return idx < ARRAY_DENSE_GAP || (idx < dense_len * 4 && idx < dense_len + ARRAY_DENSE_MAX_JUMP);
}

static inline bool array_dense_read(const ant_object_t *ptr, ant_offset_t idx, ant_value_t *out) {
  if (!array_dense_storage(ptr) || idx >= ptr->u.array.len || idx >= ptr->u.array.cap) return false;
  ant_value_t value = ptr->u.array.data[idx];
  if (is_empty_slot(value)) return false;
  *out = value;
  return true;
}

static inline bool js_arr_get_own(
  ant_t *js, ant_value_t arr, const ant_object_t *elems, ant_offset_t idx, ant_value_t *out
) {
  return array_dense_read(elems, idx, out) || js_arr_get_own_slow(js, arr, idx, out);
}

static inline ant_value_t array_method_element(
  ant_t *js, ant_value_t arr, ant_object_t *elems, ant_offset_t idx, ant_value_t *out
) {
  if (__builtin_expect(array_dense_read(elems, idx, out), 1)) return Ant_Value_True;
  return array_method_element_slow(js, arr, idx, out);
}

static inline ant_value_t array_result_set(ant_t *js, ant_value_t result, bool fresh, ant_offset_t idx, ant_value_t val) {
  ant_object_t *ptr = fresh && vtype(result) == kTypeArray ? (ant_object_t *)vptr(result) : NULL;
  
  if (!array_dense_storage(ptr) || idx > ptr->u.array.len || idx >= ptr->u.array.cap || is_empty_slot(val))
    return array_result_set_slow(js, result, fresh, idx, val);

  ptr->u.array.data[idx] = val;
  if (idx == ptr->u.array.len) {
    ptr->u.array.len = (uint32_t)idx + 1;
    ptr->flags.dense_length_fits = 1;
  }

  ptr->flags.may_have_dense_elements = 1;
  gc_write_barrier_elem(js, ptr, (uint32_t)idx, val);
  
  return Ant_Value_Undefined;
}

static inline ant_value_t proxy_aware_length(ant_t *js, ant_value_t obj, ant_offset_t *out_len) {
  if (vtype(obj) == kTypeArray) {
    const ant_object_t *ptr = (const ant_object_t *)vptr(obj);
    
    if (ant_object_is_array(ptr) && !ptr->flags.is_exotic) {
      *out_len = (ant_offset_t)ptr->u.array.len;
      return Ant_Value_Undefined;
    }
  }
  
  return proxy_aware_length_slow(js, obj, out_len);
}

static inline const ant_value_t *array_dense_view(const ant_object_t *ptr, int *len_out) {
  static const ant_value_t empty[1] = {0};
  if (!ptr || !ptr->flags.fast_array || ptr->flags.is_exotic) return NULL;

  ant_offset_t len = ptr->u.array.len;
  if (len == 0) { *len_out = 0; return empty; }
  if (!ptr->u.array.data) return NULL;
  if (len > ptr->u.array.cap || len > (ant_offset_t)INT_MAX) return NULL;

  const ant_value_t *src = ptr->u.array.data;
  if (ptr->flags.may_have_holes) {
    for (ant_offset_t i = 0; i < len; i++) if (is_empty_slot(src[i])) return NULL;
  }
  #ifdef ANT_DEBUG_BUILD
  else {
    for (ant_offset_t i = 0; i < len; i++)
      Ant_Assert(!is_empty_slot(src[i]), "packed array contains an empty slot");
  }
  #endif

  *len_out = (int)len;
  return src;
}
