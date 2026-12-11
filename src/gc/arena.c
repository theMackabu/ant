#include "arena.h"

#if !defined(_WIN32) && !defined(ANT_WASM_EMBED)
#include <pthread.h>
#endif

static constexpr size_t ARENA_INITIAL_COMMIT = 2ULL * 1024 * 1024;
static constexpr size_t ARENA_MIN_GROW = 64ULL * 1024;
static constexpr unsigned ARENA_CAGE_KEEP_SHIFT = 5;

static _Atomic(uint32_t) *arena_owners = NULL;
static _Atomic(uint16_t) *arena_ordinals = NULL;
static uintptr_t arena_table_base = 0;
static size_t arena_table_slots = 0;
static _Atomic(uint32_t) arena_next_id = 1;

#ifdef ANT_WASM_EMBED

static constexpr size_t ARENA_WASM_SLOTS = ((uint64_t)UINT32_MAX + 1) >> ANT_ARENA_CHUNK_SHIFT;
static _Atomic(uint32_t) wasm_arena_owners[ARENA_WASM_SLOTS];
static _Atomic(uint16_t) wasm_arena_ordinals[ARENA_WASM_SLOTS];

static bool arena_table_ready(void) {
  if (!arena_table_slots) {
    arena_owners = wasm_arena_owners;
    arena_ordinals = wasm_arena_ordinals;
    arena_table_slots = ARENA_WASM_SLOTS;
  }
  return true;
}

#else

#ifdef _WIN32
static SRWLOCK arena_table_lock = SRWLOCK_INIT;
static void arena_table_lock_acquire(void) { AcquireSRWLockExclusive(&arena_table_lock); }
static void arena_table_lock_release(void) { ReleaseSRWLockExclusive(&arena_table_lock); }
#else
static pthread_mutex_t arena_table_lock = PTHREAD_MUTEX_INITIALIZER;
static void arena_table_lock_acquire(void) { pthread_mutex_lock(&arena_table_lock); }
static void arena_table_lock_release(void) { pthread_mutex_unlock(&arena_table_lock); }
#endif

static bool arena_table_ready(void) {
  arena_table_lock_acquire();
  if (!arena_table_slots && ant_cage_base_address) {
    size_t slots = (ant_cage_reserved_size + ANT_ARENA_CHUNK_SIZE - 1) >> ANT_ARENA_CHUNK_SHIFT;
    _Atomic(uint32_t) *owners = calloc(slots, sizeof(*owners));
    _Atomic(uint16_t) *ordinals = calloc(slots, sizeof(*ordinals));
    if (owners && ordinals) {
      arena_owners = owners;
      arena_ordinals = ordinals;
      arena_table_base = ant_cage_base_address;
      arena_table_slots = slots;
    } else {
      free(owners);
      free(ordinals);
    }
  }
  bool ready = arena_table_slots != 0;
  arena_table_lock_release();
  return ready;
}

#endif

static uint32_t arena_take_id(void) {
  uint32_t id;
  do id = atomic_fetch_add_explicit(&arena_next_id, 1, memory_order_relaxed) & ~ANT_ARENA_PARTIAL_CHUNK;
  while (id == 0);
  return id;
}

static inline size_t arena_chunk_slot(const uint8_t *base) {
  return (size_t)(((uintptr_t)base - arena_table_base) >> ANT_ARENA_CHUNK_SHIFT);
}

static void arena_chunk_publish(ant_fixed_arena_t *a, uint32_t index, bool partial) {
  size_t slot = arena_chunk_slot(a->chunks[index].base);
  atomic_store_explicit(&arena_ordinals[slot], (uint16_t)index, memory_order_relaxed);
  atomic_store_explicit(&arena_owners[slot], partial ? a->id | ANT_ARENA_PARTIAL_CHUNK : a->id, memory_order_relaxed);
}

static void arena_chunk_release(ant_fixed_arena_t *a, uint32_t index) {
  ant_arena_chunk_t *chunk = &a->chunks[index];
  atomic_store_explicit(&arena_owners[arena_chunk_slot(chunk->base)], 0, memory_order_relaxed);
  if (a->object_scales) a->object_scales[arena_chunk_slot(chunk->base)] = 0;
  a->committed -= chunk->committed;
  ant_cage_free(chunk->base, ANT_ARENA_CHUNK_SIZE);
  *chunk = (ant_arena_chunk_t){0};
}

