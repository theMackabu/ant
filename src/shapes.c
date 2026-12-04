#include "shapes.h"
#include "ant.h"
#include "internal.h"
#include "gc.h"
#include "hash.h"
#include "gc/strings.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include <uthash.h>

static inline void shape_bytes_add(ant_shape_heap_t *heap, size_t bytes) {
  heap->bytes += bytes;
}

static inline void shape_bytes_sub(ant_shape_heap_t *heap, size_t bytes) {
  heap->bytes -= bytes;
}

typedef struct shape_index_entry {
  uint64_t key;
  uint32_t slot;
} shape_index_entry_t;

typedef struct shape_child_entry {
  uint64_t key;
  ant_shape_t *child;
  UT_hash_handle hh;
} shape_child_entry_t;

static constexpr uint64_t SHAPE_IDX_EMPTY = 0;
static constexpr uint64_t SHAPE_IDX_TOMB = UINT64_MAX;

static constexpr uint32_t SHAPE_IDX_MIN_CAP = 8;
static constexpr uint32_t SHAPE_COMPACT_MIN_TOMBSTONES = 32;
static constexpr uint32_t SHAPE_TRANSITION_MAX_PROPS = 1024;
static constexpr uint32_t SHAPE_KEYED_TRANSITION_MAX_PROPS = 32;

static constexpr size_t SHAPE_ENTRY_POOL_MAX = 1024;
static constexpr size_t SHAPE_ENTRY_SIZE = sizeof(shape_child_entry_t);

static inline void *shape_entry_alloc(ant_shape_heap_t *heap) {
  if (heap->pool) {
    void *p = heap->pool;
    heap->pool = *(void **)p;
    heap->pool_len--;
    memset(p, 0, SHAPE_ENTRY_SIZE);
    return p;
  }
  return calloc(1, SHAPE_ENTRY_SIZE);
}

static inline void shape_entry_free(ant_shape_heap_t *heap, void *p) {
  if (!p) return;
  if (heap->pool_len < SHAPE_ENTRY_POOL_MAX) {
    *(void **)p = heap->pool;
    heap->pool = p;
    heap->pool_len++;
  } else free(p);
}

static inline void shape_entry_pool_trim(ant_shape_heap_t *heap, size_t keep) {
  while (heap->pool_len > keep) {
    void *p = heap->pool;
    heap->pool = *(void **)p;
    heap->pool_len--;
    free(p);
  }
}

typedef struct shape_descriptors {
  uint32_t ref_count;
  uint32_t count;
  bool tail_dirty;
  bool may_have_gc_refs;
  uint32_t cap;
  uint32_t index_mask;
  uint32_t index_used;
  ant_shape_prop_t *props;
  shape_index_entry_t *index;
  ant_shape_t *owners;
} shape_descriptors_t;

#if UINTPTR_MAX == UINT64_MAX
static_assert(
  sizeof(shape_descriptors_t) == 48 && offsetof(shape_descriptors_t, cap) == 12,
  "the descriptor GC flag must occupy existing padding"
);
#endif

struct ant_shape {
  uint32_t ref_count;
  uint32_t count;
  uint32_t deleted_count;
  uint8_t inobj_limit;
  
  bool bulk_layout: 1;
  bool exotic: 1;
  bool epoch_guarded: 1;
  uint16_t gc_mark;
  
  shape_descriptors_t *descriptors;
  ant_shape_prop_t *props;
  shape_index_entry_t *index;
  uint32_t index_mask;
  
  bool jit_snapshot;
  bool may_have_index_keys;
  bool superseded: 1;
  bool dictionary: 1;
  bool may_have_then;
  
  uint64_t first_child_key;
  ant_shape_t *first_child;
  shape_child_entry_t *children;
  
  ant_shape_t *parent;
  uint64_t parent_key;
  
  ant_shape_t *descriptor_prev;
  ant_shape_t *descriptor_next;
  
  ant_shape_heap_t *heap;
  ant_value_t proto;
  const void *exotic_ops;
  union { ant_object_t *owner; ant_shape_t *next_shared; };
  bool shared;
};

#if UINTPTR_MAX == UINT64_MAX
static_assert(
  sizeof(ant_shape_t) == 144 && offsetof(ant_shape_t, first_child_key) == 48,
  "shape layout changed"
);
#endif

static shape_descriptors_t *shape_descriptors_new(ant_shape_heap_t *heap) {
  shape_descriptors_t *descriptors = calloc(1, sizeof(*descriptors));
  if (descriptors) {
    descriptors->ref_count = 1;
    shape_bytes_add(heap, sizeof(*descriptors));
  }
  return descriptors;
}

static void shape_descriptors_release(ant_shape_heap_t *heap, shape_descriptors_t *descriptors) {
  if (!descriptors || --descriptors->ref_count != 0) return;

  shape_bytes_sub(heap, sizeof(*descriptors) + descriptors->cap * sizeof(*descriptors->props));
  if (descriptors->index) shape_bytes_sub(heap, (size_t)(descriptors->index_mask + 1) * sizeof(*descriptors->index));
  
  free(descriptors->props);
  free(descriptors->index);
  free(descriptors);
}

static void shape_link_descriptors(ant_shape_t *shape, shape_descriptors_t *descriptors) {
  shape->descriptors = descriptors;
  shape->props = descriptors->props;
  shape->index = descriptors->index;
  shape->index_mask = descriptors->index_mask;
  shape->descriptor_prev = NULL;
  shape->descriptor_next = descriptors->owners;
  if (descriptors->owners) descriptors->owners->descriptor_prev = shape;
  descriptors->owners = shape;
}

static void shape_unlink_descriptors(ant_shape_t *shape) {
  if (shape->count == shape->descriptors->count) shape->descriptors->tail_dirty = true;
  if (shape->descriptor_prev)
    shape->descriptor_prev->descriptor_next = shape->descriptor_next;
  else shape->descriptors->owners = shape->descriptor_next;
  if (shape->descriptor_next)
    shape->descriptor_next->descriptor_prev = shape->descriptor_prev;
  shape_descriptors_release(shape->heap, shape->descriptors);
}

static void shape_refresh_descriptor_pointers(shape_descriptors_t *descriptors) {
  for (ant_shape_t *owner = descriptors->owners; owner; owner = owner->descriptor_next) {
    owner->props = descriptors->props;
    owner->index = descriptors->index;
    owner->index_mask = descriptors->index_mask;
  }
}

static inline uint8_t shape_clamp_inobj_limit(uint8_t limit) {
  if (limit < ANT_INOBJ_BASE_SLOTS) return (uint8_t)ANT_INOBJ_BASE_SLOTS;
  return (limit > ANT_INOBJ_MAX_SLOTS) ? (uint8_t)ANT_INOBJ_MAX_SLOTS : limit;
}

static uint64_t shape_key_interned(const char *interned) {
  return ((uint64_t)(uintptr_t)interned << 1);
}

