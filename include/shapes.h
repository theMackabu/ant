#pragma once

#include "types.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct ant_shape_heap {
  size_t bytes;
  size_t pool_len;
  void *pool;
} ant_shape_heap_t;

#ifndef ANT_INOBJ_BASE_SLOTS
#define ANT_INOBJ_BASE_SLOTS 4u
#endif

#define ANT_INOBJ_WIDE_SLOTS 8u
#define ANT_INOBJ_LARGE_SLOTS 16u
#define ANT_INOBJ_MAX_SLOTS ANT_INOBJ_LARGE_SLOTS

static constexpr unsigned ANT_PROP_ATTR_WRITABLE      = 1u << 0;
static constexpr unsigned ANT_PROP_ATTR_ENUMERABLE    = 1u << 1;
static constexpr unsigned ANT_PROP_ATTR_CONFIGURABLE  = 1u << 2;
static constexpr unsigned ANT_PROP_ATTR_STRING_LENGTH = 1u << 3;

static constexpr unsigned ANT_PROP_ATTR_DEFAULT = 
  ANT_PROP_ATTR_WRITABLE   | 
  ANT_PROP_ATTR_ENUMERABLE | 
  ANT_PROP_ATTR_CONFIGURABLE;

static constexpr unsigned ANT_PROP_ATTR_METHOD =
  ANT_PROP_ATTR_WRITABLE |
  ANT_PROP_ATTR_CONFIGURABLE;

typedef enum {
  ANT_SHAPE_KEY_STRING = 0,
  ANT_SHAPE_KEY_SYMBOL = 1,
  ANT_SHAPE_KEY_DELETED = 2,
} ant_shape_key_type_t;

typedef struct {
  ant_shape_key_type_t type;
  union {
    const char *interned;
    ant_offset_t sym_off;
  } key;
  uint8_t attrs;
  uint8_t has_getter;
  uint8_t has_setter;
  ant_value_t getter;
  ant_value_t setter;
} ant_shape_prop_t;

static constexpr size_t ANT_SHAPE_REF_COUNT_OFFSET = 0;
static constexpr size_t ANT_SHAPE_INDEX_KEYS_OFFSET = 21 + 3 * sizeof(void *);
static constexpr size_t ANT_SHAPE_THEN_OFFSET = ANT_SHAPE_INDEX_KEYS_OFFSET + 2;

static constexpr size_t ANT_SHAPE_COUNT_OFFSET = 4;
static constexpr size_t ANT_SHAPE_INOBJ_LIMIT_OFFSET = 12;
#if UINTPTR_MAX == UINT64_MAX
static constexpr size_t ANT_SHAPE_PROTO_OFFSET = 112;
static constexpr size_t ANT_SHAPE_EXOTIC_OPS_OFFSET = 120;
#elif UINTPTR_MAX == UINT32_MAX
static constexpr size_t ANT_SHAPE_PROTO_OFFSET = 88;
static constexpr size_t ANT_SHAPE_EXOTIC_OPS_OFFSET = 96;
#endif

static constexpr uint8_t ANT_SHAPE_INDEX_NAMES = 1u << 0;
static constexpr uint8_t ANT_SHAPE_INDEX_CHARS = 1u << 1;

static inline uint8_t ant_shape_index_keys(const ant_shape_t *shape) {
  return shape ? *(const uint8_t *)((const char *)shape + ANT_SHAPE_INDEX_KEYS_OFFSET) : 0;
}

static inline bool ant_shape_may_have_index_keys(const ant_shape_t *shape) {
  return (ant_shape_index_keys(shape) & ANT_SHAPE_INDEX_NAMES) != 0;
}

static inline bool ant_shape_has_index_chars(const ant_shape_t *shape) {
  return (ant_shape_index_keys(shape) & ANT_SHAPE_INDEX_CHARS) != 0;
}

static inline bool ant_shape_may_have_then(const ant_shape_t *shape) {
  return *(const bool *)((const char *)shape + ANT_SHAPE_THEN_OFFSET);
}

static inline ant_value_t ant_shape_proto(const ant_shape_t *shape) {
  return shape ? *(const ant_value_t *)((const char *)shape + ANT_SHAPE_PROTO_OFFSET) : (ant_value_t)0;
}

static inline const void *ant_shape_exotic_ops(const ant_shape_t *shape) {
  return shape ? *(const void *const *)((const char *)shape + ANT_SHAPE_EXOTIC_OPS_OFFSET) : NULL;
}

static inline uint8_t ant_shape_get_inobj_limit(const ant_shape_t *shape) {
  return shape ? *((const uint8_t *)shape + ANT_SHAPE_INOBJ_LIMIT_OFFSET) : (uint8_t)ANT_INOBJ_BASE_SLOTS;
}

static inline bool ant_shape_is_empty(const ant_shape_t *shape) {
  return shape && *(const uint32_t *)((const char *)shape + ANT_SHAPE_COUNT_OFFSET) == 0;
}

typedef struct ant_shape_roots {
  ant_shape_t *roots[ANT_INOBJ_MAX_SLOTS + 1];
  struct ant_shape_roots *prev;
  struct ant_shape_roots *next;
} ant_shape_roots_t;

ant_t *ant_shape_isolate(const ant_shape_t *shape);
void ant_shape_roots_release(ant_t *js, ant_shape_roots_t *owner);