static size_t arena_grow_step(const ant_fixed_arena_t *a) {
  size_t grow = a->committed / 4;
  if (grow < ARENA_MIN_GROW) grow = ARENA_MIN_GROW;
  if (grow > ARENA_GROW_INCREMENT) grow = ARENA_GROW_INCREMENT;
  return grow;
}

static size_t arena_commit_target(const ant_fixed_arena_t *a, size_t committed, size_t want, size_t needed) {
  size_t target = ant_arena_round_up_page(committed + want);
  if (target > ANT_ARENA_CHUNK_SIZE) target = ANT_ARENA_CHUNK_SIZE;
  if (target - committed > a->limit - a->committed) target = committed + (a->limit - a->committed);
  return target >= needed ? target : 0;
}

static void arena_point_at(ant_fixed_arena_t *a, uint32_t index, size_t used) {
  ant_arena_chunk_t *chunk = &a->chunks[index];
  size_t usable = chunk->committed < a->chunk_bytes ? chunk->committed : a->chunk_bytes;
  a->cursor = chunk->base + used;
  a->end = chunk->base + usable;
  a->last_end = chunk->base + ANT_ARENA_CHUNK_SIZE;
}

static void arena_bind_table(ant_fixed_arena_t *a) {
  a->owners = arena_owners;
  a->ordinals = arena_ordinals;
  a->table_base = arena_table_base;
  a->table_slots = arena_table_slots;
}

static bool arena_add_chunk(ant_fixed_arena_t *a, size_t want) {
  if (a->committed >= a->limit || a->chunk_count >= ANT_ARENA_MAX_CHUNKS) return false;

  if (a->chunk_count == a->chunk_cap) {
    uint32_t cap = a->chunk_cap ? a->chunk_cap * 2 : 4;
    ant_arena_chunk_t *chunks = realloc(a->chunks, (size_t)cap * sizeof(*chunks));
    if (!chunks) return false;
    a->chunks = chunks;
    a->chunk_cap = cap;
  }

  size_t prefix = 0;
  if (a->epoch_offset == ANT_ARENA_OBJECT_CELLS) {
    size_t words = (fixed_arena_slots_per_chunk(a) + 63) / 64;
    size_t bytes = sizeof(ant_object_chunk_t) + words * sizeof(ant_cell_bits_t);
    prefix = (bytes + a->elem_size - 1) / a->elem_size * a->elem_size;
  }
  size_t target = arena_commit_target(a, 0, want, ant_arena_round_up_page(prefix + a->elem_size));
  if (!target) return false;

  uint8_t *base = ant_cage_reserve(ANT_ARENA_CHUNK_SIZE, ANT_ARENA_CHUNK_SIZE, ant_cage_reserved_size >> ARENA_CAGE_KEEP_SHIFT);
  if (!base) return false;

  if (!arena_table_ready() || ant_arena_commit(base, 0, target) != 0) {
    ant_cage_free(base, ANT_ARENA_CHUNK_SIZE);
    return false;
  }

  arena_bind_table(a);
  uint32_t index = a->chunk_count++;
  a->chunks[index] = (ant_arena_chunk_t){ .base = base, .used = 0, .committed = target };
  a->committed += target;

  if (index) arena_chunk_publish(a, index - 1, false);
  arena_chunk_publish(a, index, true);
  if (prefix) {
    ant_object_chunk_t *chunk = (ant_object_chunk_t *)base;
    memset(chunk, 0, prefix);
    chunk->elem_size = (uint32_t)a->elem_size;
    chunk->cell_count = (uint32_t)fixed_arena_slots_per_chunk(a);
    chunk->reciprocal = (uint32_t)(((UINT64_C(1) << 32) + a->elem_size / 8 - 1) / (a->elem_size / 8));
    chunk->first_cell = (uint32_t)(prefix / a->elem_size);
    if (a->object_scales) a->object_scales[arena_chunk_slot(base)] = chunk->reciprocal;
  }
  arena_point_at(a, index, prefix);

  return true;
}