static uint64_t shape_key_symbol(ant_offset_t sym_off) {
  return ((uint64_t)sym_off << 1) | 1u;
}

static uint64_t shape_child_key(uint64_t prop_key, uint8_t attrs) {
  return prop_key ^ ((uint64_t)attrs << 56);
}

static inline uint64_t shape_key_hash(uint64_t k) {
  return ant_hash_mix(k ^ ant_hash_secret[0], ant_hash_secret[1]);
}

static shape_index_entry_t *shape_lookup(const ant_shape_t *shape, uint64_t key) {
  if (!shape || !shape->index) return NULL;

  uint32_t mask = shape->index_mask;
  uint32_t i = (uint32_t)shape_key_hash(key) & mask;

  for (;;) {
    shape_index_entry_t *e = &shape->index[i];
    if (e->key == key) return e->slot < shape->count ? e : NULL;
    if (e->key == SHAPE_IDX_EMPTY) return NULL;
    i = (i + 1) & mask;
  }
}

static void shape_index_free(ant_shape_t *shape) {
  if (!shape->descriptors->index) return;
  shape_bytes_sub(shape->heap, (size_t)(shape->descriptors->index_mask + 1) * sizeof(*shape->descriptors->index));
  free(shape->descriptors->index);
  shape->descriptors->index = NULL;
  shape->descriptors->index_mask = 0;
  shape->descriptors->index_used = 0;
  shape_refresh_descriptor_pointers(shape->descriptors);
}

static inline void shape_index_put(shape_index_entry_t *tab, uint32_t mask, uint64_t key, uint32_t slot) {
  uint32_t i = (uint32_t)shape_key_hash(key) & mask;
  while (tab[i].key != SHAPE_IDX_EMPTY && tab[i].key != SHAPE_IDX_TOMB) i = (i + 1) & mask;
  tab[i].key = key;
  tab[i].slot = slot;
}

static uint32_t shape_index_capacity(uint32_t needed) {
  uint32_t cap = SHAPE_IDX_MIN_CAP;
  while (cap <= needed * 2) cap *= 2;
  return cap;
}

static void shape_reclaim_descriptor_tail(shape_descriptors_t *descriptors) {
  if (!descriptors->tail_dirty) return;
  descriptors->tail_dirty = false;
  
  uint32_t count = 0;
  for (ant_shape_t *owner = descriptors->owners; owner; owner = owner->descriptor_next) {
    if (owner->count > count) count = owner->count;
    if (count == descriptors->count) return;
  }
  
  descriptors->count = count;
  if (!descriptors->index) return;
  
  memset(descriptors->index, 0, (size_t)(descriptors->index_mask + 1) * sizeof(*descriptors->index));
  descriptors->index_used = 0;
  
  for (uint32_t i = 0; i < count; i++) {
    const ant_shape_prop_t *prop = &descriptors->props[i];
    if (prop->type == ANT_SHAPE_KEY_DELETED) continue;
    uint64_t key = prop->type == ANT_SHAPE_KEY_SYMBOL
      ? shape_key_symbol(prop->key.sym_off) 
      : shape_key_interned(prop->key.interned);
    shape_index_put(descriptors->index, descriptors->index_mask, key, i);
    descriptors->index_used++;
  }
}

static bool shape_index_resize(ant_shape_t *shape, uint32_t needed) {
  uint32_t cap = shape_index_capacity(needed);

  shape_index_entry_t *tab = calloc(cap, sizeof(*tab));
  if (!tab) return false;

  uint32_t live = 0;
  if (shape->descriptors->index) {
    for (uint32_t i = 0; i <= shape->descriptors->index_mask; i++) {
      uint64_t k = shape->descriptors->index[i].key;
      if (k == SHAPE_IDX_EMPTY || k == SHAPE_IDX_TOMB) continue;
      shape_index_put(tab, cap - 1, k, shape->descriptors->index[i].slot);
      live++;
    }
    shape_index_free(shape);
  }

  shape_bytes_add(shape->heap, (size_t)cap * sizeof(*tab));
  shape->descriptors->index = tab;
  shape->descriptors->index_mask = cap - 1;
  shape->descriptors->index_used = live;
  shape_refresh_descriptor_pointers(shape->descriptors);

  return true;
}

static bool shape_index_add(ant_shape_t *shape, uint64_t key, uint32_t slot) {
  uint32_t cap = shape->descriptors->index ? shape->descriptors->index_mask + 1 : 0;
  if ((shape->descriptors->index_used + 1) * 2 >= cap && !shape_index_resize(shape, shape->descriptors->index_used + 1)) return false;

  shape_index_put(shape->descriptors->index, shape->descriptors->index_mask, key, slot);
  shape->descriptors->index_used++;

  return true;
}

static bool shape_props_reserve(ant_shape_t *shape, uint32_t cap) {
  shape_descriptors_t *descriptors = shape->descriptors;
  if (cap <= descriptors->cap) return true;

  ant_shape_prop_t *next = realloc(descriptors->props, sizeof(*next) * cap);
  if (!next) return false;

  shape_bytes_add(shape->heap, (cap - descriptors->cap) * sizeof(*next));
  descriptors->props = next;
  descriptors->cap = cap;
  shape_refresh_descriptor_pointers(descriptors);
  
  return true;
}

static bool shape_ensure_capacity(ant_shape_t *shape, uint32_t needed) {
  if (!shape) return false;
  uint32_t cap = shape->descriptors->cap;
  if (needed <= cap) return true;

  uint32_t new_cap = cap ? cap * 2 : 8;
  while (new_cap < needed) new_cap *= 2;
  return shape_props_reserve(shape, new_cap);
}

static shape_descriptors_t *shape_descriptors_copy_prefix(const ant_shape_t *shape, uint32_t extra) {
  shape_descriptors_t *copy = shape_descriptors_new(shape->heap);
  if (!copy) return NULL;

  uint32_t count = shape->count;
  uint32_t capacity = count + extra;
  if (capacity == 0) return copy;

  size_t property_bytes = (size_t)capacity * sizeof(*copy->props);
  copy->props = malloc(property_bytes);
  if (!copy->props) goto oom;

  copy->cap = capacity;
  shape_bytes_add(shape->heap, property_bytes);

  uint32_t index_capacity = shape_index_capacity(capacity);
  copy->index = calloc(index_capacity, sizeof(*copy->index));
  if (!copy->index) goto oom;

  copy->index_mask = index_capacity - 1;
  shape_bytes_add(shape->heap, (size_t)index_capacity * sizeof(*copy->index));

  copy->count = count;
  if (count != 0) {
    memcpy(copy->props, shape->props, (size_t)count * sizeof(*copy->props));
  }

  for (uint32_t i = 0; i < count; i++) {
    const ant_shape_prop_t *prop = &copy->props[i];
    if (prop->type == ANT_SHAPE_KEY_DELETED) continue;
    if (prop->type == ANT_SHAPE_KEY_SYMBOL || prop->has_getter || prop->has_setter) copy->may_have_gc_refs = true;

    uint64_t key = prop->type == ANT_SHAPE_KEY_SYMBOL
      ? shape_key_symbol(prop->key.sym_off)
      : shape_key_interned(prop->key.interned);

    shape_index_put(copy->index, copy->index_mask, key, i);
    copy->index_used++;
  }
  return copy;

oom:
  shape_descriptors_release(shape->heap, copy);
  return NULL;
}