ant_shape_t *ant_shape_new(ant_t *js);
ant_shape_t *ant_shape_root(ant_t *js, ant_shape_roots_t *owner, ant_value_t proto, uint8_t inobj_limit);
ant_shape_t *ant_shape_with_proto(ant_shape_t *shape, ant_value_t proto);
ant_shape_t *ant_shape_with_exotic(ant_shape_t *shape, const void *ops);
bool ant_shape_is_exotic(const ant_shape_t *shape);

ant_shape_t *ant_shape_new_with_inobj_limit(ant_t *js, uint8_t inobj_limit);
ant_shape_t *ant_shape_clone(const ant_shape_t *shape);
ant_shape_t *shape_clone_reserve(const ant_shape_t *shape, uint32_t extra);
ant_shape_t *ant_shape_clone_bulk(const ant_shape_t *shape, uint32_t extra);
ant_shape_t *ant_shape_index_layout(ant_t *js, ant_shape_t **cache, const ant_shape_t *base, uint32_t count);

void ant_shape_retain(ant_shape_t *shape);
void ant_shape_release(ant_shape_t *shape);
void ant_shape_index_layout_trim(ant_shape_t **cache);
void ant_shape_mark_jit_snapshot(ant_shape_t *shape);
void ant_shape_mark_superseded(ant_shape_t *shape);
void ant_shape_transition_existing(ant_shape_t **shape_pp, ant_shape_t *to_shape);

int32_t ant_shape_lookup_interned(const ant_shape_t *shape, const char *interned);
int32_t ant_shape_lookup_symbol(const ant_shape_t *shape, ant_offset_t sym_off);

bool ant_shape_add_interned(ant_t *js, ant_shape_t *shape, const char *interned, uint8_t attrs, uint32_t *out_slot);
bool ant_shape_add_interned_tr(ant_t *js, ant_shape_t **shape_pp, const char *interned, uint8_t attrs, uint32_t *out_slot);
bool ant_shape_add_symbol_tr(ant_t *js, ant_shape_t **shape_pp, ant_offset_t sym_off, uint8_t attrs, uint32_t *out_slot);
bool ant_shape_add_interned_keyed_tr(ant_t *js, ant_shape_t **shape_pp, const char *interned, uint8_t attrs, uint32_t *out_slot);
bool ant_shape_add_symbol_keyed_tr(ant_t *js, ant_shape_t **shape_pp, ant_offset_t sym_off, uint8_t attrs, uint32_t *out_slot);

bool ant_shape_add_accessor_tr(
  ant_t *js, ant_shape_t **shape_pp, const char *interned, uint8_t attrs,
  ant_value_t getter, ant_value_t setter, uint32_t *out_slot
);

// Marks a slot deleted without moving later properties. Slot order is property order,
// and the spec requires string keys in insertion order. Reusing or swapping the hole
// would make a re-added property appear in its old position. Deleted slots are compacted
// stably once enough accumulate, so live property order is preserved.
//
// NOTE: deletion invalidates the removed property's ant_prop_loc_t, and compaction
// invalidates locations for moved properties. Never hold a location across a setter,
// proxy trap, finalizer or other user callable; resolve it again afterwards. Every
// caller here does.
bool ant_shape_remove_slot(ant_t *js, ant_shape_t *shape, uint32_t slot);
bool ant_shape_should_compact(const ant_shape_t *shape);
bool ant_shape_is_shared(const ant_shape_t *shape);
bool ant_shape_appends_transition(const ant_shape_t *shape);
bool ant_shape_is_superseded(const ant_shape_t *shape);
void ant_shape_mark_dictionary(ant_shape_t *shape);
void ant_shape_mark_epoch_guarded(ant_shape_t *shape);
bool ant_shape_is_dictionary(const ant_shape_t *shape);
bool ant_shape_worth_holding(ant_shape_t *shape);

uint32_t ant_shape_count(const ant_shape_t *shape);
bool ant_shape_appends_slot(const ant_shape_t *from, const ant_shape_t *to, uint32_t slot);
bool ant_shape_may_have_gc_refs(const ant_shape_t *shape);
uint32_t ant_shape_compact(ant_shape_t *shape);
uint8_t ant_shape_get_attrs(const ant_shape_t *shape, uint32_t slot);

const ant_shape_prop_t *ant_shape_prop_at(const ant_shape_t *shape, uint32_t slot);
ant_shape_prop_t *ant_shape_prop_mut_at(ant_shape_t *shape, uint32_t slot);

bool ant_shape_set_attrs_interned(ant_t *js, ant_shape_t *shape, const char *interned, uint8_t attrs);
bool ant_shape_set_attrs_symbol(ant_t *js, ant_shape_t *shape, ant_offset_t sym_off, uint8_t attrs);
bool ant_shape_clear_attrs_all(ant_t *js, ant_shape_t *shape, uint8_t clear);
bool ant_shape_permute(ant_t *js, ant_shape_t *shape, const uint32_t *order);
bool ant_shape_set_data_slot(ant_t *js, ant_shape_t *shape, uint32_t slot, uint8_t attrs);

void ant_gc_shapes_begin(ant_t *js);
void ant_gc_shapes_mark(ant_t *js, ant_shape_t *shape);
void ant_gc_shapes_mark_shared(ant_t *js, ant_shape_t *shape);
bool ant_gc_shapes_sweep(ant_t *js);
void ant_shapes_destroy(ant_t *js);

size_t ant_shape_total_bytes(ant_t *js);
size_t ant_shape_storage_bytes(const ant_shape_t *shape);
