#pragma once

#include "pool.h"
#include "types.h"
#include "value.h"
#include "string/flat.h"

static constexpr size_t STR_BUILDER_TAIL_CAP = 256;

typedef struct ant_builder_chunk {
  struct ant_builder_chunk *next;
  ant_value_t value;
} ant_builder_chunk_t;

struct ant_string_builder {
  ant_offset_t len;
  ant_value_t snapshot;
  ant_builder_chunk_t *head;
  ant_builder_chunk_t *chunk_tail;
  ant_value_t cached;
  uint16_t tail_len;
  uint8_t ascii_state;
  uint8_t in_remember_set;
  char tail[STR_BUILDER_TAIL_CAP];
};

ant_offset_t rope_len(ant_value_t value);
uint16_t rope_depth(ant_value_t value);
ant_rope_heap_t *assert_rope_ptr(ant_value_t value);

ant_value_t rope_flatten(ant_t *js, ant_value_t rope);
ant_value_t rope_cached_flat(ant_value_t value);
ant_value_t js_mkrope(ant_t *js, ant_value_t left, ant_value_t right, ant_offset_t total_len, uint16_t depth);

ant_offset_t builder_len(ant_value_t value);
ant_value_t builder_flatten(ant_t *js, ant_value_t builder);
ant_string_builder_t *assert_builder_ptr(ant_value_t value);

static inline bool str_is_heap_rope(ant_value_t value) {
  return vtype(value) == kTypeString && ((vdata(value) & STR_HEAP_TAG_MASK) == STR_HEAP_TAG_ROPE);
}

static inline bool str_is_heap_builder(ant_value_t value) {
  return vtype(value) == kTypeString && ((vdata(value) & STR_HEAP_TAG_MASK) == STR_HEAP_TAG_BUILDER);
}

static inline ant_rope_heap_t *ant_str_rope_ptr(ant_value_t value) {
  return (ant_rope_heap_t *)vptr_masked(value, STR_HEAP_TAG_MASK);
}

static inline ant_string_builder_t *ant_str_builder_ptr(ant_value_t value) {
  return (ant_string_builder_t *)vptr_masked(value, STR_HEAP_TAG_MASK);
}

static inline ant_value_t ant_mkrope_value(ant_rope_heap_t *rope) {
  return mkref_tagged(kTypeString, rope, STR_HEAP_TAG_ROPE);
}

static inline ant_value_t ant_mkbuilder_value(ant_string_builder_t *builder) {
  return mkref_tagged(kTypeString, builder, STR_HEAP_TAG_BUILDER);
}