static bool shape_detach_descriptors(ant_shape_t *shape, uint32_t extra) {
  shape_descriptors_t *copy = shape_descriptors_copy_prefix(shape, extra);
  if (!copy) return false;
  shape_unlink_descriptors(shape);
  shape_link_descriptors(shape, copy);
  return true;
}

static bool shape_prepare_append(ant_shape_t *shape) {
  shape_reclaim_descriptor_tail(shape->descriptors);
  return shape->descriptors->count == shape->count || shape_detach_descriptors(shape, 1);
}

static bool shape_prepare_metadata_write(ant_shape_t *shape) {
  Ant_Assert(!shape->jit_snapshot, "snapshotted shape metadata written in place");
  shape_reclaim_descriptor_tail(shape->descriptors);
  
  return (
    shape->descriptors->count == shape->count && 
    shape->descriptors->ref_count == 1
  ) || shape_detach_descriptors(shape, 0);
}

static bool shape_add_key(
  ant_t *js, ant_shape_t *shape,
  ant_shape_key_type_t type,
  const char *interned,
  ant_offset_t sym_off,
  uint8_t attrs,
  uint32_t *out_slot
) {
  if (!shape) return false;
  uint64_t key = (type == ANT_SHAPE_KEY_SYMBOL)
    ? shape_key_symbol(sym_off)
    : shape_key_interned(interned);

  shape_index_entry_t *found = shape_lookup(shape, key);
  if (found) {
    uint32_t slot = found->slot;
    if (shape->props[slot].attrs != attrs) {
      if (!shape_prepare_metadata_write(shape)) return false;
      shape->props[slot].attrs = attrs;
      ant_ic_epoch_bump(js);
    }
    if (out_slot) *out_slot = slot;
    return true;
  }

  if (!shape_prepare_append(shape)) return false;
  if (!shape_ensure_capacity(shape, shape->count + 1)) return false;
  uint32_t slot = shape->count++;
  ant_shape_prop_t *prop = &shape->props[slot];
  
  prop->type = type;
  prop->attrs = attrs;
  prop->has_getter = 0;
  prop->has_setter = 0;
  prop->getter = 0;
  prop->setter = 0;
  
  if (type == ANT_SHAPE_KEY_SYMBOL) {
    prop->key.sym_off = sym_off;
    shape->descriptors->may_have_gc_refs = true;
  } else {
    prop->key.interned = interned;
    if (interned[0] >= '0' && interned[0] <= '9') shape->may_have_index_keys = true;
    if (js && interned == js->intern.then) shape->may_have_then = true;
  }

  if (!shape_index_add(shape, key, slot)) {
    shape->count--;
    return false;
  }
  
  shape->descriptors->count = shape->count;
  if (out_slot) *out_slot = slot;
  
  return true;
}

static inline bool shape_has_children(const ant_shape_t *shape) {
  return shape->first_child || shape->children;
}

static ant_shape_t *shape_find_child(ant_shape_t *shape, uint64_t ckey) {
  if (!shape) return NULL;
  if (shape->first_child && shape->first_child_key == ckey) return shape->first_child;
  if (!shape->children) return NULL;
  shape_child_entry_t *entry = NULL;
  HASH_FIND(hh, shape->children, &ckey, sizeof(ckey), entry);
  return entry ? entry->child : NULL;
}

static void shape_record_child(ant_shape_t *parent, uint64_t ckey, ant_shape_t *child) {
  if (shape_find_child(parent, ckey)) return;

  if (!parent->first_child) {
    parent->first_child_key = ckey;
    parent->first_child = child;
  } else {
    shape_child_entry_t *entry = shape_entry_alloc(parent->heap);
    if (!entry) return;
    entry->key = ckey;
    entry->child = child;
    HASH_ADD(hh, parent->children, key, sizeof(entry->key), entry);
  }

  ant_shape_retain(child);
  child->parent = parent;
  child->parent_key = ckey;
}

static void shape_detach_child(ant_shape_t *parent, ant_shape_t *child) {
  child->parent = NULL;
  if (parent->first_child == child) {
    parent->first_child = NULL;
    parent->first_child_key = 0;
    return;
  }
  if (!parent->children) return;
  shape_child_entry_t *entry = NULL;
  HASH_FIND(hh, parent->children, &child->parent_key, sizeof(child->parent_key), entry);
  if (!entry) return;
  HASH_DEL(parent->children, entry);
  shape_entry_free(parent->heap, entry);
}


static inline bool shape_is_in_tree(const ant_shape_t *shape) {
  return shape && (shape->shared || shape->ref_count > 1 || shape->parent != NULL);
}

static ant_shape_t *shape_copy_for_transition(const ant_shape_t *shape) {
  shape_reclaim_descriptor_tail(shape->descriptors);
  
  if (shape->count == 0 || shape->deleted_count || shape->count != shape->descriptors->count)
    return shape_clone_reserve(shape, 1);
  
  ant_shape_t *copy = calloc(1, sizeof(*copy));
  if (!copy) return NULL;

  copy->heap = shape->heap;
  shape_bytes_add(copy->heap, sizeof(*copy));
  copy->ref_count = 1;
  copy->count = shape->count;
  copy->inobj_limit = shape->inobj_limit;
  copy->exotic = shape->exotic;
  copy->exotic_ops = shape->exotic_ops;
  copy->may_have_index_keys = shape->may_have_index_keys;
  copy->may_have_then = shape->may_have_then;
  copy->proto = shape->proto;
  
  shape->descriptors->ref_count++;
  shape_link_descriptors(copy, shape->descriptors);
  
  return copy;
}

static bool shape_add_accessor_key(
  ant_t *js, ant_shape_t *shape, const char *interned, uint8_t attrs,
  const ant_shape_prop_t *accessor, uint32_t *out_slot
) {
  uint32_t slot = 0;
  if (!shape_add_key(js, shape, ANT_SHAPE_KEY_STRING, interned, 0, attrs, &slot)) return false;
  
  ant_shape_prop_t *prop = &shape->props[slot];
  prop->has_getter = prop->has_setter = 1;
  prop->getter = accessor->getter;
  prop->setter = accessor->setter;
  
  shape->descriptors->may_have_gc_refs = true;
  if (out_slot) *out_slot = slot;
  
  return true;
}