bool fixed_arena_init(ant_fixed_arena_t *a, size_t elem_size, size_t epoch_offset, size_t max_size, bool mapped) {
  *a = (ant_fixed_arena_t){
    .elem_size = elem_size,
    .epoch_offset = epoch_offset,
    .chunk_bytes = ANT_ARENA_CHUNK_SIZE / elem_size * elem_size,
    .limit = ant_arena_round_up_page(max_size),
  };

  if (!a->chunk_bytes) return false;
  a->id = arena_take_id();
  if (mapped || !arena_table_ready()) return arena_add_chunk(a, ARENA_INITIAL_COMMIT);
  arena_bind_table(a);
  return true;
}

void fixed_arena_destroy(ant_fixed_arena_t *a) {
  while (a->chunk_count) arena_chunk_release(a, --a->chunk_count);
  free(a->chunks);
  *a = (ant_fixed_arena_t){ .elem_size = a->elem_size, .epoch_offset = a->epoch_offset, .chunk_bytes = a->chunk_bytes };
}

__attribute__((noinline)) bool fixed_arena_refill(ant_fixed_arena_t *a) {
  if (a->chunk_count) {
    uint32_t index = a->chunk_count - 1;
    ant_arena_chunk_t *chunk = &a->chunks[index];
    size_t used = (size_t)(a->cursor - chunk->base);

    if (used + a->elem_size <= a->chunk_bytes) {
      size_t target = arena_commit_target(a, chunk->committed, arena_grow_step(a), used + a->elem_size);
      if (!target || ant_arena_commit(chunk->base, chunk->committed, target) != 0) return false;
      a->committed += target - chunk->committed;
      chunk->committed = target;
      arena_point_at(a, index, used);
      return true;
    }

    chunk->used = used;
  }

  return arena_add_chunk(a, a->chunk_count ? arena_grow_step(a) : ARENA_INITIAL_COMMIT);
}

void fixed_arena_release_chunk(ant_fixed_arena_t *a, uint32_t index) {
  if (index + 1 >= a->chunk_count) return;
  arena_chunk_release(a, index);
  memmove(&a->chunks[index], &a->chunks[index + 1], (a->chunk_count - index - 1) * sizeof(*a->chunks));
  a->chunk_count--;
  for (uint32_t c = index; c < a->chunk_count; c++) arena_chunk_publish(a, c, c + 1 == a->chunk_count);
  if (a->scan_chunk > index) a->scan_chunk--;
}

void fixed_arena_trim(ant_fixed_arena_t *a, uint32_t index, size_t used) {
  if (index >= a->chunk_count) return;
  while (a->chunk_count > index + 1) arena_chunk_release(a, --a->chunk_count);

  ant_arena_chunk_t *chunk = &a->chunks[index];
  size_t keep = ant_arena_round_up_page(used);

  if (keep < chunk->committed && ant_arena_decommit(chunk->base, chunk->committed, used) == 0) {
    a->committed -= chunk->committed - keep;
    chunk->committed = keep;
  }

  chunk->used = used;
  arena_chunk_publish(a, index, true);
  arena_point_at(a, index, used);
}

static uint64_t cell_mask(uint32_t count) {
  return UINT64_MAX >> (64 - count);
}

static void set_object_range(ant_object_chunk_t *chunk, uint32_t cell, uint32_t count, bool allocated) {
  while (count) {
    uint32_t bit = cell & 63;
    uint32_t n = count < 64 - bit ? count : 64 - bit;
    uint64_t mask = cell_mask(n) << bit;
    if (allocated) chunk->words[cell >> 6].allocated |= mask;
    else chunk->words[cell >> 6].allocated &= ~mask;
    cell += n;
    count -= n;
  }
}

static void release_object_run(ant_fixed_arena_t *a, uint8_t *cursor, uint8_t *end) {
  ant_object_chunk_t *chunk = Ant_ObjectHeap_Chunk(cursor);
  uint32_t first = Ant_ObjectHeap_CellIndex(chunk, cursor);
  set_object_range(chunk, first, (uint32_t)((end - cursor) / a->elem_size), false);
  uint32_t c = atomic_load_explicit(&a->ordinals[arena_chunk_slot((uint8_t *)chunk)], memory_order_relaxed);
  if (c < a->scan_chunk) a->scan_chunk = c;
  if ((first >> 6) < chunk->free_word) chunk->free_word = first >> 6;
}

