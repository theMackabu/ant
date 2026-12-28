#pragma once

#include "types.h"
#include "object.h"

#include <time.h>
#ifdef ANT_WASM_EMBED
#include "wasm_embed.h"
#endif

static constexpr int GC_ARRAY_STORAGE_CLASSES = 9;
static constexpr uint8_t ANT_GC_DEAD = 0xFF;

typedef struct {
  ant_value_t *head[GC_ARRAY_STORAGE_CLASSES];
  uint32_t count[GC_ARRAY_STORAGE_CLASSES];
  uint32_t demand[GC_ARRAY_STORAGE_CLASSES];
} gc_array_storage_cache_t;

typedef struct gc_vm_seg {
  struct gc_vm_seg *prev;
  uintptr_t lo, hi;
  uintptr_t fp;
  uint32_t jit_depth;
  int entry_vm_fp;
} gc_vm_seg_t;

typedef struct gc_func_mark_profile {
  bool enabled;
  uint64_t collections;
  uint64_t func_visits;
  uint64_t child_edges;
  uint64_t const_slots;
  uint64_t time_ns;
} gc_func_mark_profile_t;

typedef struct {
  size_t objects;
  size_t array_bytes;
  size_t overflow_bytes;
} gc_major_tally_t;

static inline uint64_t gc_now_ns(void) {
#ifdef ANT_WASM_EMBED
  return (uint64_t)(ant_wasm_now_ms() * 1000000.0);
#else
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
#endif
}

#if defined(__aarch64__) && defined(__linux__)
#define GC_VM_SEG_SAVED_REGS_BYTES 64u
#elif defined(__aarch64__)
#define GC_VM_SEG_SAVED_REGS_BYTES 144u
#elif defined(__x86_64__)
#define GC_VM_SEG_SAVED_REGS_BYTES 40u
#else
#define GC_VM_SEG_SAVED_REGS_BYTES 0u
#endif

static constexpr uint32_t GC_CARD_SHIFT = 7;
static constexpr uint32_t GC_CARD_SLOTS = 1u << GC_CARD_SHIFT;
static constexpr uint32_t GC_CARD_MIN_CAP = 1024;

struct gc_card_table {
  uint32_t ncards;
  bool all_dirty;
  uint64_t bits[];
};

static inline gc_card_table_t *gc_cards_of(const ant_object_t *arr) {
  ant_object_sidecar_t *sidecar = ant_object_sidecar(arr);
  return sidecar ? sidecar->gc_cards : NULL;
}

static inline bool gc_card_is_set(const gc_card_table_t *cards, uint32_t card) {
  return (cards->bits[card / 64u] & (UINT64_C(1) << (card % 64u))) != 0;
}

static inline void gc_card_set(gc_card_table_t *cards, uint32_t card) {
  cards->bits[card / 64u] |= UINT64_C(1) << (card % 64u);
}

void gc_remember_element(ant_t *js, ant_object_t *arr, uint32_t idx);
void gc_cards_mark_all(ant_object_t *arr);

static inline __attribute__((always_inline)) uintptr_t gc_native_sp(void) {
  uintptr_t sp;
#if defined(__aarch64__)
  __asm__ volatile("mov %0, sp" : "=r"(sp));
#elif defined(__x86_64__)
  __asm__ volatile("mov %%rsp, %0" : "=r"(sp));
#else
  volatile char marker; sp = (uintptr_t)&marker;
#endif
  return sp;
}

typedef void (*gc_extra_roots_fn)(ant_t *js);
typedef void (*gc_stack_range_fn)(ant_t *js, void *ctx, uintptr_t lo, uintptr_t hi);

typedef struct gc_shared_elements {
  uint32_t refs;
  uint32_t count;
  bool copy_on_create;
  bool outgrown;
  bool has_holes;
  bool has_heap;
  ant_value_t values[];
} gc_shared_elements_t;

uint64_t gc_get_epoch(ant_t *js);
uint64_t gc_objects_run(ant_t *js, gc_extra_roots_fn extra_roots);