static bool shape_add_any_key(
  ant_t *js, ant_shape_t *shape, ant_shape_key_type_t type, const char *interned,
  ant_offset_t sym_off, uint8_t attrs, const ant_shape_prop_t *accessor, uint32_t *out_slot
) {
  return accessor
    ? shape_add_accessor_key(js, shape, interned, attrs, accessor, out_slot)
    : shape_add_key(js, shape, type, interned, sym_off, attrs, out_slot);
}

static bool shape_child_has_accessor(const ant_shape_t *child, uint32_t slot, const ant_shape_prop_t *accessor) {
  const ant_shape_prop_t *prop = &child->props[slot];
  return 
    prop->has_getter && 
    prop->has_setter && 
    prop->getter == accessor->getter && 
    prop->setter == accessor->setter;
}

static inline bool shape_note_growth(ant_t *js, size_t before, bool added) {
  size_t after = js->shapes.heap.bytes;
  if (after > before) gc_note_offheap_alloc(js, after - before);
  return added;
}

static void shape_commit(ant_shape_t **shape_pp, ant_object_t *object, ant_shape_t *next, bool existing) {
  if (object && existing) Ant_Object_SetSharedShape(object, next);
  else if (object) Ant_Object_TakeShape(object, next);
  else {
    if (existing) ant_shape_retain(next);
    ant_shape_release(*shape_pp);
  }
  *shape_pp = next;
}

static bool shape_add_tr(
  ant_t *js, ant_shape_t **shape_pp, ant_shape_key_type_t type, const char *interned,
  ant_offset_t sym_off, uint8_t attrs, const ant_shape_prop_t *accessor,
  uint32_t *out_slot, uint32_t max_tree_props, ant_object_t *object
) {
  ant_shape_t *shape = *shape_pp;
  
  if (!shape) return false;
  if (!shape_is_in_tree(shape)) {
    size_t before = js->shapes.heap.bytes;
    return shape_note_growth(js, before, shape_add_any_key(js, shape, type, interned, sym_off, attrs, accessor, out_slot));
  }
  
  uint64_t prop_key = type == ANT_SHAPE_KEY_SYMBOL
    ? shape_key_symbol(sym_off) 
    : shape_key_interned(interned);
    
  uint64_t ckey = accessor
    ? shape_child_key(prop_key ^ ant_hash_mix(accessor->getter, accessor->setter), attrs | 0x80)
    : shape_child_key(prop_key, attrs);
  
  ant_shape_t *child = shape_find_child(shape, ckey);

  if (child) {
    shape_index_entry_t *entry = shape_lookup(child, prop_key);
    if (entry && (!accessor || shape_child_has_accessor(child, entry->slot, accessor))) {
      if (out_slot) *out_slot = entry->slot;
      shape_commit(shape_pp, object, child, true);
      return true;
    }
  }

  size_t before = js->shapes.heap.bytes;
  if (shape->bulk_layout || shape->count >= max_tree_props) {
    ant_shape_t *copy = shape_clone_reserve(shape, 1);
    if (!copy) return false;
    if (shape->count >= max_tree_props) copy->dictionary = true;
    
    if (!shape_add_any_key(js, copy, type, interned, sym_off, attrs, accessor, out_slot)) {
      ant_shape_release(copy);
      return shape_note_growth(js, before, false);
    }
    
    shape_commit(shape_pp, object, copy, false);
    
    return shape_note_growth(js, before, true);
  }

  ant_shape_t *shared = shape_copy_for_transition(shape);
  if (!shared) return false;
  
  if (!shape_add_any_key(js, shared, type, interned, sym_off, attrs, accessor, out_slot)) {
    ant_shape_release(shared);
    return shape_note_growth(js, before, false);
  }
  
  shape_record_child(shape, ckey, shared);
  shape_commit(shape_pp, object, shared, false);
  
  return shape_note_growth(js, before, true);
}

bool ant_shape_add_interned_tr(ant_t *js, ant_shape_t **shape_pp, const char *interned, uint8_t attrs, uint32_t *out_slot) {
  return shape_add_tr(js, shape_pp, ANT_SHAPE_KEY_STRING, interned, 0, attrs, NULL, out_slot, SHAPE_TRANSITION_MAX_PROPS, NULL);
}

bool ant_shape_add_interned_keyed_tr(ant_t *js, ant_shape_t **shape_pp, const char *interned, uint8_t attrs, uint32_t *out_slot) {
  return shape_add_tr(js, shape_pp, ANT_SHAPE_KEY_STRING, interned, 0, attrs, NULL, out_slot, SHAPE_KEYED_TRANSITION_MAX_PROPS, NULL);
}

bool ant_shape_add_symbol_tr(ant_t *js, ant_shape_t **shape_pp, ant_offset_t sym_off, uint8_t attrs, uint32_t *out_slot) {
  return shape_add_tr(js, shape_pp, ANT_SHAPE_KEY_SYMBOL, NULL, sym_off, attrs, NULL, out_slot, SHAPE_TRANSITION_MAX_PROPS, NULL);
}

bool ant_shape_add_symbol_keyed_tr(ant_t *js, ant_shape_t **shape_pp, ant_offset_t sym_off, uint8_t attrs, uint32_t *out_slot) {
  return shape_add_tr(js, shape_pp, ANT_SHAPE_KEY_SYMBOL, NULL, sym_off, attrs, NULL, out_slot, SHAPE_KEYED_TRANSITION_MAX_PROPS, NULL);
}

bool Ant_Object_AddInterned(ant_t *js, ant_object_t *object, const char *interned, uint8_t attrs, uint32_t *out_slot) {
  return shape_add_tr(js, &object->shape, ANT_SHAPE_KEY_STRING, interned, 0, attrs, NULL, out_slot, SHAPE_TRANSITION_MAX_PROPS, object);
}

bool Ant_Object_AddInternedKeyed(ant_t *js, ant_object_t *object, const char *interned, uint8_t attrs, uint32_t *out_slot) {
  return shape_add_tr(js, &object->shape, ANT_SHAPE_KEY_STRING, interned, 0, attrs, NULL, out_slot, SHAPE_KEYED_TRANSITION_MAX_PROPS, object);
}

bool Ant_Object_AddAccessor(
  ant_t *js, ant_object_t *object, const char *interned, uint8_t attrs,
  ant_value_t getter, ant_value_t setter, uint32_t *out_slot
) {
  ant_shape_prop_t accessor = { .getter = getter, .setter = setter };
  return shape_add_tr(js, &object->shape, ANT_SHAPE_KEY_STRING, interned, 0, attrs, &accessor, out_slot, SHAPE_TRANSITION_MAX_PROPS, object);
}

bool Ant_Object_AddSymbol(ant_t *js, ant_object_t *object, ant_offset_t sym_off, uint8_t attrs, uint32_t *out_slot) {
  return shape_add_tr(js, &object->shape, ANT_SHAPE_KEY_SYMBOL, NULL, sym_off, attrs, NULL, out_slot, SHAPE_TRANSITION_MAX_PROPS, object);
}

