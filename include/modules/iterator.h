#pragma once

#include "types.h"
#include "arrays.h"
#include "internal.h"

typedef enum: uint32_t {
  ARR_ITER_VALUES = 0,
  ARR_ITER_KEYS = 1,
  ARR_ITER_ENTRIES = 2
} array_iter_kind_t;

typedef bool (*js_iter_advance_fn)(ant_t *js, iterator_t *it, ant_value_t *out);
typedef ant_value_t (*iter_pair_fn)(ant_t *js, void *ctx, ant_value_t name, ant_value_t value);

struct iterator {
  ant_value_t iterator;
  ant_value_t next_fn;
  js_iter_advance_fn advance;
};

static constexpr uint32_t STRING_ITERATOR_NATIVE_TAG = Ant_NativeTag("STRI");
static constexpr uint32_t ARRAY_ITERATOR_NATIVE_TAG = Ant_NativeTag("ARRI");

static constexpr uint32_t ITER_STATE_KIND_SHIFT = 28;
static constexpr uint32_t ITER_STATE_INDEX_MASK = 0x0FFFFFFFU;

static inline uint32_t iter_state_pack(uint32_t kind, uint32_t index) {
  return (kind << ITER_STATE_KIND_SHIFT) | (index & ITER_STATE_INDEX_MASK);
}

static inline uint32_t iter_state_kind(uint32_t state) {
  return state >> ITER_STATE_KIND_SHIFT;
}

static inline uint32_t iter_state_index(uint32_t state) {
  return state & ITER_STATE_INDEX_MASK;
}

__attribute__((cold, minsize)) 
void init_iterator_module(ant_t *js);

void cleanup_iterator_module(ant_t *js);
void js_iter_close(ant_t *js, iterator_t *it);
void js_iter_register_advance(ant_t *js, ant_value_t proto, js_iter_advance_fn fn);
js_iter_advance_fn js_iter_find_advance(ant_t *js, ant_value_t iterator, ant_value_t next_fn);

bool js_iter_open(ant_t *js, ant_value_t iterable, iterator_t *it);
bool js_iter_open_method(ant_t *js, ant_value_t iterable, ant_value_t iter_fn, iterator_t *it);
bool js_iter_next(ant_t *js, iterator_t *it, ant_value_t *out);
bool js_iter_is_array_values(ant_value_t iterator, ant_value_t next, ant_value_t source);

ant_value_t js_iter_result(ant_t *js, bool has_value, ant_value_t value);
ant_value_t js_array_iterator_at(ant_t *js, ant_value_t array, uint32_t index);
ant_value_t js_string_iterator_at(ant_t *js, ant_value_t str, uint32_t offset);
ant_value_t js_get_async_iterator(ant_t *js, ant_value_t iterable);

ant_value_t Ant_Iterator_CreateResult(ant_t *js, ant_value_t value, bool done);
ant_value_t Ant_Iterator_ToList(ant_t *js, ant_value_t iterable, const char *not_iterable);

ant_value_t iter_foreach(ant_t *js, ant_value_t iterable, iter_callback_t cb, void *ctx);
ant_value_t iter_foreach_method(ant_t *js, ant_value_t iterable, ant_value_t iter_method, iter_callback_t cb, void *ctx);
ant_value_t make_array_iterator(ant_t *js, ant_value_t array, array_iter_kind_t kind);
ant_value_t Ant_Iterator_ForEachPair(ant_t *js, ant_value_t iterable, ant_value_t iter_fn, iter_pair_fn visit, void *ctx);
ant_value_t iter_read_entry_slow(ant_t *js, ant_value_t entry, const char *name, ant_value_t pair[2]);

static inline ant_value_t js_iter_next_result(ant_t *js, ant_value_t call_this, js_iter_advance_fn advance) {
  iterator_t it = { .iterator = call_this };
  ant_value_t value = Ant_Value_Undefined;
  bool has_value = advance(js, &it, &value);
  return js_iter_result(js, has_value, value);
}

static inline ant_value_t iter_read_entry(ant_t *js, ant_value_t entry, const char *name, ant_value_t pair[2]) {
  const ant_object_t *ptr = vtype(entry) == kTypeArray ? js_obj_ptr(entry) : NULL;
  if (array_dense_read(ptr, 0, &pair[0]) && array_dense_read(ptr, 1, &pair[1])) return Ant_Value_Undefined;
  return iter_read_entry_slow(js, entry, name, pair);
}