void Ant_Arena_FinishObjectRun(ant_fixed_arena_t *a) {
  if (a->run_cursor != a->run_end) release_object_run(a, a->run_cursor, a->run_end);
  for (uint8_t *run = a->next_run; run;) {
    ant_object_run_t queued = *(ant_object_run_t *)run;
    release_object_run(a, run, queued.end);
    run = queued.next;
  }
  a->next_run = a->run_end = a->run_cursor = NULL;
}

static constexpr uint32_t OBJECT_RUN_LIMIT = 1024;
static constexpr uint32_t OBJECT_RUN_BATCH = 64;

static uint64_t free_cells_in_word(const ant_object_chunk_t *chunk, uint32_t word, uint32_t limit) {
  uint64_t available = ~(chunk->words[word].allocated | chunk->words[word].release);
  if (word == chunk->first_cell >> 6) available &= UINT64_MAX << (chunk->first_cell & 63);
  if (limit - word * 64 < 64) available &= cell_mask(limit - word * 64);
  return available;
}

static void open_object_run(ant_fixed_arena_t *a) {
  ant_object_run_t run = *(ant_object_run_t *)a->next_run;
  a->run_cursor = a->next_run;
  a->run_end = run.end;
  a->next_run = run.next;
}

static uint8_t **queue_object_run(ant_fixed_arena_t *a, ant_object_chunk_t *chunk, uint32_t first, uint32_t count, uint8_t **tail) {
  set_object_range(chunk, first, count, true);
  ant_object_run_t *run = (ant_object_run_t *)((uint8_t *)chunk + (size_t)first * a->elem_size);
  run->next = NULL;
  run->end = (uint8_t *)run + (size_t)count * a->elem_size;
  a->queued_end = run->end;
  *tail = (uint8_t *)run;
  return &run->next;
}

static bool queue_free_runs(ant_fixed_arena_t *a, ant_object_chunk_t *chunk, uint32_t limit) {
  uint32_t word = chunk->free_word > chunk->first_cell >> 6 ? chunk->free_word : chunk->first_cell >> 6;
  uint32_t first = 0, open = 0, cells = 0, runs = 0;
  uint8_t **tail = &a->next_run;

  for (; word * 64 < limit && open + cells < OBJECT_RUN_LIMIT && runs < OBJECT_RUN_BATCH; word++) {
    uint64_t available = free_cells_in_word(chunk, word, limit);
    for (uint32_t bit = 0, n; bit < 64; bit += n) {
      uint64_t rest = available >> bit;
      bool is_free = rest & 1;
      uint64_t change = is_free ? ~rest : rest;
      n = change ? (uint32_t)__builtin_ctzll(change) : 64 - bit;
      if (is_free) {
        if (!open) first = word * 64 + bit;
        open += n;
      } else if (open) {
        tail = queue_object_run(a, chunk, first, open, tail);
        cells += open;
        open = 0;
        runs++;
      }
    }
  }

  if (open) queue_object_run(a, chunk, first, open, tail);
  chunk->free_word = word;
  if (!a->next_run) return false;
  chunk->dirty = true;
  open_object_run(a);
  return true;
}

bool Ant_Arena_RefillObjectRun(ant_fixed_arena_t *a) {
  if (a->next_run) {
    open_object_run(a);
    return true;
  }

  for (; a->scan_chunk < a->chunk_count; a->scan_chunk++) {
    ant_object_chunk_t *chunk = (ant_object_chunk_t *)a->chunks[a->scan_chunk].base;
    uint32_t limit = (uint32_t)(fixed_arena_chunk_used(a, a->scan_chunk) / a->elem_size);
    if (queue_free_runs(a, chunk, limit)) return true;
  }

  if ((size_t)(a->end - a->cursor) < a->elem_size && !fixed_arena_refill(a)) return false;
  ant_object_chunk_t *chunk = Ant_ObjectHeap_Chunk(a->cursor);
  uint32_t first = Ant_ObjectHeap_CellIndex(chunk, a->cursor);
  uint32_t count = (uint32_t)((a->end - a->cursor) / a->elem_size);
  if (count > OBJECT_RUN_LIMIT) count = OBJECT_RUN_LIMIT;
  set_object_range(chunk, first, count, true);
  chunk->dirty = true;
  a->run_cursor = a->cursor;
  a->run_end = a->cursor = a->run_cursor + (size_t)count * a->elem_size;
  a->scan_chunk = a->chunk_count;
  return true;
}