bool Ant_Object_AddSymbolKeyed(ant_t *js, ant_object_t *object, ant_offset_t sym_off, uint8_t attrs, uint32_t *out_slot) {
  return shape_add_tr(js, &object->shape, ANT_SHAPE_KEY_SYMBOL, NULL, sym_off, attrs, NULL, out_slot, SHAPE_KEYED_TRANSITION_MAX_PROPS, object);
}

static ant_shape_t *shape_root_in(ant_t *js, ant_shape_t **roots, ant_value_t proto, uint8_t inobj_limit) {
  uint8_t clamped = shape_clamp_inobj_limit(inobj_limit);

  if (!roots[clamped]) {
    ant_shape_t *s = calloc(1, sizeof(*s));
    if (!s) return NULL;

    s->heap = &js->shapes.heap;
    s->descriptors = shape_descriptors_new(s->heap);
    if (!s->descriptors) { free(s); return NULL; }

    shape_link_descriptors(s, s->descriptors);
    shape_bytes_add(s->heap, sizeof(*s));
    
    s->inobj_limit = clamped;
    s->ref_count = 1;
    s->proto = proto;
    
    roots[clamped] = s;
  }

  ant_shape_retain(roots[clamped]);
  return roots[clamped];
}

ant_shape_t *ant_shape_new_with_inobj_limit(ant_t *js, uint8_t inobj_limit) {
  return shape_root_in(js, js->shapes.roots, Ant_Value_Undefined, inobj_limit);
}

ant_shape_t *ant_shape_root(ant_t *js, ant_shape_roots_t *owner, ant_value_t proto, uint8_t inobj_limit) {
  if (!owner->prev && js->shapes.proto_roots != owner) {
    owner->next = js->shapes.proto_roots;
    if (owner->next) owner->next->prev = owner;
    js->shapes.proto_roots = owner;
  }
  
  return shape_root_in(js, owner->roots, proto, inobj_limit);
}

void ant_shape_roots_release(ant_t *js, ant_shape_roots_t *owner) {
  memset(js->shapes.cached_protos, 0, sizeof(js->shapes.cached_protos));
  memset(js->shapes.cached_roots, 0, sizeof(js->shapes.cached_roots));
  
  if (owner->prev) owner->prev->next = owner->next;
  else if (js->shapes.proto_roots == owner) js->shapes.proto_roots = owner->next;
  
  if (owner->next) owner->next->prev = owner->prev;
  owner->prev = owner->next = NULL;
  
  for (int i = 0; i <= (int)ANT_INOBJ_MAX_SLOTS; i++) {
    ant_shape_release(owner->roots[i]);
    owner->roots[i] = NULL;
  }
}

static bool shape_prop_same(const ant_shape_prop_t *a, const ant_shape_prop_t *b) {
  if (a->type != b->type || a->attrs != b->attrs) return false;
  if (a->has_getter != b->has_getter || a->has_setter != b->has_setter) return false;
  if (a->getter != b->getter || a->setter != b->setter) return false;
  return a->type == ANT_SHAPE_KEY_SYMBOL ? a->key.sym_off == b->key.sym_off : a->key.interned == b->key.interned;
}

static bool shape_same_layout(const ant_shape_t *a, const ant_shape_t *b) {
  if (a->count != b->count || a->deleted_count != b->deleted_count || a->inobj_limit != b->inobj_limit) return false;
  if (a->exotic != b->exotic || a->exotic_ops != b->exotic_ops) return false;
  if (a->dictionary != b->dictionary || a->bulk_layout != b->bulk_layout) return false;
  if (a->props == b->props) return true;
  
  for (uint32_t i = 0; i < a->count; i++)
    if (!shape_prop_same(&a->props[i], &b->props[i])) return false;
  
  return true;
}

static inline bool shape_is_proto_child(const ant_shape_t *shape) {
  return shape->parent_key == shape_child_key((uint64_t)shape->proto, 0x40);
}

static ant_shape_t *shape_proto_base(ant_shape_t *shape) {
  for (;;) {
    ant_shape_t *parent = shape->parent;
    if (!parent || parent->bulk_layout || !shape_same_layout(parent, shape)) return shape;
    shape = parent;
    if (!shape_is_proto_child(shape)) return shape;
  }
}

ant_shape_t *ant_shape_with_proto(ant_shape_t *shape, ant_value_t proto) {
  if (!shape_is_in_tree(shape) && !shape->jit_snapshot && !shape_has_children(shape)) {
    shape->proto = proto;
    ant_shape_retain(shape);
    return shape;
  }

  ant_shape_t *base = shape_is_proto_child(shape) ? shape_proto_base(shape) : shape;
  if (base != shape && base->proto == proto) {
    ant_shape_retain(base);
    return base;
  }

  uint64_t ckey = shape_child_key((uint64_t)proto, 0x40);
  ant_shape_t *child = shape_find_child(base, ckey);
  
  if (child && child->proto == proto && (base == shape ? child->count == shape->count : shape_same_layout(child, shape))) {
    ant_shape_retain(child);
    return child;
  }

  ant_shape_t *copy = shape->bulk_layout ? shape_clone_reserve(shape, 0) : shape_copy_for_transition(shape);
  if (!copy) return NULL;
  
  copy->proto = proto;
  if (!shape->bulk_layout && !child) shape_record_child(base, ckey, copy);
  
  return copy;
}

ant_shape_t *ant_shape_with_exotic(ant_shape_t *shape, const void *ops) {
  if (shape->exotic && shape->exotic_ops == ops) {
    ant_shape_retain(shape);
    return shape;
  }

  if (!shape_is_in_tree(shape) || shape->bulk_layout) {
    ant_shape_t *copy = shape_clone_reserve(shape, 0);
    if (copy) {
      copy->exotic = true;
      copy->exotic_ops = ops;
    }
    return copy;
  }

  uint64_t ckey = shape_child_key((uint64_t)(uintptr_t)ops, 0x20);
  ant_shape_t *child = shape_find_child(shape, ckey);
  
  if (child && child->exotic && child->exotic_ops == ops && child->proto == shape->proto && child->count == shape->count) {
    ant_shape_retain(child);
    return child;
  }

  ant_shape_t *copy = shape_copy_for_transition(shape);
  if (!copy) return NULL;

  copy->exotic = true;
  copy->exotic_ops = ops;
  if (!child) shape_record_child(shape, ckey, copy);
  return copy;
}

bool ant_shape_is_exotic(const ant_shape_t *shape) {
  return shape && shape->exotic;
}

ant_t *ant_shape_isolate(const ant_shape_t *shape) {
  return (ant_t *)((char *)shape->heap - offsetof(ant_t, shapes.heap));
}

static_assert(
  offsetof(struct ant_shape, proto) == ANT_SHAPE_PROTO_OFFSET &&
  offsetof(struct ant_shape, inobj_limit) == ANT_SHAPE_INOBJ_LIMIT_OFFSET &&
  offsetof(struct ant_shape, exotic_ops) == ANT_SHAPE_EXOTIC_OPS_OFFSET &&
  offsetof(struct ant_shape, count) == ANT_SHAPE_COUNT_OFFSET,
  "inline shape accessors read these offsets"
);