uint32_t gc_array_storage_fit(uint32_t cap);
int gc_array_storage_fit_class(uint32_t cap);
struct ant_promise_state *gc_promise_state_alloc(ant_t *js);

bool gc_obj_is_marked(ant_t *js, const ant_object_t *obj);
bool gc_value_is_weak(ant_value_t value);
bool gc_value_is_marked(ant_t *js, ant_value_t value);
bool gc_object_is_dead(ant_t *js, const ant_object_t *obj);

void gc_mark_str(ant_t *js, ant_value_t v);
void gc_mark_value(ant_t *js, ant_value_t v);
void gc_mark_closure(ant_t *js, sv_closure_t *c);
void gc_mark_coroutine(ant_t *js, coroutine_t *coro);
void gc_mark_arguments_cells(ant_t *js, ant_value_t obj);
void gc_mark_func_ref(ant_t *js, sv_func_t *func);
void gc_mark_upvalue_cells(ant_t *js, sv_upvalue_t *const *cells, uint32_t count);
void gc_mark_conservative_range(ant_t *js, const void *ptr, size_t size);

void gc_scrub_dead_stack(void);
void gc_scrub_stack_to(uintptr_t low);
void gc_lazy_sweep_step(ant_t *js);
void gc_lazy_sweep_finish(ant_t *js);
void gc_lazy_sweep_idle(ant_t *js, int64_t budget_ms);

void gc_closures_destroy(ant_t *js);
void gc_objects_run_minor(ant_t *js);
void gc_pin_existing_objects(ant_t *js);
void gc_object_free(ant_t *js, ant_object_t *obj);
void gc_stack_live_ranges(ant_t *js, gc_stack_range_fn fn, void *ctx);
void gc_shared_elements_finalize(ant_t *js, ant_object_t *obj);

ant_value_t *gc_array_storage_alloc(ant_t *js, uint32_t cap);
ant_value_t *gc_array_storage_grow(ant_t *js, ant_value_t *data, uint32_t old_cap, uint32_t new_cap);

void gc_array_storage_release(ant_t *js, ant_value_t *data, uint32_t cap);
size_t gc_array_storage_cached_bytes(ant_t *js);

void gc_array_storage_trim(ant_t *js);
void gc_array_storage_cache_destroy(ant_t *js);
void gc_shared_elements_mark(ant_t *js, const gc_shared_elements_t *block);
void gc_root_pending_promise(ant_t *js, ant_object_t *obj);
void gc_watch_promise_waiter(ant_t *js, ant_object_t *obj);
void gc_unpin_pending_promise(ant_t *js, ant_object_t *obj);
void gc_promise_waiter_removed(ant_t *js, ant_object_t *obj);
void gc_unroot_pending_promise(ant_t *js, ant_object_t *obj);

gc_shared_elements_t *gc_shared_elements_alloc(ant_t *js, const ant_value_t *values, uint32_t count);
void gc_shared_elements_release(ant_t *js, gc_shared_elements_t *block);

static inline void gc_shared_elements_retain(gc_shared_elements_t *block) {
  block->refs++;
}

static inline gc_shared_elements_t *gc_shared_elements_of(ant_value_t *data) {
  return (gc_shared_elements_t *)(void *)((char *)data - offsetof(gc_shared_elements_t, values));
}

static inline __attribute__((always_inline)) 
void gc_major_note_marked(ant_object_t *obj, gc_major_tally_t *tally) {
  tally->objects++;
  obj->flags.generation = 1;
  
  if (obj->type_tag == kTypeArray && obj->u.array.data && obj->finalizer != gc_shared_elements_finalize)
    tally->array_bytes += sizeof(ant_value_t) * (size_t)obj->u.array.cap;
  
  if (__builtin_expect(obj->overflow_prop != NULL, 0) && obj->shape)
    tally->overflow_bytes += sizeof(ant_value_t) * (size_t)ant_object_overflow_cap(obj);
}

static inline void gc_major_tally_add(gc_major_tally_t *into, const gc_major_tally_t *from) {
  into->objects += from->objects;
  into->array_bytes += from->array_bytes;
  into->overflow_bytes += from->overflow_bytes;
}
