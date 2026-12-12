#pragma once

#include "isolate.h"
#include "gc/objects.h"

static constexpr unsigned ANT_OBJECT_ARENA_COUNT = 4;
static constexpr uint8_t ANT_OBJECT_ARENA_INDEX[ANT_INOBJ_MAX_SLOTS + 1] = {0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3};

static constexpr size_t ANT_OBJECT_ARENA_OFFSET[ANT_OBJECT_ARENA_COUNT] = {
  offsetof(ant_t, obj_arena), offsetof(ant_t, obj_wide_arena),
  offsetof(ant_t, obj_medium_arena), offsetof(ant_t, obj_large_arena),
};

static_assert(
  ANT_INOBJ_BASE_SLOTS == 4 && ANT_INOBJ_WIDE_SLOTS == 8 && ANT_INOBJ_MEDIUM_SLOTS == 12 && ANT_INOBJ_LARGE_SLOTS == 16,
  "ANT_OBJECT_ARENA_INDEX maps slot counts to cell classes"
);

static inline ant_fixed_arena_t *ant_object_arena_at(ant_t *js, unsigned index) {
  return (ant_fixed_arena_t *)((char *)js + ANT_OBJECT_ARENA_OFFSET[index]);
}

static inline ant_fixed_arena_t *ant_object_arena_for(ant_t *js, uint32_t inobj_limit) {
  return ant_object_arena_at(js, ANT_OBJECT_ARENA_INDEX[inobj_limit]);
}

static inline size_t ant_object_arena_live(const ant_t *js, const ant_fixed_arena_t *a) {
  if (a != &js->obj_arena) return a->live_count;
  size_t sized = js->obj_wide_arena.live_count + js->obj_medium_arena.live_count + js->obj_large_arena.live_count;
  return a->live_count > sized ? a->live_count - sized : 0;
}

static inline ant_object_t *ant_object_cell_alloc(ant_t *js, uint32_t inobj_limit) {
  ant_fixed_arena_t *a = ant_object_arena_for(js, inobj_limit);
  if (a->run_cursor == a->run_end && !Ant_Arena_RefillObjectRun(a)) return NULL;
  ant_object_t *obj = (ant_object_t *)a->run_cursor;
  a->run_cursor += a->elem_size;
  js->obj_arena.live_count++;
  if (a != &js->obj_arena) a->live_count++;
  return obj;
}

static inline uint32_t object_chunk_scale(const ant_t *js, uint64_t offset) {
  size_t slot = offset >> ANT_ARENA_CHUNK_SHIFT;
  return slot < js->obj_arena.table_slots ? js->obj_arena.object_scales[slot] : 0;
}

static inline bool object_cell_allocated(const ant_object_chunk_t *chunk, uint32_t cell) {
  return (chunk->words[cell >> 6].allocated >> (cell & 63)) & 1;
}

static inline ant_object_t *Ant_ObjectHeap_CellAt(const ant_t *js, const void *ptr) {
  if (!object_chunk_scale(js, (uintptr_t)ptr - js->obj_arena.table_base)) return NULL;
  ant_object_chunk_t *chunk = Ant_ObjectHeap_Chunk(ptr);
  uint32_t cell = Ant_ObjectHeap_CellIndex(chunk, ptr);
  if (cell >= chunk->cell_count || !object_cell_allocated(chunk, cell)) return NULL;
  return (ant_object_t *)((uint8_t *)chunk + cell * chunk->elem_size);
}

static inline bool object_in_open_run(const ant_fixed_arena_t *a, const void *ptr) {
  const uint8_t *cell = ptr;
  if (cell >= a->run_cursor && cell < a->run_end) return true;
  if (!a->next_run || cell < a->next_run || cell >= a->queued_end) return false;
  for (const uint8_t *run = a->next_run; run; run = ((const ant_object_run_t *)run)->next)
    if (cell >= run && cell < ((const ant_object_run_t *)run)->end) return true;
  return false;
}

static inline bool object_mark_bit(ant_object_chunk_t *chunk, uint32_t cell, bool parallel) {
  ant_cell_bits_t *word = &chunk->words[cell >> 6];
  uint64_t bit = UINT64_C(1) << (cell & 63);
  uint64_t marked = __atomic_load_n(&word->marked, __ATOMIC_RELAXED);
  if ((marked & bit) || !(word->allocated & bit)) return false;
  if (parallel) return !(__atomic_fetch_or(&word->marked, bit, __ATOMIC_RELAXED) & bit);
  word->marked = marked | bit;
  return true;
}

static inline bool Ant_ObjectHeap_TryMark(const ant_object_t *obj, bool parallel) {
  ant_object_chunk_t *chunk = Ant_ObjectHeap_Chunk(obj);
  return object_mark_bit(chunk, Ant_ObjectHeap_CellIndex(chunk, obj), parallel);
}

static inline bool Ant_ObjectHeap_MarkOffset(const ant_t *js, uint64_t offset, ant_object_t *obj, bool parallel) {
  uint32_t scale = object_chunk_scale(js, offset);
  if (!scale) return false;
  uint32_t within = (uint32_t)offset & (ANT_ARENA_CHUNK_SIZE - 1);
  uint32_t cell = (uint32_t)(((uint64_t)(within >> 3) * scale) >> 32);
#ifdef ANT_GC_VERIFY
  Ant_Assert(cell < Ant_ObjectHeap_Chunk(obj)->cell_count, "a marked value points past its chunk's last cell");
#endif
  return object_mark_bit(Ant_ObjectHeap_Chunk(obj), cell, parallel);
}

static inline void gc_note_survivor(ant_object_t *obj) {
  if (!obj->flags.generation) obj->flags.generation = 1;
}

static inline size_t ant_object_live_bytes(const ant_t *js) {
  return
    js->obj_arena.live_count * ANT_OBJECT_SIZE +
    js->obj_wide_arena.live_count * (ANT_OBJECT_WIDE_SIZE - ANT_OBJECT_SIZE) +
    js->obj_medium_arena.live_count * (ANT_OBJECT_MEDIUM_SIZE - ANT_OBJECT_SIZE) +
    js->obj_large_arena.live_count * (ANT_OBJECT_LARGE_SIZE - ANT_OBJECT_SIZE);
}

static inline size_t ant_object_committed(const ant_t *js) {
  return js->obj_arena.committed + js->obj_wide_arena.committed + js->obj_medium_arena.committed + js->obj_large_arena.committed;
}

static inline bool ant_object_arena_contains(const ant_t *js, const void *ptr) {
  return
    ptr && Ant_ObjectHeap_CellAt(js, ptr) == ptr && !object_in_open_run(&js->obj_arena, ptr) &&
    !object_in_open_run(&js->obj_wide_arena, ptr) && !object_in_open_run(&js->obj_medium_arena, ptr) &&
    !object_in_open_run(&js->obj_large_arena, ptr);
}