ant_shape_t *ant_shape_new(ant_t *js) {
  return ant_shape_new_with_inobj_limit(js, (uint8_t)ANT_INOBJ_BASE_SLOTS);
}

static void shape_unshare(ant_shape_t *shape) {
  shape->shared = false;
  shape->owner = NULL;
  ant_shape_release(shape);
}

void ant_shapes_destroy(ant_t *js) {
  while (js->shapes.heap.shared) {
    ant_shape_t *shape = js->shapes.heap.shared;
    js->shapes.heap.shared = shape->next_shared;
    shape_unshare(shape);
  }
  while (js->shapes.proto_roots) ant_shape_roots_release(js, js->shapes.proto_roots);
  for (int i = 0; i <= (int)ANT_INOBJ_MAX_SLOTS; i++) {
    ant_shape_release(js->shapes.roots[i]);
    js->shapes.roots[i] = NULL;
  }
  shape_entry_pool_trim(&js->shapes.heap, 0);
}

ant_shape_t *shape_clone_reserve(const ant_shape_t *shape, uint32_t extra) {
  if (!shape) return NULL;

  ant_shape_t *copy = calloc(1, sizeof(*copy));
  if (!copy) return NULL;

  shape_descriptors_t *descriptors = shape_descriptors_copy_prefix(shape, extra);
  if (!descriptors) { free(copy); return NULL; }

  copy->heap = shape->heap;
  shape_link_descriptors(copy, descriptors);
  shape_bytes_add(copy->heap, sizeof(*copy));
  
  copy->ref_count = 1;
  copy->count = shape->count;
  copy->deleted_count = shape->deleted_count;
  copy->inobj_limit = shape_clamp_inobj_limit(shape->inobj_limit);
  copy->bulk_layout = shape->bulk_layout;
  copy->dictionary = shape->dictionary;
  copy->exotic = shape->exotic;
  copy->exotic_ops = shape->exotic_ops;
  copy->may_have_index_keys = shape->may_have_index_keys;
  copy->may_have_then = shape->may_have_then;
  copy->proto = shape->proto;

  return copy;
}

ant_shape_t *ant_shape_clone(const ant_shape_t *shape) {
  return shape_clone_reserve(shape, 0);
}

ant_shape_t *ant_shape_clone_bulk(const ant_shape_t *shape, uint32_t extra) {
  ant_shape_t *copy = shape_clone_reserve(shape, extra);
  if (copy) copy->bulk_layout = true;
  return copy;
}

ant_shape_t *ant_shape_index_layout(ant_t *js, ant_shape_t **cache, const ant_shape_t *base, uint32_t count) {
  if (count < SHAPE_TRANSITION_MAX_PROPS) return NULL;
  
  ant_shape_t *cached = *cache;
  if (cached && cached->count == count && cached->inobj_limit == base->inobj_limit && cached->proto == base->proto) return cached;

  ant_shape_t *shape = ant_shape_clone_bulk(base, count);
  if (!shape) return NULL;

  for (uint32_t i = 0; i < count; i++) {
    char key[16];
    int len = snprintf(key, sizeof(key), "%u", i);
    
    const char *interned = intern_string(js, key, (size_t)len);
    uint32_t slot = 0;
    
    if (!interned || !ant_shape_add_interned(js, shape, interned, ANT_PROP_ATTR_DEFAULT, &slot) || slot != i) {
      ant_shape_release(shape);
      return NULL;
    }
  }

  if (cached) ant_shape_release(cached);
  *cache = shape;
  
  return shape;
}

static void shape_index_layout_trim(ant_shape_t **cache, uint16_t epoch) {
  ant_shape_t *shape = *cache;
  if (!shape || shape->gc_mark == epoch) return;
  *cache = NULL;
  ant_shape_release(shape);
}

size_t ant_shape_storage_bytes(const ant_shape_t *shape) {
  const shape_descriptors_t *descriptors = shape->descriptors;
  return sizeof(*shape) + sizeof(*descriptors) +
    (size_t)descriptors->cap * sizeof(*descriptors->props) +
    (descriptors->index ? (size_t)(descriptors->index_mask + 1) * sizeof(*descriptors->index) : 0);
}

void ant_shape_mark_jit_snapshot(ant_shape_t *shape) {
  if (shape) shape->jit_snapshot = true;
}

void ant_shape_mark_superseded(ant_shape_t *shape) {
  shape->superseded = true;
}

bool ant_shape_is_superseded(const ant_shape_t *shape) {
  return shape->superseded;
}

void ant_shape_mark_dictionary(ant_shape_t *shape) {
  shape->dictionary = true;
}

void ant_shape_mark_epoch_guarded(ant_shape_t *shape) {
  shape->epoch_guarded = true;
}

bool ant_shape_is_dictionary(const ant_shape_t *shape) {
  return shape && shape->dictionary;
}

bool ant_shape_is_shared(const ant_shape_t *shape) {
  return shape && (shape->shared || shape->ref_count > 1 || shape->descriptors->ref_count > 1);
}

bool ant_shape_appends_transition(const ant_shape_t *shape) {
  return shape && (shape_is_in_tree(shape) || shape->count == 0);
}

static_assert(
  offsetof(struct ant_shape, shared) == ANT_SHAPE_SHARED_OFFSET,
  "compiled shape sharing guard"
);

static_assert(
  offsetof(struct ant_shape, may_have_index_keys) == ANT_SHAPE_INDEX_KEYS_OFFSET,
  "ant_shape_may_have_index_keys reads the flag at this offset"
);

static_assert(
  offsetof(struct ant_shape, may_have_then) == ANT_SHAPE_THEN_OFFSET,
  "ant_shape_may_have_then reads the flag at this offset"
);

void ant_shape_retain(ant_shape_t *shape) {
  if (!shape) return;
  shape->ref_count++;
}

static ant_shape_t *shape_take_child(ant_shape_t *shape) {
  ant_shape_t *child = shape->first_child;
  if (child) {
    shape->first_child = NULL;
    shape->first_child_key = 0;
    return child;
  }

  shape_child_entry_t *entry = shape->children;
  if (!entry) return NULL;
  
  child = entry->child;
  HASH_DEL(shape->children, entry);
  shape_entry_free(shape->heap, entry);
  
  return child;
}

static __attribute__((noinline)) void shape_destroy(ant_shape_t *shape) {
  if (shape->parent) shape_detach_child(shape->parent, shape);
  shape->parent = NULL;

  for (;;) {
    ant_shape_t *child = shape_take_child(shape);
    
    if (child) {
      if (child->ref_count == 0 || --child->ref_count != 0) child->parent = NULL;
      else { child->parent = shape; shape = child; }
      continue;
    }

    ant_shape_t *parent = shape->parent;
    if (shape->epoch_guarded) ant_ic_epoch_bump(ant_shape_isolate(shape));
    shape_unlink_descriptors(shape);
    shape_bytes_sub(shape->heap, sizeof(*shape));
    free(shape);
    
    if (!parent) return;
    shape = parent;
  }
}

void ant_shape_release(ant_shape_t *shape) {
  if (!shape) return;
  if (shape->ref_count == 0 || --shape->ref_count != 0) return;
  shape_destroy(shape);
}

void ant_shape_share_slow(ant_shape_t *shape) {
  ant_object_t *owner = shape->owner;
  if (!owner) ant_shape_retain(shape);
  shape->shared = true;
  shape->next_shared = shape->heap->shared;
  shape->heap->shared = shape;
}

void Ant_Object_DropShape(ant_object_t *obj) {
  ant_shape_t *shape = obj->shape;
  if (shape && !shape->shared) {
    shape->owner = NULL;
    ant_shape_release(shape);
  }
}

void Ant_Object_SetSharedShape(ant_object_t *obj, ant_shape_t *shape) {
  Ant_Shape_Share(shape);
  Ant_Object_DropShape(obj);
  obj->shape = shape;
}

void Ant_Object_TakeShape(ant_object_t *obj, ant_shape_t *shape) {
  if (shape == obj->shape) {
    ant_shape_release(shape);
    return;
  }
  if (shape->shared || shape->ref_count > 1) {
    Ant_Object_SetSharedShape(obj, shape);
    ant_shape_release(shape);
    return;
  }
  Ant_Object_DropShape(obj);
  obj->shape = shape;
  shape->owner = obj;
  Ant_ObjectHeap_RequireRelease(obj);
}

size_t ant_shape_total_bytes(ant_t *js) {
  return js->shapes.heap.bytes;
}

void ant_gc_shapes_begin(ant_t *js) {
  if (++js->shapes.gc_epoch == 0) js->shapes.gc_epoch = 1;
}

void ant_gc_shapes_mark(ant_t *js, ant_shape_t *shape) {
  for (uint16_t epoch = js->shapes.gc_epoch; shape; shape = shape->parent) {
    if (shape->gc_mark == epoch) break;
    shape->gc_mark = epoch;
  }
}

void ant_gc_shapes_mark_shared(ant_t *js, ant_shape_t *shape) {
  for (uint16_t epoch = js->shapes.gc_epoch; shape; shape = shape->parent) {
    if (__atomic_load_n(&shape->gc_mark, __ATOMIC_RELAXED) == epoch) break;
    __atomic_store_n(&shape->gc_mark, epoch, __ATOMIC_RELAXED);
  }
}

static inline bool shape_child_is_dead(const ant_shape_t *child, uint16_t epoch) {
  return child->gc_mark != epoch && !shape_has_children(child);
}

static inline ant_shape_t *shape_prune_enter(ant_shape_t *shape) {
  for (;;) {
    if (shape->first_child) { shape = shape->first_child; continue; }
    shape_child_entry_t *entry = shape->children;
    if (!entry) return shape;
    entry->child->parent_key = (uint64_t)(uintptr_t)entry;
    shape = entry->child;
  }
}

static bool shape_prune_dead_children(ant_shape_t *root, uint16_t epoch) {
  if (!shape_has_children(root)) return false;
  
  bool freed_any = false;
  ant_shape_t *shape = shape_prune_enter(root);

  while (shape != root) {
    ant_shape_t *parent = shape->parent;
    shape_child_entry_t *next = NULL;
    bool dead = shape_child_is_dead(shape, epoch);

    if (parent->first_child == shape) {
      next = parent->children;
      if (dead) shape_detach_child(parent, shape);
    } else {
      shape_child_entry_t *entry = (shape_child_entry_t *)(uintptr_t)shape->parent_key;
      next = entry->hh.next;
      shape->parent_key = entry->key;
      if (dead) {
        shape->parent = NULL;
        HASH_DEL(parent->children, entry);
        shape_entry_free(parent->heap, entry);
      }
    }

    if (dead) {
      ant_shape_release(shape);
      freed_any = true;
    }

    if (!next) { shape = parent; continue; }
    next->child->parent_key = (uint64_t)(uintptr_t)next;
    shape = shape_prune_enter(next->child);
  }

  return freed_any;
}

static inline bool shape_held_outside_tree(const ant_shape_t *shape) {
  return shape->ref_count > 1u + (shape->parent != NULL);
}

bool ant_gc_shapes_sweep(ant_t *js) {
  bool freed_any = false;
  uint16_t epoch = js->shapes.gc_epoch;
  shape_index_layout_trim(&js->index_layout_shape, epoch);

  for (int i = 0; i <= (int)ANT_INOBJ_MAX_SLOTS; i++) {
    ant_shape_t *root = js->shapes.roots[i];
    if (root && shape_prune_dead_children(root, epoch)) freed_any = true;
  }
  
  for (ant_shape_roots_t *owner = js->shapes.proto_roots; owner; owner = owner->next)
    for (int i = 0; i <= (int)ANT_INOBJ_MAX_SLOTS; i++)
      if (owner->roots[i] && shape_prune_dead_children(owner->roots[i], epoch)) freed_any = true;
  
  ant_shape_t **link = &js->shapes.heap.shared;
  while (*link) {
    ant_shape_t *shape = *link;
    if (shape->gc_mark == epoch || shape_held_outside_tree(shape)) {
      link = &shape->next_shared;
      continue;
    }
    *link = shape->next_shared;
    shape_unshare(shape);
    freed_any = true;
  }
  shape_entry_pool_trim(&js->shapes.heap, js->shapes.heap.pool_len / 2);

  return freed_any;
}

int32_t ant_shape_lookup_interned(const ant_shape_t *shape, const char *interned) {
  shape_index_entry_t *entry = shape_lookup(shape, shape_key_interned(interned));
  return entry ? (int32_t)entry->slot : -1;
}

int32_t ant_shape_lookup_symbol(const ant_shape_t *shape, ant_offset_t sym_off) {
  shape_index_entry_t *entry = shape_lookup(shape, shape_key_symbol(sym_off));
  return entry ? (int32_t)entry->slot : -1;
}

bool ant_shape_add_interned(ant_t *js, ant_shape_t *shape, const char *interned, uint8_t attrs, uint32_t *out_slot) {
  return shape_add_key(js, shape, ANT_SHAPE_KEY_STRING, interned, 0, attrs, out_slot);
}

bool ant_shape_remove_slot(ant_t *js, ant_shape_t *shape, uint32_t slot) {
  if (!shape || slot >= shape->count) return false;
  if (!shape_prepare_metadata_write(shape)) return false;

  const ant_shape_prop_t *dp = &shape->props[slot];
  if (dp->type == ANT_SHAPE_KEY_DELETED) return false;
  
  uint64_t del_key = (dp->type == ANT_SHAPE_KEY_SYMBOL)
    ? shape_key_symbol(dp->key.sym_off)
    : shape_key_interned(dp->key.interned);

  shape_index_entry_t *del_entry = shape_lookup(shape, del_key);
  if (del_entry) del_entry->key = SHAPE_IDX_TOMB;

  memset(&shape->props[slot], 0, sizeof(shape->props[slot]));
  shape->props[slot].type = ANT_SHAPE_KEY_DELETED;
  shape->deleted_count++;

  while (
    shape->count > 0 &&
    shape->props[shape->count - 1].type == ANT_SHAPE_KEY_DELETED
  ) {
    shape->count--;
    shape->deleted_count--;
  }
  shape->descriptors->count = shape->count;
  
  ant_ic_epoch_bump(js);
  return true;
}

uint32_t ant_shape_count(const ant_shape_t *shape) {
  return shape ? shape->count : 0;
}

bool ant_shape_appends_slot(const ant_shape_t *from, const ant_shape_t *to, uint32_t slot) {
  if (!from || !to || from == to || slot != from->count || to->count != from->count + 1) return false;
  if (to->parent == from) return true;
  
  if (from->deleted_count || to->deleted_count || from->proto != to->proto) return false;
  if (from->exotic != to->exotic || from->exotic_ops != to->exotic_ops || from->inobj_limit != to->inobj_limit) return false;
  
  for (uint32_t i = 0; i < from->count; i++)
    if (!shape_prop_same(&from->props[i], &to->props[i])) return false;
  
  return true;
}

bool ant_shape_may_have_gc_refs(const ant_shape_t *shape) {
  return shape && shape->descriptors->may_have_gc_refs;
}

bool ant_shape_should_compact(const ant_shape_t *shape) {
  if (!shape || shape->deleted_count < SHAPE_COMPACT_MIN_TOMBSTONES) return false;
  return shape->deleted_count >= shape->count - shape->deleted_count;
}

uint32_t ant_shape_compact(ant_shape_t *shape) {
  if (!shape || shape->deleted_count == 0) return shape ? shape->count : 0;
  if (!shape_prepare_metadata_write(shape)) return shape->count;

  uint32_t dst = 0;
  for (uint32_t src = 0; src < shape->count; src++) {
    ant_shape_prop_t *prop = &shape->props[src];
    if (prop->type == ANT_SHAPE_KEY_DELETED) continue;

    uint64_t key = (prop->type == ANT_SHAPE_KEY_SYMBOL)
      ? shape_key_symbol(prop->key.sym_off)
      : shape_key_interned(prop->key.interned);
    
    shape_index_entry_t *entry = shape_lookup(shape, key);
    if (entry) entry->slot = dst;
    if (dst != src) shape->props[dst] = *prop;
    dst++;
  }

  if (dst < shape->count) memset(&shape->props[dst], 0,
    (shape->count - dst) * sizeof(*shape->props)
  );
  
  shape->count = dst;
  shape->descriptors->count = dst;
  shape->deleted_count = 0;
  
  return dst;
}

const ant_shape_prop_t *ant_shape_prop_at(const ant_shape_t *shape, uint32_t slot) {
  if (!shape || slot >= shape->count) return NULL;
  if (shape->props[slot].type == ANT_SHAPE_KEY_DELETED) return NULL;
  return &shape->props[slot];
}

ant_shape_prop_t *ant_shape_prop_mut_at(ant_shape_t *shape, uint32_t slot) {
  if (!shape || slot >= shape->count) return NULL;
  if (shape->props[slot].type == ANT_SHAPE_KEY_DELETED) return NULL;
  if (!shape_prepare_metadata_write(shape)) return NULL;
  shape->descriptors->may_have_gc_refs = true;
  return &shape->props[slot];
}

bool ant_shape_set_attrs_interned(ant_t *js, ant_shape_t *shape, const char *interned, uint8_t attrs) {
  int32_t slot = ant_shape_lookup_interned(shape, interned);
  if (slot < 0) return false;
  if (!shape_prepare_metadata_write(shape)) return false;
  shape->props[(uint32_t)slot].attrs = attrs;
  ant_ic_epoch_bump(js);
  return true;
}

bool ant_shape_set_attrs_symbol(ant_t *js, ant_shape_t *shape, ant_offset_t sym_off, uint8_t attrs) {
  int32_t slot = ant_shape_lookup_symbol(shape, sym_off);
  if (slot < 0) return false;
  if (!shape_prepare_metadata_write(shape)) return false;
  shape->props[(uint32_t)slot].attrs = attrs;
  ant_ic_epoch_bump(js);
  return true;
}

bool ant_shape_clear_attrs_all(ant_t *js, ant_shape_t *shape, uint8_t clear) {
  uint32_t count = shape->count;
  uint32_t i = 0;
  while (i < count && (shape->props[i].type == ANT_SHAPE_KEY_DELETED || !(shape->props[i].attrs & clear))) i++;
  if (i == count) return true;
  if (!shape_prepare_metadata_write(shape)) return false;
  for (; i < count; i++) {
    if (shape->props[i].type != ANT_SHAPE_KEY_DELETED) shape->props[i].attrs &= (uint8_t)~clear;
  }
  ant_ic_epoch_bump(js);
  return true;
}

bool ant_shape_permute(ant_t *js, ant_shape_t *shape, const uint32_t *order) {
  uint32_t count = shape->count;
  if (shape->deleted_count || !shape_prepare_metadata_write(shape)) return false;

  ant_shape_prop_t *moved = malloc((size_t)count * sizeof(*moved));
  if (!moved) return false;
  memcpy(moved, shape->props, (size_t)count * sizeof(*moved));

  for (uint32_t slot = 0; slot < count; slot++) {
    ant_shape_prop_t *prop = &shape->props[slot];
    *prop = moved[order[slot]];
    uint64_t key = prop->type == ANT_SHAPE_KEY_SYMBOL ? shape_key_symbol(prop->key.sym_off) : shape_key_interned(prop->key.interned);
    shape_index_entry_t *entry = shape_lookup(shape, key);
    if (entry) entry->slot = slot;
  }

  free(moved);
  ant_ic_epoch_bump(js);
  return true;
}

uint8_t ant_shape_get_attrs(const ant_shape_t *shape, uint32_t slot) {
  const ant_shape_prop_t *prop = ant_shape_prop_at(shape, slot);
  return prop ? prop->attrs : ANT_PROP_ATTR_DEFAULT;
}

bool ant_shape_clear_accessor_slot(ant_t *js, ant_shape_t *shape, uint32_t slot) {
  ant_shape_prop_t *prop = ant_shape_prop_mut_at(shape, slot);
  if (!prop) return false;
  prop->has_getter = 0;
  prop->has_setter = 0;
  prop->getter = 0;
  prop->setter = 0;
  ant_ic_epoch_bump(js);
  return true;
}
