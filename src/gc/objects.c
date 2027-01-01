#include "ptr.h"
#include "realm.h"
#include "sugar.h"
#include "shapes.h"
#include "proto_watch.h"
#include "utils.h"
#include "handles.h"
#include "debug.h"

#include "silver/jit.h"
#include "silver/engine.h"
#include "silver/eval_env.h"
#include "jit/entry_stub.h"
#include "modules/regex.h"
#include "modules/generator.h"
#include "modules/buffer.h"
#include "modules/collections.h"

#include "gc.h"
#include "gc/uv.h"
#include "gc/bigints.h"
#include "gc/objects.h"
#include "gc/verify.h"
#include "gc/roots.h"
#include "gc/weak.h"
#include "gc/modules.h"
#include "modules/host.h"
#include "modules/microtasks.h"
#include "gc/object_arenas.h"
#include "gc/parallel.h"

#include <stdlib.h>
#include <string.h>
#ifndef ANT_WASM_EMBED
#include <setjmp.h>
#endif
#include <utarray.h>

#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#include <sanitizer/asan_interface.h>
#define ANT_HAS_ASAN 1
#endif
#endif

#ifndef ANT_HAS_ASAN
#define ANT_HAS_ASAN 0
#endif

static inline bool gc_stack_word_readable(uintptr_t addr) {
#if ANT_HAS_ASAN
  return __asan_region_is_poisoned((void *)addr, sizeof(uint64_t)) == NULL;
#else
  return true;
#endif
}

static inline bool gc_get_stack_bounds(
  uintptr_t base, uintptr_t sp, uintptr_t *lo, uintptr_t *hi
) {
  if (base == 0 || sp == 0) return false;
  uintptr_t minp = (sp < base) ? sp : base;
  uintptr_t maxp = (sp < base) ? base : sp;

  uintptr_t aligned_lo = (minp + sizeof(uint64_t) - 1u) & ~(sizeof(uint64_t) - 1u);
  uintptr_t aligned_hi = maxp & ~(sizeof(uint64_t) - 1u);

  if (aligned_lo >= aligned_hi) return false;
  *lo = aligned_lo;
  *hi = aligned_hi;
  return true;
}

static_assert(
  offsetof(sv_closure_t, call_flags) == 0,
  "closure arena free-list links must overlay call_flags"
);

static_assert(
  SV_CALL_HAS_BOUND_ARGS < _Alignof(sv_closure_t),
  "closure arena sweeps re-read call_flags from free-list links; "
  "HAS_BOUND_ARGS must remain in the pointer-alignment-zero low bits"
);

void gc_func_mark_profile_enable(ant_t *js, bool enabled) {
  js->gc.func_profile.enabled = enabled;
}

void gc_func_mark_profile_reset(ant_t *js) {
  bool enabled = js->gc.func_profile.enabled;
  js->gc.func_profile = (gc_func_mark_profile_t){ .enabled = enabled };
}

gc_func_mark_profile_t gc_func_mark_profile_get(ant_t *js) {
  return js->gc.func_profile;
}

bool gc_obj_is_marked(ant_t *js, const ant_object_t *obj) {
  return obj && obj->mark_epoch == js->gc.obj_epoch;
}

static void gc_obj_epoch_wrapped(ant_t *js) {
  if (!js) return;
  for (size_t i = 0; i < js->permanent_root_len; i++)
    js->permanent_roots[i]->mark_epoch = 0;
  for (ant_object_t *o = js->objects; o; o = o->next)
    if (o->mark_epoch != ANT_GC_DEAD) o->mark_epoch = 0;
  for (ant_object_t *o = js->objects_old; o; o = o->next)
    if (o->mark_epoch != ANT_GC_DEAD) o->mark_epoch = 0;
  for (ant_object_t *o = js->permanent_objects; o; o = o->next)
    if (o->mark_epoch != ANT_GC_DEAD) o->mark_epoch = 0;
}

static inline ant_promise_state_t *gc_promise_state_unchecked(ant_object_t *obj) {
  return obj->u.promise.state;
}

static inline void gc_pending_promise_link(ant_t *js, ant_object_t *obj, ant_promise_state_t *pd, bool weak) {
  pd->gc_pending_weak = weak;
  pd->gc_pending_rooted = true;

  bool young = obj->flags.generation == 0;
  ant_object_t **list = young ? &js->pending_promises_young : &js->pending_promises_old;
  
  if (young && !*list) js->pending_promises_young_tail = obj;
  pd->gc_pending_prev = NULL;
  pd->gc_pending_next = *list;
  
  if (*list) gc_promise_state_unchecked(*list)->gc_pending_prev = obj;
  *list = obj;
}

void gc_root_pending_promise(ant_t *js, ant_object_t *obj) {
  ant_promise_state_t *pd = ant_object_promise_state(obj);
  if (!js || !pd) return;

  if (pd->gc_pending_rooted) pd->gc_pending_weak = false;
  else gc_pending_promise_link(js, obj, pd, false);
}

void gc_watch_promise_waiter(ant_t *js, ant_object_t *obj) {
  ant_promise_state_t *pd = ant_object_promise_state(obj);
  if (!js || !pd || pd->gc_pending_rooted) return;
  gc_pending_promise_link(js, obj, pd, true);
}

static void gc_promote_pending_promises(ant_t *js) {
  ant_object_t *young = js->pending_promises_young;
  if (!young) return;
  
  ant_object_t *tail = js->pending_promises_young_tail;
  gc_promise_state_unchecked(tail)->gc_pending_next = js->pending_promises_old;
  if (js->pending_promises_old) gc_promise_state_unchecked(js->pending_promises_old)->gc_pending_prev = tail;
  
  js->pending_promises_old = young;
  js->pending_promises_young = NULL;
  js->pending_promises_young_tail = NULL;
}

void gc_unroot_pending_promise(ant_t *js, ant_object_t *obj) {
  ant_promise_state_t *pd = ant_object_promise_state(obj);
  if (!js || !pd || !pd->gc_pending_rooted) return;

  pd->gc_pending_rooted = false;
  pd->gc_pending_weak = false;

  ant_object_t *prev = pd->gc_pending_prev;
  ant_object_t *next = pd->gc_pending_next;

  if (prev) gc_promise_state_unchecked(prev)->gc_pending_next = next;
  else if (js->pending_promises_young == obj) js->pending_promises_young = next;
  else if (js->pending_promises_old == obj) js->pending_promises_old = next;
  
  if (next) gc_promise_state_unchecked(next)->gc_pending_prev = prev;
  if (js->pending_promises_young_tail == obj) js->pending_promises_young_tail = prev;

  pd->gc_pending_next = NULL;
  pd->gc_pending_prev = NULL;
}

static constexpr size_t GC_REMEMBERED_ROSTER_RETAIN_CAP = 256;
static constexpr size_t GC_YOUNG_ROSTER_RETAIN_CAP = 32768;

static void *shrink_ptr_roster(void *entries, size_t *cap, size_t target_cap) {
  if (*cap <= target_cap * 2) return entries;
  void *shrunk = realloc(entries, target_cap * sizeof(void *));
  
  if (!shrunk) return entries;
  *cap = target_cap;
  
  return shrunk;
}

void gc_cards_mark_all(ant_object_t *arr) {
  gc_card_table_t *cards = gc_cards_of(arr);
  if (cards) cards->all_dirty = true;
}

static void gc_cards_clear(ant_object_t *obj) {
  if (obj->type_tag != kTypeArray) return;
  gc_card_table_t *cards = gc_cards_of(obj);
  if (!cards) return;
  memset(cards->bits, 0, ((cards->ncards + 63u) / 64u) * sizeof(uint64_t));
  cards->all_dirty = false;
}

static gc_card_table_t *gc_cards_for(ant_object_t *arr, uint32_t idx) {
  uint32_t need = (arr->u.array.cap + GC_CARD_SLOTS - 1u) >> GC_CARD_SHIFT;
  if (need <= (idx >> GC_CARD_SHIFT)) need = (idx >> GC_CARD_SHIFT) + 1u;

  gc_card_table_t *cards = gc_cards_of(arr);
  if (cards && cards->ncards >= need) return cards;

  size_t old_words = cards ? (cards->ncards + 63u) / 64u : 0;
  size_t words = (need + 63u) / 64u;
  gc_card_table_t *grown = realloc(cards, sizeof(*grown) + words * sizeof(uint64_t));
  
  if (!grown) return NULL;
  memset(grown->bits + old_words, 0, (words - old_words) * sizeof(uint64_t));

  if (!cards) {
    ant_object_sidecar_t *sidecar = ant_object_ensure_sidecar(arr);
    if (!sidecar) { free(grown); return NULL; }
    sidecar->gc_cards = grown;
    grown->all_dirty = arr->flags.in_remember_set;
  } else ant_object_sidecar(arr)->gc_cards = grown;

  grown->ncards = need;
  return grown;
}

static void gc_remember_push(ant_t *js, ant_object_t *obj) {
  if (obj->flags.in_remember_set) return;
  
  if (js->remember_set_len >= js->remember_set_cap) {
    size_t new_cap = js->remember_set_cap ? js->remember_set_cap * 2 : 64;
    ant_object_t **ns = realloc(js->remember_set, new_cap * sizeof(*ns));
    if (!ns) { js->gc_remember_overflow = true; return; }
    js->remember_set = ns;
    js->remember_set_cap = new_cap;
  }
  
  obj->flags.in_remember_set = 1;
  js->remember_set[js->remember_set_len++] = obj;
}

void gc_remember_add(ant_t *js, ant_object_t *obj) {
  if (!obj) return;
  if (obj->type_tag == kTypeArray && ant_object_has_sidecar(obj)) gc_cards_mark_all(obj);
  gc_remember_push(js, obj);
}

void gc_remember_props(ant_t *js, ant_object_t *obj) {
  if (obj) gc_remember_push(js, obj);
}

void gc_remember_element(ant_t *js, ant_object_t *arr, uint32_t idx) {
  gc_card_table_t *cards = arr->type_tag == kTypeArray && 
    arr->u.array.cap >= GC_CARD_MIN_CAP ? gc_cards_for(arr, idx) : NULL;
    
  if (!cards) { 
    gc_remember_add(js, arr);
    return;
  }

  gc_card_set(cards, idx >> GC_CARD_SHIFT);
  gc_remember_push(js, arr);
}

void gc_remember_upvalue(ant_t *js, struct sv_upvalue *uv) {
  if (!js || !uv || js->gc_objects_running || uv->in_remember_set) return;

  if (js->remembered_upvalue_len >= js->remembered_upvalue_cap) {
    size_t new_cap = js->remembered_upvalue_cap ? js->remembered_upvalue_cap * 2 : 64;
    struct sv_upvalue **entries = realloc(js->remembered_upvalues, new_cap * sizeof(*entries));
    if (!entries) { js->gc_remember_overflow = true; return; }
    js->remembered_upvalues = entries;
    js->remembered_upvalue_cap = new_cap;
  }

  uv->in_remember_set = 1;
  js->remembered_upvalues[js->remembered_upvalue_len++] = uv;
}

static void gc_mark_remembered_upvalues(ant_t *js) {
  for (size_t i = 0; i < js->remembered_upvalue_len; i++)
    gc_mark_value(js, *js->remembered_upvalues[i]->location);
}

static void gc_clear_remembered_upvalues(ant_t *js) {
  for (size_t i = 0; i < js->remembered_upvalue_len; i++)
    js->remembered_upvalues[i]->in_remember_set = 0;
  js->remembered_upvalue_len = 0;

  js->remembered_upvalues = shrink_ptr_roster(
    js->remembered_upvalues, &js->remembered_upvalue_cap,
    GC_REMEMBERED_ROSTER_RETAIN_CAP
  );
}

void gc_remember_closure(ant_t *js, struct sv_closure *c) {
  if (!js || !c || c->in_remember_set) return;

  if (js->remembered_closure_len >= js->remembered_closure_cap) {
    size_t new_cap = js->remembered_closure_cap ? js->remembered_closure_cap * 2 : 64;
    struct sv_closure **entries = realloc(js->remembered_closures, new_cap * sizeof(*entries));
    if (!entries) { js->gc_remember_overflow = true; return; }
    js->remembered_closures = entries;
    js->remembered_closure_cap = new_cap;
  }

  c->in_remember_set = 1;
  js->remembered_closures[js->remembered_closure_len++] = c;
}

static void gc_mark_remembered_closures(ant_t *js) {
  for (size_t i = 0; i < js->remembered_closure_len; i++)
    gc_mark_closure(js, js->remembered_closures[i]);
}

static void gc_clear_remembered_closures(ant_t *js) {
  for (size_t i = 0; i < js->remembered_closure_len; i++)
    js->remembered_closures[i]->in_remember_set = 0;
  js->remembered_closure_len = 0;

  js->remembered_closures = shrink_ptr_roster(
    js->remembered_closures, &js->remembered_closure_cap,
    GC_REMEMBERED_ROSTER_RETAIN_CAP
  );
}

void gc_track_young_closure_slow(ant_t *js, struct sv_closure *c) {
  if (js->young_closure_len >= js->young_closure_cap) {
    size_t new_cap = js->young_closure_cap ? js->young_closure_cap * 2 : 1024;
    struct sv_closure **entries = realloc(js->young_closures, new_cap * sizeof(*entries));
    if (!entries) return;
    js->young_closures = entries;
    js->young_closure_cap = new_cap;
  }
  js->young_closures[js->young_closure_len++] = c;
}

void gc_track_young_upvalue_slow(ant_t *js, struct sv_upvalue *uv) {
  if (js->young_upvalue_len >= js->young_upvalue_cap) {
    size_t new_cap = js->young_upvalue_cap ? js->young_upvalue_cap * 2 : 1024;
    struct sv_upvalue **entries = realloc(js->young_upvalues, new_cap * sizeof(*entries));
    if (!entries) return;
    js->young_upvalues = entries;
    js->young_upvalue_cap = new_cap;
  }
  js->young_upvalues[js->young_upvalue_len++] = uv;
}

static inline void gc_release_closure_payload(sv_closure_t *c) {
  c->func = NULL;
  if (!(c->call_flags & SV_CALL_BORROWED_UPVALS) && c->upvalues != c->inline_upvals) free(c->upvalues);
  c->upvalues = NULL;
  if (c->call_flags & SV_CALL_HAS_BOUND_ARGS) free(c->u.bound_argv);
  c->u.bound_argv = NULL;
}

void gc_closures_destroy(ant_t *js) {
  ant_fixed_arena_t *ca = &js->closure_arena;
  
  for (uint32_t chunk = 0; chunk < ca->chunk_count; chunk++) {
    uint8_t *base = ca->chunks[chunk].base;
    size_t used = fixed_arena_chunk_used(ca, chunk);
    
    for (size_t off = 0; off < used; off += ca->elem_size)
      gc_release_closure_payload((sv_closure_t *)(base + off));
  }
}

static void gc_sweep_young_closures(ant_t *js) {
  ant_fixed_arena_t *ca = &js->closure_arena;
  size_t used = js->young_closure_len;
  
  for (size_t i = 0; i < js->young_closure_len; i++) {
    sv_closure_t *c = js->young_closures[i];
    if (c->gc_epoch == js->gc.epoch) {
      c->generation = 1;
      js->gc_closure_promoted_since_major++;
      continue;
    }
    
    gc_release_closure_payload(c);
    if (GC_VERIFY_QUARANTINE_CLOSURE(c)) {
      if (ca->live_count) ca->live_count--;
      continue;
    }
    
    fixed_arena_free_elem(ca, c);
  }
  
  js->young_closure_len = 0;
  js->young_closure_trigger = GC_CLOSURE_NURSERY_THRESHOLD;

  js->young_closures = shrink_ptr_roster(
    js->young_closures, &js->young_closure_cap,
    used > GC_YOUNG_ROSTER_RETAIN_CAP ? used : GC_YOUNG_ROSTER_RETAIN_CAP
  );
}

static void gc_sweep_young_upvalues(ant_t *js) {
  ant_fixed_arena_t *ua = &js->upvalue_arena;
  size_t used = js->young_upvalue_len;
  
  for (size_t i = 0; i < js->young_upvalue_len; i++) {
    struct sv_upvalue *uv = js->young_upvalues[i];
    if (uv->gc_epoch == js->gc.epoch) continue;
    fixed_arena_free_elem(ua, uv);
  }
  
  js->young_upvalue_len = 0;
  
  js->young_upvalues = shrink_ptr_roster(
    js->young_upvalues, &js->young_upvalue_cap,
    used > GC_YOUNG_ROSTER_RETAIN_CAP ? used : GC_YOUNG_ROSTER_RETAIN_CAP
  );
}

#define GC_MARK_STACK_INIT 4096
static void gc_mark_promise_handlers(ant_t *js, ant_promise_state_t *pd, bool untraced_only);

static __attribute__((noinline)) bool gc_mark_stack_grow(ant_t *js) {
  size_t new_cap = js->gc.mark_cap ? js->gc.mark_cap * 2 : GC_MARK_STACK_INIT;
  ant_object_t **ns = realloc(js->gc.mark_stack, new_cap * sizeof(*ns));
  if (!ns) return false;
  
  js->gc.mark_stack = ns;
  js->gc.mark_cap = new_cap;
  
  return true;
}

static inline void gc_mark_stack_push(ant_t *js, ant_object_t *obj) {
  if (__builtin_expect(js->gc.mark_sp >= js->gc.mark_cap, 0) && !gc_mark_stack_grow(js)) return;
  js->gc.mark_stack[js->gc.mark_sp++] = obj;
}

static inline void gc_grey_obj(ant_t *js, ant_object_t *obj) {
  if (obj->mark_epoch == js->gc.obj_epoch || obj->mark_epoch == ANT_GC_DEAD) return;
  if (js->gc.minor && obj->flags.generation == 1) return;
  obj->mark_epoch = js->gc.obj_epoch;
  gc_mark_stack_push(js, obj);
}

bool gc_object_is_dead(ant_t *js, const ant_object_t *obj) {
  if (obj->mark_epoch == ANT_GC_DEAD) return true;
  if (!js->gc.lazy.pending || obj->mark_epoch >= js->gc.lazy.epoch || obj->flags.gc_permanent) return false;

  uint32_t chunk;
  size_t offset;
  if (!fixed_arena_locate(&js->obj_arena, obj, &chunk, &offset)) return false;
  if (chunk > js->gc.lazy.end_chunk || (chunk == js->gc.lazy.end_chunk && offset >= js->gc.lazy.end_off)) return false;
  if (chunk < js->gc.lazy.prompt_cap && js->gc.lazy.prompt[chunk]) return false;

  return chunk > js->gc.lazy.chunk || (chunk == js->gc.lazy.chunk && offset >= js->gc.lazy.off);
}

static inline void gc_grey_conservative(ant_t *js, ant_object_t *obj) {
  if (__builtin_expect(js->gc.lazy.pending, 0) && gc_object_is_dead(js, obj)) return;
  gc_grey_obj(js, obj);
}

static inline void gc_mark_string_exact(ant_t *js, ant_value_t v) {
  if ((vdata(v) & STR_HEAP_TAG_MASK) == STR_HEAP_TAG_FLAT) {
    const ant_flat_string_t *flat = vptr_masked(v, STR_HEAP_TAG_MASK);
    if (
      flat && !js->rope_gc.minor_marking &&
      (js->rope_gc.untrusted_marking || !str_flat_is_permanent(flat))
    ) gc_strings_mark(js, flat);
    return;
  }
  
  if (!js->rope_gc.conservative_marking) gc_mark_str(js, v);
}

static inline void gc_mark_string_conservative(ant_t *js, ant_value_t w) {
  uintptr_t tag = (uintptr_t)(vdata(w) & STR_HEAP_TAG_MASK);
  
  if (tag == STR_HEAP_TAG_FLAT) {
    const void *flat = vptr_masked(w, STR_HEAP_TAG_MASK);
    if (flat && !js->rope_gc.minor_marking) gc_strings_mark(js, flat);
    return;
  }
  
  if (
    (tag == STR_HEAP_TAG_ROPE || tag == STR_HEAP_TAG_BUILDER) && 
    !js->rope_gc.conservative_marking
  ) {
    js->rope_gc.untrusted_marking = true;
    gc_mark_str(js, w);
    js->rope_gc.untrusted_marking = false;
  }
}

static constexpr size_t GC_FUNC_WORKLIST_RETAIN = 1024;
static void gc_func_trace(ant_t *js, sv_func_t *func);

static void gc_func_push(ant_t *js, sv_func_t *func) {
  sv_func_t **stack = vec_grow(
    js->gc.func_stack, &js->gc.func_cap,
    js->gc.func_sp + 1, sizeof(*stack), 256
  );
  
  if (!stack) {
    gc_func_trace(js, func);
    return;
  }
  
  js->gc.func_stack = stack;
  js->gc.func_stack[js->gc.func_sp++] = func;
}

static void gc_code_unit_enqueue(ant_t *js, sv_code_unit_t *unit) {
  if (unit->gc_epoch == js->gc.epoch) return;
  unit->gc_epoch = js->gc.epoch;
  
  if (__builtin_expect(unit->import_handler != 0, 0)) {
    gc_mark_value(js, unit->import_handler);
    gc_mark_value(js, unit->import_referrer);
  }
  
  for (sv_func_t *func = unit->funcs; func; func = func->unit_next) {
    if (func->gc_epoch == js->gc.epoch) continue;
    func->gc_epoch = js->gc.epoch;
    gc_func_push(js, func);
  }
}

static void gc_func_enqueue(ant_t *js, sv_func_t *func) {
  if (!func || func->gc_epoch == js->gc.epoch) return;
  
  if (func->unit && !js->gc.minor) {
    gc_code_unit_enqueue(js, func->unit);
    return;
  }
  
  func->gc_epoch = js->gc.epoch;
  gc_func_push(js, func);
}

static bool gc_fb_reserve(ant_t *js) {
  sv_func_t **funcs = vec_grow(
    js->gc.fb_funcs, &js->gc.fb_cap,
    js->gc.fb_len + 1, sizeof(*funcs), 256
  );
  
  if (!funcs) return false;
  js->gc.fb_funcs = funcs;
  
  return true;
}

static void gc_func_trace_code(ant_t *js, sv_func_t *func) {
  sv_func_sidecar_t *sidecar = (sv_func_sidecar_t *)((uintptr_t)func->type_feedback & ~(uintptr_t)ant_sidecar);
  for (uint32_t i = 0; i < sidecar->code_dep_count; i++) gc_func_enqueue(js, sidecar->code_deps[i]);
  if (sidecar->opt_state) opt_tier_func_trace(js, func);
}

static void gc_func_trace(ant_t *js, sv_func_t *func) {
  if (__builtin_expect(js->gc.func_profile.enabled, 0)) {
    js->gc.func_profile.func_visits++;
    js->gc.func_profile.child_edges += (uint64_t)func->child_func_count;
    js->gc.func_profile.const_slots += (uint64_t)func->gc_const_slot_count;
  }

  for (int i = 0; i < func->child_func_count; i++) 
    gc_func_enqueue(js, func->child_funcs[i]);

  for (uint32_t i = 0; i < func->obj_site_count; i++) {
    if (!func->obj_sites) continue;
    ant_gc_shapes_mark(js, func->obj_sites[i].shared_shape);
    gc_mark_value(js, func->obj_sites[i].literal_template);
  }

  for (uint32_t i = 0; i < func->literal_site_count; i++) {
    gc_mark_value(js, func->literal_sites[i].boilerplate);
    gc_shared_elements_mark(js, func->literal_sites[i].block);
  }

  for (int i = 0; i < func->gc_const_slot_count; i++) {
    uint32_t idx = func->gc_const_slots[i];
    ant_value_t v = func->constants[idx];
    gc_mark_value(js, v);
  }

  if (js->gc.minor) return;
  if ((uintptr_t)func->type_feedback & ant_sidecar) gc_func_trace_code(js, func);
  if (!func->fb_unit_target) return;
  
  if (gc_fb_reserve(js)) {
    js->gc.fb_funcs[js->gc.fb_len++] = func;
    return;
  }

  for (int i = 0; i < func->call_target_fb_count; i++)
    gc_func_enqueue(js, func->call_target_fb[i].target);
}

static void gc_func_clear_dead_targets(ant_t *js, sv_func_t *func) {
  bool unit_target = false;
  for (int i = 0; i < func->call_target_fb_count; i++) {
    sv_func_t *target = func->call_target_fb[i].target;
    if (!target || !target->unit) continue;
    if (sv_code_unit_dying(target->unit, js->gc.epoch)) func->call_target_fb[i].target = NULL;
    else unit_target = true;
  }
  func->fb_unit_target = unit_target;
}

static void gc_clear_dead_call_targets(ant_t *js) {
  for (size_t i = 0; i < js->gc.fb_len; i++)
    gc_func_clear_dead_targets(js, js->gc.fb_funcs[i]);
  js->gc.fb_len = 0;
  sv_code_units_t *u = &js->code_units;
  for (size_t i = 0; i < u->fb_watch_len; i++)
    gc_func_clear_dead_targets(js, u->fb_watch[i]);
}

static void gc_func_worklists_trim(ant_t *js) {
  if (js->gc.func_cap > GC_FUNC_WORKLIST_RETAIN) {
    free(js->gc.func_stack);
    js->gc.func_stack = NULL;
    js->gc.func_cap = 0;
  }
  
  if (js->gc.fb_cap > GC_FUNC_WORKLIST_RETAIN) {
    free(js->gc.fb_funcs);
    js->gc.fb_funcs = NULL;
    js->gc.fb_cap = 0;
  }
}

static void gc_func_drain(ant_t *js) {
  if (js->gc.func_draining) return;
  js->gc.func_draining = true;

  bool prof = __builtin_expect(js->gc.func_profile.enabled, 0);
  uint64_t start_ns = prof ? gc_now_ns() : 0;

  while (js->gc.func_sp) gc_func_trace(js, js->gc.func_stack[--js->gc.func_sp]);
  if (prof) js->gc.func_profile.time_ns += gc_now_ns() - start_ns;
  
  js->gc.func_draining = false;
}

static inline void gc_mark_func(ant_t *js, sv_func_t *func) {
  if (!func || func->gc_epoch == js->gc.epoch) return;
  gc_func_enqueue(js, func);
  gc_func_drain(js);
}

static void gc_mark_code_unit(ant_t *js, sv_code_unit_t *unit) {
  gc_code_unit_enqueue(js, unit);
  gc_func_drain(js);
}

void gc_mark_func_ref(ant_t *js, sv_func_t *func) { gc_mark_func(js, func); }

void gc_mark_upvalue_cells(ant_t *js, sv_upvalue_t *const *cells, uint32_t count) {
  if (!cells) return;
  for (uint32_t i = 0; i < count; i++) {
    sv_upvalue_t *uv = cells[i];
    if (!uv) continue;
    uv->gc_epoch = js->gc.epoch;
    gc_mark_value(js, *uv->location);
  }
}

__attribute__((noinline, cold)) 
static bool gc_closure_defer(ant_t *js, sv_closure_t *c) {
  if (js->gc.deferred_closure_count == js->gc.deferred_closure_cap) {
    size_t cap = js->gc.deferred_closure_cap ? js->gc.deferred_closure_cap * 2 : 256;

    sv_closure_t **grown = realloc(js->gc.deferred_closures, cap * sizeof(*grown));
    if (!grown) return false;

    js->gc.deferred_closures = grown;
    js->gc.deferred_closure_cap = cap;
  }

  js->gc.deferred_closures[js->gc.deferred_closure_count++] = c;
  return true;
}

__attribute__((always_inline)) 
static inline void gc_scan_closure(ant_t *js, sv_closure_t *c) {
  if (js->weak_gc.pending_active) gc_weak_key_marked(js, mkref(kTypeFunction, c));
  if (js->gc.realm_reach && c->func) ant_realm_reach(js, c->func->realm, gc_mark_value);
  
  gc_mark_func(js, c->func);
  if (c->func_obj) gc_mark_value(js, c->func_obj);
  
  gc_mark_value(js, c->module_ctx);
  gc_mark_value(js, c->bound_this);
  gc_mark_value(js, c->super_val);

  if (c->func && c->upvalues) {
    const sv_upval_desc_t *descs = c->func->upval_descs;
    for (int i = 0; i < c->func->upvalue_count; i++) {
      sv_upvalue_t *uv = c->upvalues[i];
      if (descs[i].by_value) gc_mark_value(js, (ant_value_t)(uintptr_t)uv);
      else if (uv) {
        uv->gc_epoch = js->gc.epoch;
        gc_mark_value(js, *uv->location);
      }
    }
  }
  
  if (c->call_flags & SV_CALL_HAS_BOUND_ARGS) if (c->u.bound_argv) 
    for (int i = 0; i < c->bound_argc; i++) gc_mark_value(js, c->u.bound_argv[i]);
}

void gc_mark_closure(ant_t *js, sv_closure_t *c) {
  if (!c) return;
  if (c->gc_epoch == js->gc.epoch) return;
  c->gc_epoch = js->gc.epoch;
  if (__builtin_expect(ant_stack_address() < (uintptr_t)js->cstk.floor, 0) && gc_closure_defer(js, c)) return;
  gc_scan_closure(js, c);
}

static void gc_drain_deferred_closures(ant_t *js) {
  while (js->gc.deferred_closure_count > 0)
    gc_scan_closure(js, js->gc.deferred_closures[--js->gc.deferred_closure_count]);
}

void gc_mark_value(ant_t *js, ant_value_t v) {
  if (!is_tagged(v)) return;
  uint8_t t = vtype_tagged(v);
  if (t == kTypeError && vdata(v) < 2) return;

  if (t == kTypeFunction) {
    gc_mark_closure(js, (sv_closure_t *)vptr(v));
    return;
  }

  if (t == kTypeString) {
    gc_mark_string_exact(js, v);
    return;
  }

  if (t == kTypeBigInt) {
    gc_bigints_mark(js, (const void *)vptr(v));
    return;
  }

  if (t == kTypeSymbol) {
    bool newly_marked = js_symbol_gc_mark(v, js->gc.epoch);
    if (newly_marked && js->weak_gc.pending_active)
      gc_weak_key_marked(js, v);
    return;
  }

  if (!((1u << t) & GC_OBJ_TYPE_MASK)) {
    if (t == kTypeFunctionInfo) gc_mark_func(js, (sv_func_t *)vptr(v));
    else if (t == kTypeBuiltin && js->gc.realm_reach)
      ant_realm_reach(js, ant_cfunc_meta_realm((const ant_cfunc_meta_t *)vptr(v)), gc_mark_value);
    return;
  }
  
  ant_object_t *obj = (ant_object_t *)vptr(v);
  if (!ant_object_holds_offset(js, vdata(v), obj)) return;
  
  gc_grey_obj(js, obj);
}

static constexpr uint32_t GC_VALUE_OTHER_REFS_MASK =
  (1u << kTypeFunction) | (1u << kTypeString) | (1u << kTypeBigInt) |
  (1u << kTypeSymbol) | (1u << kTypeFunctionInfo);

static inline void gc_mark_value_fast(ant_t *js, ant_value_t v) {
  if (!is_tagged(v)) return;
  uint32_t bit = 1u << vtype_tagged(v);
  
  if (bit & GC_OBJ_TYPE_MASK) {
    if (bit == (1u << kTypeError) && vdata(v) < 2) return;
    ant_object_t *obj = (ant_object_t *)vptr(v);
    if (!ant_object_holds_offset(js, vdata(v), obj)) return;
    gc_grey_obj(js, obj);
  } 
  
  else if (bit & GC_VALUE_OTHER_REFS_MASK) gc_mark_value(js, v);
  
  else if (bit == (1u << kTypeBuiltin) && js->gc.realm_reach) gc_mark_value(js, v);
}

static inline void gc_scan_array_elements(ant_t *js, ant_object_t *obj) {
  if (!obj->u.array.data) return;
  uint32_t n = obj->u.array.len < obj->u.array.cap ? obj->u.array.len : obj->u.array.cap;
  gc_card_table_t *cards = js->gc.minor && obj->u.array.cap >= GC_CARD_MIN_CAP
    ? gc_cards_of(obj) : NULL;
  
  if (!cards || cards->all_dirty) {
    for (uint32_t i = 0; i < n; i++) gc_mark_value_fast(js, obj->u.array.data[i]);
    return;
  }
  
  uint32_t ncards = (n + GC_CARD_SLOTS - 1u) >> GC_CARD_SHIFT;
  if (ncards > cards->ncards) ncards = cards->ncards;
  
  for (uint32_t card = 0; card < ncards; card++) {
    if (!gc_card_is_set(cards, card)) continue;
    uint32_t end = (card + 1u) << GC_CARD_SHIFT;
    if (end > n) end = n;
    for (uint32_t i = card << GC_CARD_SHIFT; i < end; i++)
      gc_mark_value_fast(js, obj->u.array.data[i]);
  }
}

static inline bool gc_scan_plain_obj(ant_t *js, ant_object_t *obj) {
  uint8_t type = obj->type_tag;
  ant_shape_t *shape = obj->shape;
  
  if ((type != kTypeObject && type != kTypeArray) || !shape) return false;
  if (obj->extra_slots || obj->native_tag || ant_shape_may_have_gc_refs(shape)) return false;

  ant_gc_shapes_mark(js, shape);
  gc_mark_value_fast(js, ant_object_proto(obj));
  if (type == kTypeObject) gc_mark_value_fast(js, obj->u.data.value);

  uint32_t count = ant_shape_count(shape);
  if (count > obj->prop_count) count = obj->prop_count;
  uint32_t inobj = ant_object_inobj_limit(obj);
  
  for (uint32_t i = 0; i < count && i < inobj; i++) gc_mark_value_fast(js, obj->inobj[i]);
  for (uint32_t i = inobj; i < count; i++) gc_mark_value_fast(js, obj->overflow_prop[i - inobj]);
  if (type == kTypeArray) gc_scan_array_elements(js, obj);
  
  return true;
}

static void gc_scan_obj(ant_t *js, ant_object_t *obj) {
  if (gc_scan_plain_obj(js, obj)) return;
  ant_gc_shapes_mark(js, obj->shape);
  gc_mark_value_fast(js, ant_object_proto(obj));
  
  if (__builtin_expect(!obj->shape && js->desc_registry != NULL, 0)) 
    gc_mark_descriptor_accessors(js, obj, gc_mark_value);

  if (obj->type_tag == kTypeError) {
    gc_mark_value_fast(js, obj->u.exception.value);
    gc_mark_value_fast(js, obj->u.exception.stack);
  }

  else if (obj->type_tag != kTypeArray)
    gc_mark_value_fast(js, obj->u.data.value);

  if (obj->type_tag == kTypeGenerator) {
    coroutine_t *coro = generator_get_coro_for_gc(js_obj_from_ptr(obj));
    if (coro) gc_mark_coroutine(js, coro);
    generator_mark_for_gc(js, js_obj_from_ptr(obj));
  }

  if (obj->type_tag == kTypeMap) {
    collection_table_t *table = js_get_native(js_obj_from_ptr(obj), MAP_NATIVE_TAG);
    if (table) {
    map_entry_t *entries = (map_entry_t *)table->entries;
    for (uint32_t i = 0; i < table->used; i++) if (entries[i].key != COLLECTION_HOLE) {
      gc_mark_value_fast(js, entries[i].key);
      gc_mark_value_fast(js, entries[i].value);
    }}
  } 
  
  else if (obj->type_tag == kTypeSet) {
    collection_table_t *table = js_get_native(js_obj_from_ptr(obj), SET_NATIVE_TAG);
    if (table) {
    set_entry_t *entries = (set_entry_t *)table->entries;
    for (uint32_t i = 0; i < table->used; i++)
      if (entries[i].key != COLLECTION_HOLE) gc_mark_value_fast(js, entries[i].key);
    }
  }

  if (obj->shape) {
  uint32_t count = ant_shape_count(obj->shape);
  for (uint32_t i = 0; i < count && i < obj->prop_count; i++)
    gc_mark_value_fast(js, ant_object_prop_get_unchecked(obj, i));
    
  if (ant_shape_may_have_gc_refs(obj->shape)) for (uint32_t i = 0; i < count; i++) {
    const ant_shape_prop_t *prop = ant_shape_prop_at(obj->shape, i);
    if (prop && prop->type == ANT_SHAPE_KEY_SYMBOL)
      gc_mark_value_fast(js, mkval(kTypeSymbol, prop->key.sym_off));
    if (prop && prop->has_getter) gc_mark_value_fast(js, prop->getter);
    if (prop && prop->has_setter) gc_mark_value_fast(js, prop->setter);
  }}

  uint8_t extra_count = 0;
  ant_extra_slot_t *extra_slots = ant_object_extra_slots(obj, &extra_count);
  
  if (extra_slots) for (uint8_t i = 0; i < extra_count; i++) gc_mark_value_fast(js, extra_slots[i].value);
  if (obj->type_tag == kTypeArray) gc_scan_array_elements(js, obj);

  ant_promise_state_t *pd = ant_object_promise_state(obj);
  if (pd) {
    gc_mark_value_fast(js, pd->value);
    gc_mark_value_fast(js, pd->trigger_parent);
    gc_mark_promise_handlers(js, pd, js->gc.minor && obj->flags.generation == 1);
  }

  ant_proxy_state_t *proxy_state = ant_object_proxy_state(obj);
  if (proxy_state) {
    gc_mark_value_fast(js, proxy_state->target);
    gc_mark_value_fast(js, proxy_state->handler);
  }

  ant_private_table_t *table = ant_object_private_table(obj);
  if (table && table->entries) for (uint32_t i = 0; i < table->cap; i++) {
    ant_private_entry_t *entry = &table->entries[i];
    if (!entry->occupied) continue;
    gc_mark_value_fast(js, entry->token);
    gc_mark_value_fast(js, entry->value);
    gc_mark_value_fast(js, entry->getter);
    gc_mark_value_fast(js, entry->setter);
  }

  if (obj->native_tag != 0 || ant_object_has_sidecar(obj)) {
    ant_value_t value = js_obj_from_ptr(obj);
    sv_eval_env_gc_mark(js, obj);
    if (obj->flags.arguments_object) gc_mark_arguments_cells(js, value);
    gc_mark_error_record(js, value, gc_mark_value);
    gc_mark_host_natives(js, value, gc_mark_value);
  }
}

typedef struct {
  ant_object_t **stack;
  size_t sp, cap;
  const ant_t *js;
  uint32_t other_refs;
  uint8_t epoch;
  bool minor;
} gc_marker_t;

static inline __attribute__((always_inline)) void gc_marker_load(ant_t *js, gc_marker_t *m) {
  m->stack = js->gc.mark_stack;
  m->sp = js->gc.mark_sp;
  m->cap = js->gc.mark_cap;
}

static __attribute__((noinline)) bool gc_marker_grow(ant_t *js, size_t sp) {
  js->gc.mark_sp = sp;
  return gc_mark_stack_grow(js);
}

static inline __attribute__((always_inline)) void gc_marker_value(ant_t *js, gc_marker_t *m, ant_value_t v) {
  if (!is_tagged(v)) return;
  uint32_t bit = 1u << vtype_tagged(v);

  if (__builtin_expect((bit & GC_OBJ_TYPE_MASK) != 0, 1)) {
    if (bit == (1u << kTypeError) && vdata(v) < 2) return;
    ant_object_t *obj = (ant_object_t *)vptr(v);
    if (!ant_object_holds_offset(m->js, vdata(v), obj)) return;

    uint8_t epoch = obj->mark_epoch;
    if (epoch == m->epoch || epoch == ANT_GC_DEAD) return;
    if (m->minor && obj->flags.generation == 1) return;
    obj->mark_epoch = m->epoch;

    if (__builtin_expect(m->sp >= m->cap, 0)) {
      if (!gc_marker_grow(js, m->sp)) return;
      gc_marker_load(js, m);
    }

    m->stack[m->sp++] = obj;
    return;
  }

  if (bit & m->other_refs) {
    js->gc.mark_sp = m->sp;
    gc_mark_value(js, v);
    gc_marker_load(js, m);
  }
}

static inline __attribute__((always_inline)) bool gc_marker_scan_plain(ant_t *js, gc_marker_t *m, ant_object_t *obj) {
  uint8_t type = obj->type_tag;
  ant_shape_t *shape = obj->shape;

  if ((type != kTypeObject && type != kTypeArray) || !shape) return false;
  if (obj->extra_slots || obj->native_tag || ant_shape_may_have_gc_refs(shape)) return false;
  if (type == kTypeArray && m->minor && obj->u.array.cap >= GC_CARD_MIN_CAP) return false;

  ant_gc_shapes_mark(js, shape);
  gc_marker_value(js, m, ant_object_proto(obj));
  if (type == kTypeObject) gc_marker_value(js, m, obj->u.data.value);

  uint32_t count = ant_shape_count(shape);
  if (count > obj->prop_count) count = obj->prop_count;
  uint32_t inobj = ant_object_inobj_limit(obj);
  uint32_t direct = count < inobj ? count : inobj;

  for (uint32_t i = count; i > inobj; i--) gc_marker_value(js, m, obj->overflow_prop[i - 1 - inobj]);
  for (uint32_t i = direct; i > 0; i--) gc_marker_value(js, m, obj->inobj[i - 1]);

  if (type == kTypeArray && obj->u.array.data) {
    ant_value_t *data = obj->u.array.data;
    uint32_t n = obj->u.array.len < obj->u.array.cap ? obj->u.array.len : obj->u.array.cap;
    for (uint32_t i = n; i > 0; i--) gc_marker_value(js, m, data[i - 1]);
  }

  return true;
}

static constexpr size_t GC_PARALLEL_MIN_LIVE = 65536;
static constexpr size_t GC_PARALLEL_MIN_ROUND = 256;

static void gc_drain_mark_stack(ant_t *js) {
  gc_marker_t m = {
    .js = js,
    .other_refs = GC_VALUE_OTHER_REFS_MASK | (js->gc.realm_reach ? 1u << kTypeBuiltin : 0),
    .epoch = js->gc.obj_epoch,
    .minor = js->gc.minor,
  };

  if (js->gc.parallel_mark && js->gc.mark_sp && gc_parallel_drain(js, m.other_refs, gc_scan_obj))
    while (js->gc.mark_sp >= GC_PARALLEL_MIN_ROUND && gc_parallel_drain(js, m.other_refs, gc_scan_obj));

  gc_major_tally_t tally = {0};
  for (;;) {
    gc_marker_load(js, &m);
    while (m.sp > 0) {
      ant_object_t *obj = m.stack[--m.sp];
      if (!m.minor) gc_major_note_marked(obj, &tally);
      if (gc_marker_scan_plain(js, &m, obj)) continue;
      js->gc.mark_sp = m.sp;
      gc_scan_obj(js, obj);
      gc_marker_load(js, &m);
    }

    js->gc.mark_sp = 0;
    if (__builtin_expect(js->gc.deferred_closure_count == 0, 1)) break;
    gc_drain_deferred_closures(js);
  }
  
  gc_major_tally_add(&js->gc.marked, &tally);
}

static bool gc_weak_key_alive(ant_t *js, ant_value_t key) {
  uint8_t type = vtype(key);
  if (type == kTypeBuiltin) return true;

  if (type == kTypeFunction) {
    sv_closure_t *closure = js_func_closure(key);
    if (!closure || !fixed_arena_contains(&js->closure_arena, closure))
      return false;
    return (js->gc.minor && closure->generation == 1) ||
      closure->gc_epoch == js->gc.epoch;
  }
  
  if (type == kTypeSymbol) {
    if (js->gc.minor) return true;
    return js_symbol_gc_is_permanent(key) ||
      js_symbol_gc_is_marked(key, js->gc.epoch);
  }
  
  if (((1u << type) & GC_OBJ_TYPE_MASK) == 0) return false;
  ant_object_t *obj = js_obj_ptr(key);
  if (!obj || !ant_object_arena_contains(js, obj) ||
      obj->mark_epoch == ANT_GC_DEAD) return false;
  
  return (js->gc.minor && obj->flags.generation == 1) ||
    obj->mark_epoch == js->gc.obj_epoch || obj->flags.gc_permanent;
}

bool gc_value_is_weak(ant_value_t value) {
  if (!is_tagged(value)) return false;
  uint8_t type = vtype_tagged(value);
  if (type == kTypeError && vdata(value) < 2) return false;
  return type == kTypeFunction || type == kTypeSymbol || ((1u << type) & GC_OBJ_TYPE_MASK) != 0;
}

bool gc_value_is_marked(ant_t *js, ant_value_t value) {
  return !gc_value_is_weak(value) || gc_weak_key_alive(js, value);
}

bool gc_upvalue_is_live(ant_t *js, const sv_upvalue_t *uv) {
  if (!js->gc_running) return true;
  return js->gc.minor ? uv->gc_epoch != 0 : uv->gc_epoch == js->gc.epoch;
}

static bool gc_weak_collection_live(ant_t *js, const ant_object_t *obj) {
  return obj && ((js->gc.minor && obj->flags.generation == 1) ||
    obj->mark_epoch == js->gc.obj_epoch || obj->flags.gc_permanent);
}

static ant_value_t gc_weak_key_from_marked_object(ant_object_t *obj) {
switch (obj->type_tag) {
  case kTypeArray:
  case kTypePromise:
  case kTypeGenerator: return mkref(obj->type_tag, obj);
  default: return js_obj_from_ptr(obj);
}}

static void gc_drain_mark_stack_weak(ant_t *js) {
  do {
    while (js->gc.mark_sp > 0) {
      ant_object_t *obj = js->gc.mark_stack[--js->gc.mark_sp];
      if (!js->gc.minor) gc_major_note_marked(obj, &js->gc.marked);
      gc_weak_key_marked(js, gc_weak_key_from_marked_object(obj));
      gc_weak_collection_marked(js, obj);
      gc_scan_obj(js, obj);
    }
    gc_drain_deferred_closures(js);
  } while (js->gc.mark_sp > 0);
}

static void gc_scan_frame_span(
  ant_t *js, ant_value_t *slots, int slot_count,
  sv_frame_t *frames, int frame_count, sv_upvalue_t *open_upvalues,
  sv_handler_t *handlers, int handler_count
) {
  for (int i = 0; i < slot_count; i++)
    gc_mark_value(js, slots[i]);

  for (int i = 0; i < handler_count; i++)
    if (handlers[i].kind == SV_HANDLER_FINALLY)
      gc_mark_value(js, handlers[i].completion.value);

  for (int f = 0; f < frame_count; f++) {
    sv_frame_t *frame = &frames[f];
    gc_mark_func(js, frame->func);
    gc_mark_value(js, frame->callee);
    gc_mark_value(js, frame->this_val);
    gc_mark_value(js, frame->new_target);
    gc_mark_value(js, frame->super_val);
    gc_mark_value(js, frame->completion.value);
    gc_mark_value(js, frame->arguments_obj);
    gc_mark_value(js, frame->eval_env);
  }

  for (sv_upvalue_t *uv = open_upvalues; uv; uv = uv->next) {
    uv->gc_epoch = js->gc.epoch;
    if (uv->location == &uv->closed) gc_mark_value(js, uv->closed);
  }

  for (int f = 0; f < frame_count; f++) {
  sv_frame_t *frame = &frames[f];
  if (!frame->upvalues) continue;
  for (int j = 0; j < frame->upvalue_count; j++) {
    if (frame->func && frame->func->upval_descs[j].by_value) {
      gc_mark_value(js, (ant_value_t)(uintptr_t)frame->upvalues[j]);
      continue;
    }
    sv_upvalue_t *uv = frame->upvalues[j];
    if (!uv) continue;
    uv->gc_epoch = js->gc.epoch;
    if (uv->location == &uv->closed) gc_mark_value(js, uv->closed);
  }}
}

static inline bool gc_osr_host_locals_dead(const sv_jit_osr_mark_t *mark) {
  return mark->entry && mark->frame && mark->frame->func && !mark->borrowed && !mark->resumed;
}

static void gc_scan_vm_stack(ant_t *js, sv_vm_t *vm) {
  if (!vm) return;
  
  for (
    sv_native_frame_t *frame = vm->native_frame; 
    frame; frame = frame->caller) gc_mark_value(js, frame->new_target);
  
  ant_value_t *live_end = vm->stack + vm->sp;
  for (const sv_jit_osr_mark_t *mark = vm->jit.osr_marks; mark; mark = mark->prev) {
    if (!gc_osr_host_locals_dead(mark)) continue;
    
    ant_value_t *dead = mark->frame->lp;
    ant_value_t *dead_end = dead + mark->frame->func->max_locals;
    if (dead < vm->stack || dead_end > live_end) continue;
    
    for (ant_value_t *slot = dead_end; slot < live_end; slot++) gc_mark_value(js, *slot);
    for (sv_upvalue_t *uv = vm->open_upvalues; uv; uv = uv->next)
      if (uv->location >= dead && uv->location < dead_end) gc_mark_value(js, *uv->location);
    live_end = dead;
  }
  
  gc_scan_frame_span(
    js, vm->stack, (int)(live_end - vm->stack), vm->frames, vm->fp + 1, 
    vm->open_upvalues, vm->handler_stack, vm->handler_depth);
}

static void gc_scan_activation(ant_t *js, sv_activation_t *act) {
  if (!act || act->frame_count <= 0) return;
  gc_scan_frame_span(
    js, act->slots, act->stack_count, act->frames, act->frame_count,
    act->open_upvalues, act->handlers, act->handler_count);
}

#if UINTPTR_MAX <= UINT32_MAX
static void gc_scan_high_word(ant_t *js, uintptr_t word) {
  if (!ant_cage_contains((const void *)word)) return;

  ant_object_t *raw_obj = (ant_object_t *)word;
  if (ant_object_arena_contains(js, raw_obj)) gc_grey_conservative(js, raw_obj);

  sv_closure_t *raw_closure = (sv_closure_t *)word;
  if (fixed_arena_contains(&js->closure_arena, raw_closure) && !GC_VERIFY_CLOSURE_QUARANTINED(raw_closure))
    gc_mark_closure(js, raw_closure);

  sv_upvalue_t *raw_uv = (sv_upvalue_t *)word;
  if (!fixed_arena_contains(&js->upvalue_arena, raw_uv)) return;

  size_t uv_budget = fixed_arena_extent(&js->upvalue_arena) / js->upvalue_arena.elem_size + 1;
  do {
    if (raw_uv->gc_epoch != js->gc.epoch) {
      raw_uv->gc_epoch = js->gc.epoch;
      if (raw_uv->location == &raw_uv->closed) gc_mark_value(js, raw_uv->closed);
    }
    raw_uv = raw_uv->next;
  } while (--uv_budget && fixed_arena_contains(&js->upvalue_arena, raw_uv));
}
#endif

static void gc_scan_range(ant_t *js, uintptr_t lo, uintptr_t hi) {
  for (uintptr_t addr = lo; addr < hi; addr += sizeof(uint64_t)) {
    if (!gc_stack_word_readable(addr)) continue;
    
    uint64_t w;
    memcpy(&w, (void *)addr, sizeof(w));
  
    #if UINTPTR_MAX <= UINT32_MAX
    gc_scan_high_word(js, (uintptr_t)(w >> 32));
    #endif
  
    bool in_cage = ant_cage_contains((const void *)(uintptr_t)w);
    ant_object_t *raw_obj = (ant_object_t *)(uintptr_t)w;
    
    if (in_cage && ant_object_arena_contains(js, raw_obj)) gc_grey_conservative(js, raw_obj);
    sv_closure_t *raw_closure = (sv_closure_t *)(uintptr_t)w;
    
    if (
      in_cage && fixed_arena_contains(&js->closure_arena, raw_closure) && 
      !GC_VERIFY_CLOSURE_QUARANTINED(raw_closure)
    ) gc_mark_closure(js, raw_closure);

    sv_upvalue_t *raw_uv = (sv_upvalue_t *)(uintptr_t)w;
    if (in_cage && fixed_arena_contains(&js->upvalue_arena, raw_uv)) {
      size_t uv_budget = fixed_arena_extent(&js->upvalue_arena) / js->upvalue_arena.elem_size + 1;
      do {
        if (raw_uv->gc_epoch != js->gc.epoch) {
          raw_uv->gc_epoch = js->gc.epoch;
          if (raw_uv->location == &raw_uv->closed) gc_mark_value(js, raw_uv->closed);
        }
        raw_uv = raw_uv->next;
      } while (--uv_budget && fixed_arena_contains(&js->upvalue_arena, raw_uv));
    }

    if (!is_tagged(w)) continue;
    uint8_t type = vtype_tagged(w);
    
    if ((1u << type) & GC_OBJ_TYPE_MASK) {
      ant_object_t *obj = (ant_object_t *)vptr(w);
      if (ant_object_arena_contains(js, obj)) gc_grey_conservative(js, obj);
    }
    
    if (type == kTypeFunction) {
      sv_closure_t *c = (sv_closure_t *)vptr(w);
      if (c && fixed_arena_contains(&js->closure_arena, c) && !GC_VERIFY_CLOSURE_QUARANTINED(c)) gc_mark_closure(js, c);
    }
    
    if (type == kTypeString) gc_mark_string_conservative(js, w);
    if (type == kTypeBigInt) gc_bigints_mark(js, (const void *)vptr(w));
  }
}

void gc_mark_conservative_range(ant_t *js, const void *ptr, size_t size) {
  if (!js || !ptr || size < sizeof(uint64_t)) return;
  size_t bytes = size & ~(sizeof(uint64_t) - 1u);
  uintptr_t lo = (uintptr_t)ptr;
  if (lo > UINTPTR_MAX - bytes) return;
  gc_scan_range(js, lo, lo + bytes);
}

#if (defined(__aarch64__) || defined(__x86_64__)) && !defined(_WIN32) && !defined(ANT_WASM_EMBED)
#define GC_SCAN_SEGMENTED 1
#else
#define GC_SCAN_SEGMENTED 0
#endif

#if GC_SCAN_SEGMENTED
typedef struct {
  uintptr_t fp;
  uintptr_t lo, hi;
} gc_stub_walk_t;

static bool gc_next_interp_stub_save(ant_t *js, gc_stub_walk_t *w, uintptr_t *save_lo, uintptr_t *save_hi) {
#if ANT_JIT_ENTER_STUB
  const uintptr_t last = w->hi - 2 * sizeof(uintptr_t);
  while (w->fp >= w->lo && w->fp <= last && (w->fp & 7) == 0) {
    uintptr_t fp = w->fp;
    uintptr_t next = ((const uintptr_t *)fp)[0];
    if (next <= fp) break;
    w->fp = next;

    if (!ant_jit_entered_clean(((const uintptr_t *)fp)[1])) continue;
    if (next > last || (next & 7)) break;

    uintptr_t lo = next + ANT_JIT_ENTER_SAVED_LO;
    uintptr_t hi = next + ANT_JIT_ENTER_SAVED_HI;
    if (lo < w->lo || hi > w->hi) continue;

    uintptr_t caller_fp = ((const uintptr_t *)next)[0];
    for (gc_vm_seg_t *seg = js->vm_segs; seg; seg = seg->prev) if (seg->fp == caller_fp) {
      *save_lo = lo;
      *save_hi = hi;
      return true;
    }
  }
  w->fp = 0;
#else
  (void)js; (void)w; (void)save_lo; (void)save_hi;
#endif
  return false;
}

__attribute__((always_inline))
static inline void gc_walk_segmented(ant_t *js, uintptr_t lo, uintptr_t hi, gc_stack_range_fn fn, void *ctx) {
  gc_stub_walk_t walk = { 
    .fp = (uintptr_t)__builtin_frame_address(0), 
    .lo = lo, .hi = hi 
  };
  
  uintptr_t save_lo = 0, save_hi = 0;
  bool have_save = gc_next_interp_stub_save(js, &walk, &save_lo, &save_hi);

  uintptr_t cur = lo;
  gc_vm_seg_t *seg = js->vm_segs;
  gc_uv_seg_t *useg = js->uv_segs;
  
  for (;;) {
    while (seg && (seg->lo < cur || seg->hi > hi || seg->lo >= seg->hi)) seg = seg->prev;
    while (useg && (useg->lo < cur || useg->hi > hi || useg->lo >= useg->hi)) useg = useg->prev;
    while (have_save && save_lo < cur) have_save = gc_next_interp_stub_save(js, &walk, &save_lo, &save_hi);

    uintptr_t skip_lo = UINTPTR_MAX, skip_hi = 0;
    int from = 0;
    
    if (seg) { 
      skip_lo = seg->lo;
      skip_hi = seg->hi;
      from = 1;
    }
    
    if (useg && useg->lo < skip_lo) { 
      skip_lo = useg->lo;
      skip_hi = useg->hi;
      from = 2;
    }
    
    if (have_save && save_lo < skip_lo) {
      skip_lo = save_lo;
      skip_hi = save_hi;
      from = 3;
    }
    
    if (!from) break;
    if (from == 1) seg = seg->prev;
    else if (from == 2) useg = useg->prev;
    else have_save = gc_next_interp_stub_save(js, &walk, &save_lo, &save_hi);

    if (cur < skip_lo) fn(js, ctx, cur, skip_lo);
    cur = skip_hi;
  }
  
  if (cur < hi) fn(js, ctx, cur, hi);
}
#endif

static void gc_scan_live_range(ant_t *js, void *ctx, uintptr_t lo, uintptr_t hi) {
  gc_scan_range(js, lo, hi);
}

__attribute__((always_inline))
static inline void gc_walk_current_stack(ant_t *js, gc_stack_range_fn fn, void *ctx) {
  uintptr_t lo, hi;
  if (!gc_get_stack_bounds((uintptr_t)js->cstk.base, gc_native_sp(), &lo, &hi)) return;
#if GC_SCAN_SEGMENTED
  if (js->vm_segs || js->uv_segs) {
    gc_walk_segmented(js, lo, hi, fn, ctx);
    return;
  }
#endif
  fn(js, ctx, lo, hi);
}

static constexpr size_t GC_DEAD_STACK_SCRUB_WORDS = 2048;

__attribute__((noinline))
void gc_scrub_dead_stack(void) {
#if defined(__aarch64__) || defined(__x86_64__)
  uint64_t words[GC_DEAD_STACK_SCRUB_WORDS];
  memset(words, 0, sizeof(words));
  __asm__ volatile("" : : "r"(words) : "memory");
#else
  volatile uint64_t words[GC_DEAD_STACK_SCRUB_WORDS];
  for (size_t i = 0; i < GC_DEAD_STACK_SCRUB_WORDS; i++) words[i] = 0;
#endif
}

static constexpr size_t GC_STACK_SCRUB_MARGIN = 512;

__attribute__((noinline))
void gc_scrub_stack_to(uintptr_t low) {
  uintptr_t here = ant_stack_address();
  size_t bytes = (here > low ? here - low : 0) + GC_STACK_SCRUB_MARGIN;
  uint8_t *words = __builtin_alloca(bytes);
  memset(words, 0, bytes);
  __asm__ volatile("" : : "r"(words) : "memory");
}

__attribute__((noinline))
void gc_stack_live_ranges(ant_t *js, gc_stack_range_fn fn, void *ctx) {
  gc_walk_current_stack(js, fn, ctx);
}

__attribute__((noinline))
static void gc_scan_current_stack(ant_t *js) {
#ifndef ANT_WASM_EMBED
  jmp_buf jb;
  if (setjmp(jb) != 0) return;
#endif
  gc_walk_current_stack(js, gc_scan_live_range, NULL);
}

void gc_mark_coroutine(ant_t *js, coroutine_t *c) {
  if (!c || c->gc_epoch == js->gc.epoch) return;
  c->gc_epoch = js->gc.epoch;
  
  gc_scan_activation(js, c->act);
  gc_mark_value(js, c->this_val);
  gc_mark_value(js, c->async_func);
  gc_mark_value(js, c->async_promise);
  gc_mark_value(js, c->awaited_promise);
  if (vtype(c->async_context) == kTypeArray) gc_mark_value(js, c->async_context);
  gc_mark_value(js, c->owner_gen);
  gc_mark_value(js, c->super_val);
  gc_mark_value(js, c->new_target);
  
  if (c->module_eval_ctx) {
    gc_mark_value(js, c->module_eval_ctx->module_ns);
    gc_mark_value(js, c->module_eval_ctx->module_ctx);
    gc_mark_value(js, c->module_eval_ctx->prev_import_meta_prop);
  }
  
  if (c->args) for (int i = 0; i < c->nargs; i++) gc_mark_value(js, c->args[i]);
}

void gc_remember_coroutine(ant_t *js, coroutine_t *coro) {
  if (!coro || coro->remember_index != 0) return;
  
  if (js->remembered_coroutine_len >= js->remembered_coroutine_cap) {
    size_t new_cap = js->remembered_coroutine_cap ? js->remembered_coroutine_cap * 2 : 64;
    coroutine_t **entries = realloc(js->remembered_coroutines, new_cap * sizeof(*entries));
    if (!entries) { js->gc_remember_overflow = true; return; }
    js->remembered_coroutines = entries;
    js->remembered_coroutine_cap = new_cap;
  }
  
  coro->remember_index = (uint32_t)js->remembered_coroutine_len + 1;
  js->remembered_coroutines[js->remembered_coroutine_len++] = coro;
}

void gc_forget_coroutine(ant_t *js, coroutine_t *coro) {
  if (!coro || coro->remember_index == 0) return;
  
  size_t i = coro->remember_index - 1, last = js->remembered_coroutine_len - 1;
  if (i != last) {
    js->remembered_coroutines[i] = js->remembered_coroutines[last];
    js->remembered_coroutines[i]->remember_index = (uint32_t)i + 1;
  }
  
  js->remembered_coroutine_len = last;
  coro->remember_index = 0;
}

static void gc_mark_remembered_coroutines(ant_t *js) {
  for (size_t i = 0; i < js->remembered_coroutine_len; i++)
    gc_mark_coroutine(js, js->remembered_coroutines[i]);
}

static void gc_clear_remembered_coroutines(ant_t *js) {
  for (size_t i = 0; i < js->remembered_coroutine_len; i++)
    js->remembered_coroutines[i]->remember_index = 0;
  js->remembered_coroutine_len = 0;

  js->remembered_coroutines = shrink_ptr_roster(
    js->remembered_coroutines, &js->remembered_coroutine_cap,
    GC_REMEMBERED_ROSTER_RETAIN_CAP
  );
}

static inline void gc_mark_promise_handler(ant_t *js, const promise_handler_t *h) {
  if (!h) return;
  
  gc_mark_value(js, h->onFulfilled);
  gc_mark_value(js, h->onRejected);
  gc_mark_value(js, h->nextPromise);
  if (vtype(h->async_context) == kTypeArray) gc_mark_value(js, h->async_context);
  
  coroutine_t *waiter = promise_handler_waiter(h);
  if (waiter) gc_mark_coroutine(js, waiter);
}

static inline void gc_mark_promise_handlers(ant_t *js, ant_promise_state_t *pd, bool untraced_only) {
  if (!pd) return;

  if (pd->has_inline_handler) {
    gc_mark_promise_handler(js, &pd->inline_handler);
    return;
  }

  if (!pd->handlers) return;
  uint32_t *traced = ant_promise_handlers_traced(pd->handlers);
  uint32_t len = utarray_len(pd->handlers);
  
  for (uint32_t i = untraced_only ? *traced : 0; i < len; i++)
    gc_mark_promise_handler(js, (promise_handler_t *)utarray_eltptr(pd->handlers, i));
  *traced = len;
}

static void gc_mark_code_unit_root(ant_t *js, sv_code_unit_t *unit) {
  if (unit->compiling) {
    for (uint32_t i = 0; i < unit->compile_root_count; i++)
      gc_mark_value(js, unit->compile_roots[i]);
    return;
  }
  if (!js->gc.minor) gc_mark_code_unit(js, unit);
}

static void gc_mark_code_units(ant_t *js) {
  sv_code_units_t *u = &js->code_units;

  for (sv_code_unit_t *unit = u->pinned; unit; unit = unit->pinned_next)
    gc_mark_code_unit_root(js, unit);

  for (size_t i = 0; i < u->young_len; i++) gc_mark_value(js, u->young_values[i]);
  if (js->gc.minor) return;
  
  for (size_t i = 0; i < u->code_root_len; i++) gc_mark_func(js, u->code_roots[i]);
  sv_jit_gc_mark_roots(js);
}

static void gc_mark_permanent_roots(ant_t *js) {
  size_t start = js->gc.minor ? js->permanent_root_traced : 0;
  for (size_t i = start; i < js->permanent_root_len; i++)
    gc_grey_obj(js, js->permanent_roots[i]);
}

static void gc_grey_pending_promises(ant_t *js, ant_object_t *head) {
  for (ant_object_t *obj = head; obj;) {
    ant_promise_state_t *pd = gc_promise_state_unchecked(obj);
    if (!pd->gc_pending_weak) gc_grey_obj(js, obj);
    obj = pd->gc_pending_next;
  }
}

static void gc_mark_roots(ant_t *js) {
  js->eval_closure_env = Ant_Value_Undefined;
  js->eval_closure_root = Ant_Value_Undefined;
  js->eval_leaf_env = Ant_Value_Undefined;
  gc_scan_vm_stack(js, js->vm);

  for (coroutine_t *c = js->active_async_coro; c; c = c->active_parent) 
    gc_mark_coroutine(js, c);

  gc_mark_value(js, js->global);
  gc_mark_value(js, js->global_this);
  gc_mark_value(js, js->global_sandbox);
  gc_mark_value(js, js->async_context);
  gc_mark_value(js, js->async_root);
  gc_mark_value(js, js->uncaught_context);
  ant_realm_mark(js, gc_mark_value);

  for (uint32_t i = 0; i < js->global_lexical_count; i++)
    gc_mark_value(js, js->global_lexicals[i].value);

  gc_mark_value(js, js->Ant);
  gc_mark_value(js, js->primordials);

  for (size_t i = 0; i < ANT_PRIMORDIAL_COUNT; i++)
    gc_mark_value(js, js->primordial_values[i]);
    
  for (int i = 0; i < ANT_MATH_INTRINSIC_COUNT; i++) 
    gc_mark_value(js, js->sym.math_fns[i]);

  gc_mark_value(js, js->modules.cjs.cache);
  gc_mark_value(js, js->modules.cjs.parent);
  gc_mark_value(js, js->modules.cjs.main);
  gc_mark_value(js, js->modules.cjs.constructor);
  gc_mark_value(js, js->modules.entry);
  
  for (uint32_t i = 0; i < CJS_BUILTIN_CACHE_SIZE; i++) {
    gc_mark_value(js, js->modules.cjs.builtins[i].specifier);
    gc_mark_value(js, js->modules.cjs.builtins[i].exports);
  }
  
  gc_mark_value(js, js->modules.hooks);
  for (ant_stringify_ctx_t *ctx = js->stringify; ctx; ctx = ctx->next) gc_mark_value(js, ctx->results);
  gc_mark_value(js, js->modules.import_meta);
  
  gc_mark_value(js, js->sym.object_proto);
  gc_mark_value(js, js->sym.array_proto);
  gc_mark_value(js, js->sym.function_proto);
  gc_mark_value(js, js->sym.string_proto);
  gc_mark_value(js, js->sym.number_proto);
  gc_mark_value(js, js->sym.boolean_proto);
  gc_mark_value(js, js->sym.promise_ctor);
  gc_mark_value(js, js->sym.promise_proto);
  gc_mark_value(js, js->sym.promise_resolve);
  gc_mark_value(js, js->sym.promise_then);
  gc_mark_value(js, js->sym.bigint_proto);
  gc_mark_value(js, js->sym.symbol_proto);
  gc_mark_value(js, js->sym.array_values_fn);
  gc_mark_value(js, js->sym.array_push_fn);
  gc_mark_value(js, js->sym.array_ctor);
  gc_mark_value(js, js->sym.array_iterator_next);
  gc_mark_value(js, js->sym.string_ctor);
  gc_mark_value(js, js->sym.number_to_string_fn);
  gc_mark_value(js, js->sym.iterator_proto);
  gc_mark_value(js, js->sym.array_iterator_proto);
  gc_mark_value(js, js->sym.string_iterator_proto);
  gc_mark_value(js, js->sym.generator_proto);
  gc_mark_value(js, js->sym.async_generator_proto);
  gc_mark_value(js, js->sym.async_iterator_proto);
  
  gc_mark_value(js, js->exception);
  gc_mark_value(js, js->exception_oom);
  gc_mark_value(js, js->length_str);

  for (ant_module_t *ctx = js->modules.module_stack; ctx; ctx = ctx->prev) {
    gc_mark_value(js, ctx->module_ns);
    gc_mark_value(js, ctx->module_ctx);
    gc_mark_value(js, ctx->prev_import_meta_prop);
  }

  for (size_t i = js->gc.minor ? js->pending_rejections.traced : 0; i < js->pending_rejections.len; i++)
    gc_mark_value(js, js->pending_rejections.items[i]);
  js->pending_rejections.traced = js->pending_rejections.len;

  for (uint32_t i = 0; i < ANT_FOR_IN_CACHE_SIZE; i++)
    if (js->runtime_cache.for_in[i].shape) gc_mark_value(js, js->runtime_cache.for_in[i].keys);

  if (js->cfunc_promoted.entries) for (uint32_t i = 0; i <= js->cfunc_promoted.mask; i++)
    if (js->cfunc_promoted.entries[i].key_a) gc_mark_value(js, js->cfunc_promoted.entries[i].value);

  gc_weak_mark_kept_alive(js, gc_mark_value);
  gc_visit_roots(js, gc_mark_value);
  gc_mark_permanent_roots(js);
  gc_mark_code_units(js);
  gc_mark_microtasks(js, gc_mark_value);
  gc_mark_host_modules(js, gc_mark_value);
  #define GC_CORE_MARK(name) gc_mark_##name(js, gc_mark_value);
  #include "gc/module_hooks.h"

  gc_grey_pending_promises(js, js->pending_promises_young);
  if (!js->gc.minor) gc_grey_pending_promises(js, js->pending_promises_old);

  gc_scan_current_stack(js);
  if (js->gc.minor) goto drain;

  uint8_t epoch = js->gc.obj_epoch;
  for (ant_object_t *obj = js->permanent_objects; obj; obj = obj->next) {
    if (obj->mark_epoch == epoch) goto scan;
    obj->mark_epoch = epoch;
    gc_major_note_marked(obj, &js->gc.marked);
  scan:
    gc_scan_obj(js, obj);
  }

drain:
  gc_drain_mark_stack(js);
}

#define GC_FREE_SLOW_TYPE_MASK                  \
  ((1u << kTypeMap)    | (1u << kTypeSet)     | \
  (1u << kTypeWeakMap) | (1u << kTypeWeakSet) | \
  (1u << kTypePromise))

static constexpr uint32_t GC_ARRAY_STORAGE_MAX_CAP = 32;
static constexpr uint8_t GC_ARRAY_STORAGE_SIZES[] = {2, 3, 4, 6, 8, 12, 16, 24, 32};

static_assert(sizeof GC_ARRAY_STORAGE_SIZES == GC_ARRAY_STORAGE_CLASSES, "one size per cache class");
static_assert(GC_ARRAY_STORAGE_SIZES[GC_ARRAY_STORAGE_CLASSES - 1] == GC_ARRAY_STORAGE_MAX_CAP, "largest class");

static constexpr uint8_t GC_ARRAY_STORAGE_FIT_CLASS[GC_ARRAY_STORAGE_MAX_CAP + 1] = {
  0, 0, 0, 1, 2, 3, 3, 4, 4, 5, 5, 5, 5, 6, 6, 6, 6,
  7, 7, 7, 7, 7, 7, 7, 7, 8, 8, 8, 8, 8, 8, 8, 8,
};

static inline int gc_array_storage_class(uint32_t cap) {
  if (cap > GC_ARRAY_STORAGE_MAX_CAP) return -1;
  int cls = GC_ARRAY_STORAGE_FIT_CLASS[cap];
  return GC_ARRAY_STORAGE_SIZES[cls] == cap ? cls : -1;
}

int gc_array_storage_fit_class(uint32_t cap) {
  return cap <= GC_ARRAY_STORAGE_MAX_CAP ? GC_ARRAY_STORAGE_FIT_CLASS[cap] : -1;
}

uint32_t gc_array_storage_fit(uint32_t cap) {
  return cap <= GC_ARRAY_STORAGE_MAX_CAP ? GC_ARRAY_STORAGE_SIZES[GC_ARRAY_STORAGE_FIT_CLASS[cap]] : cap;
}

static inline size_t gc_array_storage_bytes(uint32_t cap) {
  return sizeof(ant_value_t) * (size_t)cap;
}

static inline ant_value_t *gc_array_storage_pop(gc_array_storage_cache_t *cache, int cls) {
  ant_value_t *buf = cache->head[cls];
  cache->head[cls] = (ant_value_t *)(uintptr_t)buf[0];
  cache->count[cls]--;
  return buf;
}

ant_value_t *gc_array_storage_alloc(ant_t *js, uint32_t cap) {
  gc_array_storage_cache_t *cache = &js->array_storage;
  size_t bytes = gc_array_storage_bytes(cap);
  
  int cls = gc_array_storage_class(cap);
  ant_value_t *data;
  
  if (cls >= 0) cache->demand[cls]++;
  if (cls >= 0 && cache->head[cls]) data = gc_array_storage_pop(cache, cls);
  else data = malloc(bytes);
  
  if (!data) return NULL;
  js->alloc_bytes.arrays += bytes;
  
  return data;
}

void gc_array_storage_release(ant_t *js, ant_value_t *data, uint32_t cap) {
  gc_array_storage_cache_t *cache = &js->array_storage;
  size_t bytes = gc_array_storage_bytes(cap);
  
  Ant_Assert(js->alloc_bytes.arrays >= bytes, "array storage released more bytes than were allocated");
  js->alloc_bytes.arrays -= bytes;
  
  int cls = gc_array_storage_class(cap);
  if (cls < 0) {
    free(data);
    return;
  }
  
  data[0] = (ant_value_t)(uintptr_t)cache->head[cls];
  cache->head[cls] = data;
  cache->count[cls]++;
}

ant_value_t *gc_array_storage_grow(ant_t *js, ant_value_t *data, uint32_t old_cap, uint32_t new_cap) {
  ant_value_t *next = gc_array_storage_alloc(js, new_cap);
  if (!next || !data) return next;
  memcpy(next, data, gc_array_storage_bytes(old_cap));
  gc_array_storage_release(js, data, old_cap);
  return next;
}

static void gc_array_storage_drain(gc_array_storage_cache_t *cache, int cls, uint32_t keep) {
  while (cache->count[cls] > keep) free(gc_array_storage_pop(cache, cls));
}

void gc_array_storage_trim(ant_t *js) {
  gc_array_storage_cache_t *cache = &js->array_storage;
  for (int cls = 0; cls < GC_ARRAY_STORAGE_CLASSES; cls++) {
    gc_array_storage_drain(cache, cls, cache->demand[cls]);
    cache->demand[cls] = 0;
  }
}

ant_promise_state_t *gc_promise_state_alloc(ant_t *js) {
  return fixed_arena_alloc(&js->promise_arena);
}

static void gc_promise_abandon_waiter(const ant_object_t *obj, promise_handler_t *handler) {
  coroutine_t *coro = promise_handler_waiter(handler);
  if (!coro || !coro->await_registered || vtype(coro->awaited_promise) != kTypePromise) return;
  if (js_obj_ptr(js_as_obj(coro->awaited_promise)) != obj) return;

  handler->await_coro = NULL;
  coroutine_abandon_await(coro);
}

static bool gc_promise_has_waiter(ant_promise_state_t *pd) {
  if (pd->has_inline_handler) return promise_handler_waiter(&pd->inline_handler) != NULL;
  if (pd->handlers) for (promise_handler_t *h = utarray_front(pd->handlers); h; h = utarray_next(pd->handlers, h))
    if (promise_handler_waiter(h)) return true;
  return false;
}

static __attribute__((noinline)) void gc_promise_abandon_waiters(ant_object_t *obj, ant_promise_state_t *pd) {
  pd->gc_pending_weak = false;
  if (pd->has_inline_handler) gc_promise_abandon_waiter(obj, &pd->inline_handler);
  if (pd->handlers) for (promise_handler_t *h = utarray_front(pd->handlers); h; h = utarray_next(pd->handlers, h))
    gc_promise_abandon_waiter(obj, h);
}

void gc_unpin_pending_promise(ant_t *js, ant_object_t *obj) {
  ant_promise_state_t *pd = ant_object_promise_state(obj);
  if (!js || !pd || !pd->gc_pending_rooted) return;

  if (pd->state == 0 && !js->destroying && gc_promise_has_waiter(pd)) pd->gc_pending_weak = true;
  else gc_unroot_pending_promise(js, obj);
}

void gc_promise_waiter_removed(ant_t *js, ant_object_t *obj) {
  ant_promise_state_t *pd = ant_object_promise_state(obj);
  if (pd && pd->gc_pending_weak) gc_unpin_pending_promise(js, obj);
}

static void gc_abandon_dead_promise_waiters(ant_t *js, ant_object_t *head) {
  for (ant_object_t *obj = head; obj;) {
    ant_promise_state_t *pd = gc_promise_state_unchecked(obj);
    ant_object_t *next = pd->gc_pending_next;

    if (pd->gc_pending_weak && !gc_weak_key_alive(js, js_obj_from_ptr(obj))) {
      gc_promise_abandon_waiters(obj, pd);
      gc_unroot_pending_promise(js, obj);
    }

    obj = next;
  }
}

static void gc_promise_state_release(ant_t *js, ant_promise_state_t *pd) {
  if (js->destroying) {
    if (pd->has_inline_handler) coroutine_abandon_await(promise_handler_waiter(&pd->inline_handler));
    if (pd->handlers) for (promise_handler_t *h = utarray_front(pd->handlers); h; h = utarray_next(pd->handlers, h))
      coroutine_abandon_await(promise_handler_waiter(h));
  }
  if (pd->handlers) utarray_free(pd->handlers);
  fixed_arena_free_elem(&js->promise_arena, pd);
}

void gc_array_storage_cache_destroy(ant_t *js) {
  for (int cls = 0; cls < GC_ARRAY_STORAGE_CLASSES; cls++)
    gc_array_storage_drain(&js->array_storage, cls, 0);
}

size_t gc_array_storage_cached_bytes(ant_t *js) {
  size_t bytes = 0;
  for (int cls = 0; cls < GC_ARRAY_STORAGE_CLASSES; cls++)
    bytes += (size_t)js->array_storage.count[cls] * gc_array_storage_bytes(GC_ARRAY_STORAGE_SIZES[cls]);
  return bytes + js->gc.lazy.array_debt;
}

static constexpr size_t GC_SHARED_ELEMENTS_PAGED_MIN = 64 * 1024;

gc_shared_elements_t *gc_shared_elements_alloc(ant_t *js, const ant_value_t *values, uint32_t count) {
  size_t bytes = sizeof(gc_shared_elements_t) + (size_t)count * sizeof(ant_value_t);
  gc_shared_elements_t *block = bytes >= GC_SHARED_ELEMENTS_PAGED_MIN
    ? ant_cage_alloc(bytes, _Alignof(gc_shared_elements_t))
    : malloc(bytes);
  if (!block) return NULL;
  
  *block = (gc_shared_elements_t){.refs = 1, .count = count};
  memcpy(block->values, values, (size_t)count * sizeof(ant_value_t));
  for (uint32_t i = 0; i < count; i++) {
    block->has_holes |= is_empty_slot(values[i]);
    block->has_heap |= gc_value_is_heap_ref(values[i]);
  }
  js->alloc_bytes.arrays += bytes;
  js->gc.shared_array_bytes += bytes;
  
  return block;
}

void gc_shared_elements_mark(ant_t *js, const gc_shared_elements_t *block) {
  if (!block || !block->has_heap) return;
  for (uint32_t i = 0; i < block->count; i++) gc_mark_value(js, block->values[i]);
}

void gc_shared_elements_release(ant_t *js, gc_shared_elements_t *block) {
  if (--block->refs) return;
  size_t bytes = sizeof(gc_shared_elements_t) + (size_t)block->count * sizeof(ant_value_t);
  Ant_Assert(js->alloc_bytes.arrays >= bytes, "shared elements released more bytes than were allocated");
  js->alloc_bytes.arrays -= bytes;
  js->gc.shared_array_bytes = js->gc.shared_array_bytes > bytes ? js->gc.shared_array_bytes - bytes : 0;
  if (bytes >= GC_SHARED_ELEMENTS_PAGED_MIN) ant_cage_free(block, bytes);
  else free(block);
}

void gc_shared_elements_finalize(ant_t *js, ant_object_t *obj) {
  gc_shared_elements_release(js, gc_shared_elements_of(obj->u.array.data));
  obj->u.array.data = NULL;
}

static inline void gc_free_array_storage(ant_t *js, ant_object_t *obj) {
  if (!obj->u.array.data) return;
  gc_array_storage_release(js, obj->u.array.data, obj->u.array.cap);
  obj->u.array.data = NULL;
}

static inline __attribute__((always_inline)) void gc_shape_release(ant_shape_t *shape) {
  uint32_t *refs = (uint32_t *)(void *)((char *)shape + ANT_SHAPE_REF_COUNT_OFFSET);
  if (*refs > 1) (*refs)--;
  else ant_shape_release(shape);
}

static inline __attribute__((always_inline)) bool gc_object_release_plain(ant_t *js, ant_object_t *obj) {
  uintptr_t attached = (uintptr_t)obj->finalizer | (uintptr_t)obj->extra_slots | obj->native_tag;
  
  if (attached != 0 || ((1u << obj->type_tag) & GC_FREE_SLOW_TYPE_MASK)) return false;
  obj->mark_epoch = ANT_GC_DEAD;
  
  if (obj->overflow_prop) {
    gc_note_overflow_free(js, ant_object_overflow_cap(obj) * sizeof(*obj->overflow_prop));
    ant_object_overflow_free(obj);
  }
  
  if (obj->shape) {
    gc_shape_release(obj->shape);
    obj->shape = NULL;
  }
  
  if (obj->type_tag == kTypeArray) gc_free_array_storage(js, obj);
  GC_VERIFY_POISON_OBJECT(obj);
  
  return true;
}

void gc_object_free(ant_t *js, ant_object_t *obj) {
  if (!obj) return;

  if (gc_object_release_plain(js, obj)) {
    ant_object_cell_free(js, obj);
    return;
  }

  if (obj->finalizer) obj->finalizer(js, obj);
  
  if (obj->native_tag != 0 || ant_object_has_sidecar(obj))
    gc_finalize_host_natives(js, js_obj_from_ptr(obj));
  
  obj->mark_epoch = ANT_GC_DEAD;
  size_t overflow_bytes = ant_object_overflow_cap(obj) * sizeof(*obj->overflow_prop);

  if (obj->shape) {
    ant_shape_release(obj->shape);
    obj->shape = NULL;
  }

  ant_promise_state_t *pd = ant_object_promise_state(obj);
  if (pd) {
    if (pd->gc_pending_rooted) {
      if (pd->gc_pending_weak) gc_promise_abandon_waiters(obj, pd);
      gc_unroot_pending_promise(js, obj);
    }
    gc_promise_state_release(js, pd);
    obj->u.promise.state = NULL;
  }

  if (obj->type_tag == kTypeArray) gc_free_array_storage(js, obj);

  switch (obj->type_tag) {
    case kTypeMap: {
      ant_value_t value = js_obj_from_ptr(obj);
      collection_table_t *table = js_get_native(value, MAP_NATIVE_TAG);
      
      if (table) {
        collections_table_free(table);
        js_clear_native(value, MAP_NATIVE_TAG);
      }
      
      break;
    }
    
    case kTypeSet: {
      ant_value_t value = js_obj_from_ptr(obj);
      collection_table_t *table = js_get_native(value, SET_NATIVE_TAG);
      
      if (table) {
        collections_table_free(table);
        js_clear_native(value, SET_NATIVE_TAG);
      }
      
      break;
    }
    
    case kTypeWeakMap: {
      ant_value_t value = js_obj_from_ptr(obj);
      weakmap_table_t *table = js_get_native(value, WEAKMAP_NATIVE_TAG);
      
      if (table) {
        weakmap_table_free(table);
        js_clear_native(value, WEAKMAP_NATIVE_TAG);
      }
      
      break;
    }
    
    case kTypeWeakSet: {
      ant_value_t value = js_obj_from_ptr(obj);
      weakset_entry_t **head = (weakset_entry_t **)js_get_native(value, WEAKSET_NATIVE_TAG);
      
      if (head) {
        weakset_entry_t *e, *tmp;
        HASH_ITER(hh, *head, e, tmp) { HASH_DEL(*head, e); free(e); }
        free(head);
        js_clear_native(value, WEAKSET_NATIVE_TAG);
      }
      
      break;
    }
    
    default: break;
  }

  if (ant_object_has_sidecar(obj)) {
    ant_object_sidecar_t *sidecar = ant_object_sidecar(obj);
    if (sidecar->proto_watch) ant_proto_watch_detach(obj);
    
    if (sidecar->shape_roots) {
      ant_shape_roots_release(js, sidecar->shape_roots);
      free(sidecar->shape_roots);
    }
    
    sv_eval_env_gc_free(obj);
    free(sidecar->extra_slots);
    free(sidecar->native_entries);
    free(sidecar->proxy_state);
    
    if (!ant_private_table_is_inline(&sidecar->private_table)) 
      free(sidecar->private_table.entries);
    
    free(sidecar->gc_cards);
    free(sidecar);
    obj->extra_slots = NULL;
  } 
  
  else if (obj->extra_slots) {
    free(obj->extra_slots);
    obj->extra_slots = NULL;
  }

  if (obj->overflow_prop) {
    gc_note_overflow_free(js, overflow_bytes);
    ant_object_overflow_free(obj);
  }
  
  GC_VERIFY_POISON_OBJECT(obj);
  ant_object_cell_free(js, obj);
}

static __attribute__((noinline)) void gc_object_free_shared_array(ant_t *js, ant_object_t *obj) {
  gc_shared_elements_finalize(js, obj);
  obj->finalizer = NULL;
  if (gc_object_release_plain(js, obj)) ant_object_cell_free(js, obj);
  else gc_object_free(js, obj);
}

static inline __attribute__((always_inline)) void gc_object_free_swept(ant_t *js, ant_object_t *obj) {
  if (obj->finalizer == gc_shared_elements_finalize) gc_object_free_shared_array(js, obj);
  else gc_object_free(js, obj);
}

static void gc_sweep_young_and_promote(ant_t *js) {
  ant_fixed_arena_t *oa = &js->obj_arena;
  uint8_t epoch = js->gc.obj_epoch;
  
  ant_object_t *obj = js->objects;
  void *free_list = oa->free_list;
  
  size_t freed = 0;
  bool any_wide = js->obj_wide_arena.live_count != 0 || js->obj_large_arena.live_count != 0;
  js->objects = NULL;
  
  while (obj) {
    ant_object_t *next = obj->next;
    if (next) __builtin_prefetch(next);
    
    if (obj->mark_epoch == epoch) {
      obj->flags.generation = 1;
      obj->next = js->objects_old;
      js->objects_old = obj;
    } else if (gc_object_release_plain(js, obj)) {
      ant_fixed_arena_t *wa = any_wide ? ant_object_arena_of(js, obj) : oa;
      if (__builtin_expect(wa != oa, 0)) {
        *(void **)obj = wa->free_list;
        wa->free_list = obj;
        if (wa->live_count > 0) wa->live_count--;
      } else {
        *(void **)obj = free_list;
        free_list = obj;
      }
      freed++;
    } else {
      oa->free_list = free_list;
      gc_object_free_swept(js, obj);
      free_list = oa->free_list;
    }
    
    obj = next;
  }
  
  oa->free_list = free_list;
  oa->live_count = oa->live_count > freed ? oa->live_count - freed : 0;
}

static void gc_sweep_arena(ant_t *js, ant_fixed_arena_t *oa, ant_object_t **old, bool tail_only) {
  size_t elem = oa->elem_size;
  uint8_t epoch = js->gc.obj_epoch;
  
  void *free_list = NULL;
  size_t freed = 0;
  
  bool found_live = false;
  uint32_t live_chunk = 0;
  
  size_t live_used = 0;
  oa->free_list = NULL;

  for (uint32_t chunk = oa->chunk_count; chunk-- > 0;) {
    uint8_t *base = oa->chunks[chunk].base;
    
    for (size_t off = fixed_arena_chunk_used(oa, chunk); off >= elem; off -= elem) {
      ant_object_t *obj = (ant_object_t *)(base + off - elem);
      if (off >= 3 * elem) __builtin_prefetch(base + off - 3 * elem);

      uint8_t mark = obj->mark_epoch;
      if (mark == ANT_GC_DEAD) {
        if (found_live) { *(void **)obj = free_list; free_list = obj; }
        continue;
      }

      if (obj->flags.gc_permanent || mark == epoch) {
        if (!found_live) {
          found_live = true;
          live_chunk = chunk;
          live_used = off;
          if (tail_only) goto swept;
        }
        
        if (obj->flags.gc_permanent) continue;
        if (!obj->flags.generation) obj->flags.generation = 1;
        obj->next = *old;
        *old = obj;
        
        continue;
      }

      if (gc_object_release_plain(js, obj)) {
        freed++;
        if (found_live) { *(void **)obj = free_list; free_list = obj; }
        continue;
      }

      oa->free_list = free_list;
      gc_object_free_swept(js, obj);
      free_list = found_live ? oa->free_list : *(void **)obj;
    }
  }

  swept:
  oa->free_list = free_list;
  oa->live_count = oa->live_count > freed ? oa->live_count - freed : 0;
  if (oa != &js->obj_arena)
    js->obj_arena.live_count = js->obj_arena.live_count > freed ? js->obj_arena.live_count - freed : 0;
  
  if (
    oa->chunk_count && (live_chunk + 1 < oa->chunk_count || 
    live_used < fixed_arena_chunk_used(oa, live_chunk))
  ) fixed_arena_trim(oa, live_chunk, live_used);
}

static constexpr size_t GC_LAZY_MIN_CELLS = 131072;
static constexpr size_t GC_LAZY_BATCH_CELLS = 4096;

static bool gc_lazy_sweep_wanted(ant_t *js) {
  if (sv_debug_unlikely(SV_DEBUG_GC_LAZY_OFF)) return false;
  if (sv_debug_unlikely(SV_DEBUG_GC_LAZY_ALWAYS)) return true;
  return fixed_arena_extent(&js->obj_arena) / js->obj_arena.elem_size >= GC_LAZY_MIN_CELLS;
}

static void gc_lazy_sweep_begin(ant_t *js) {
  ant_fixed_arena_t *oa = &js->obj_arena;
  if (!oa->chunk_count) return;

  uint32_t end_chunk = oa->chunk_count - 1;
  size_t end_off = fixed_arena_chunk_used(oa, end_chunk);
  if (end_chunk == 0 && end_off == 0) return;

  size_t live = oa->live_count;
  size_t expected = live > js->gc.marked.objects ? live - js->gc.marked.objects : 0;
  size_t owned = js->alloc_bytes.arrays > js->gc.shared_array_bytes ? js->alloc_bytes.arrays - js->gc.shared_array_bytes : 0;
  size_t debt = owned > js->gc.marked.array_bytes ? owned - js->gc.marked.array_bytes : 0;
  size_t overflow_debt = js->gc.overflow_live > js->gc.marked.overflow_bytes ? js->gc.overflow_live - js->gc.marked.overflow_bytes : 0;

  js->gc.lazy.pending = true;
  js->gc.lazy.epoch = js->gc.obj_epoch;
  js->gc.lazy.chunk = 0;
  js->gc.lazy.off = 0;
  js->gc.lazy.end_chunk = end_chunk;
  js->gc.lazy.end_off = end_off;
  js->gc.lazy.expected = expected;
  js->gc.lazy.freed = 0;
  js->gc.lazy.array_debt = debt;
  js->gc.lazy.overflow_debt = overflow_debt;

  fixed_arena_hide_frontier(oa);
  oa->live_count = live - expected;
  js->alloc_bytes.arrays -= debt;
  js->gc.overflow_live -= overflow_debt;
}

static void gc_lazy_sweep_complete(ant_t *js) {
  ant_fixed_arena_t *oa = &js->obj_arena;
  js->gc.lazy.pending = false;
  fixed_arena_show_frontier(oa);

  if (js->gc.lazy.expected >= js->gc.lazy.freed) oa->live_count += js->gc.lazy.expected - js->gc.lazy.freed;
  else {
    size_t extra = js->gc.lazy.freed - js->gc.lazy.expected;
    oa->live_count = oa->live_count > extra ? oa->live_count - extra : 0;
  }

  js->alloc_bytes.arrays += js->gc.lazy.array_debt;
  js->gc.lazy.array_debt = 0;
  js->gc.overflow_live += js->gc.lazy.overflow_debt;
  js->gc.lazy.overflow_debt = 0;
  gc_offheap_settled(js);
  gc_array_storage_trim(js);
}

static inline void gc_lazy_credit(ant_t *js, const ant_object_t *obj) {
  if (__builtin_expect(obj->overflow_prop != NULL, 0) && obj->shape) {
    size_t bytes = sizeof(ant_value_t) * (size_t)ant_object_overflow_cap(obj);
    if (bytes > js->gc.lazy.overflow_debt) bytes = js->gc.lazy.overflow_debt;
    js->gc.lazy.overflow_debt -= bytes;
    js->gc.overflow_live += bytes;
  }

  if (obj->type_tag != kTypeArray || !obj->u.array.data || obj->finalizer == gc_shared_elements_finalize) return;
  size_t bytes = gc_array_storage_bytes(obj->u.array.cap);
  if (bytes > js->gc.lazy.array_debt) bytes = js->gc.lazy.array_debt;
  js->gc.lazy.array_debt -= bytes;
  js->alloc_bytes.arrays += bytes;
}

static __attribute__((noinline)) void gc_lazy_sweep_slow_free(ant_t *js, ant_object_t *obj) {
  bool running = js->gc_running, objects_running = js->gc_objects_running;
  js->gc_running = true;
  js->gc_objects_running = true;
  js->obj_arena.live_count++;
  gc_object_free_swept(js, obj);
  js->gc_running = running;
  js->gc_objects_running = objects_running;
}

static inline bool gc_object_needs_prompt_release(ant_t *js, ant_object_t *obj) {
  if (!obj->native_tag && !obj->finalizer) return false;
  if (buffer_object_holds_storage(obj)) return true;
  ant_value_t value = js_obj_from_ptr(obj);
  return generator_object_holds_coroutine(value) || gc_host_native_holds_resource(js, value);
}

typedef struct {
  void *free_list;
  ant_object_t *old;
  size_t freed;
  uint32_t live;
  bool finalizers;
} gc_lazy_cells_t;

static void gc_lazy_sweep_cells(ant_t *js, uint8_t *base, size_t lo, size_t hi, gc_lazy_cells_t *s) {
  ant_fixed_arena_t *oa = &js->obj_arena;
  size_t elem = oa->elem_size;
  uint8_t epoch = js->gc.lazy.epoch;
  void *free_list = s->free_list;
  ant_object_t *old = s->old;

  for (size_t off = hi; off > lo; off -= elem) {
    ant_object_t *obj = (ant_object_t *)(base + off - elem);
    if (off >= lo + 3 * elem) __builtin_prefetch(base + off - 3 * elem);

    uint8_t mark = obj->mark_epoch;
    if (mark == ANT_GC_DEAD) {
      *(void **)obj = free_list;
      free_list = obj;
      continue;
    }

    if (obj->flags.gc_permanent || mark >= epoch) {
      s->live++;
      if (gc_object_needs_prompt_release(js, obj)) s->finalizers = true;
      if (obj->flags.gc_permanent) continue;
      if (!obj->flags.generation) obj->flags.generation = 1;
      obj->next = old;
      old = obj;
      continue;
    }

    gc_lazy_credit(js, obj);
    s->freed++;
    if (gc_object_release_plain(js, obj)) {
      *(void **)obj = free_list;
      free_list = obj;
      continue;
    }

    oa->free_list = free_list;
    js->objects_old = old;
    gc_lazy_sweep_slow_free(js, obj);
    free_list = oa->free_list;
    old = js->objects_old;
  }

  s->free_list = free_list;
  s->old = old;
}

static uint32_t *gc_lazy_chunk_live(ant_t *js, uint32_t count) {
  if (js->gc.lazy.chunk_live_cap < count) {
    uint32_t *live = realloc(js->gc.lazy.chunk_live, count * sizeof(*live));
    if (!live) return NULL;
    js->gc.lazy.chunk_live = live;
    js->gc.lazy.chunk_live_cap = count;
  }
  if (js->gc.lazy.chunk_live_len < count) {
    memset(js->gc.lazy.chunk_live + js->gc.lazy.chunk_live_len, 0, (count - js->gc.lazy.chunk_live_len) * sizeof(uint32_t));
    js->gc.lazy.chunk_live_len = count;
  }
  return js->gc.lazy.chunk_live;
}

static inline bool gc_lazy_chunk_was_dense(ant_t *js, uint32_t chunk, size_t cells) {
  return chunk < js->gc.lazy.chunk_live_len && (size_t)js->gc.lazy.chunk_live[chunk] * 8 >= cells * 7;
}

static void gc_lazy_sweep_prompt_chunks(ant_t *js) {
  ant_fixed_arena_t *oa = &js->obj_arena;
  uint32_t end = js->gc.lazy.end_chunk;
  if (js->gc.lazy.prompt_cap < end + 1) {
    uint8_t *prompt = realloc(js->gc.lazy.prompt, end + 1);
    if (!prompt) {
      if (js->gc.lazy.prompt) memset(js->gc.lazy.prompt, 0, js->gc.lazy.prompt_cap);
      gc_lazy_sweep_finish(js);
      return;
    }
    js->gc.lazy.prompt = prompt;
    js->gc.lazy.prompt_cap = end + 1;
  }
  memset(js->gc.lazy.prompt, 0, end + 1);

  if (js->gc.lazy.chunk_live_len > oa->chunk_count) js->gc.lazy.chunk_live_len = oa->chunk_count;
  uint32_t *live = gc_lazy_chunk_live(js, end + 1);

  js->gc.lazy.sweeping = true;
  gc_lazy_cells_t s = { .free_list = oa->free_list, .old = js->objects_old };
  for (uint32_t chunk = 0; chunk <= end; chunk++) {
    size_t limit = chunk == end ? js->gc.lazy.end_off : fixed_arena_chunk_used(oa, chunk);
    bool finalizers = fixed_arena_chunk_has_finalizers(oa, chunk);
    if (!finalizers && !gc_lazy_chunk_was_dense(js, chunk, limit / oa->elem_size)) continue;
    s.finalizers = false;
    s.live = 0;
    gc_lazy_sweep_cells(js, oa->chunks[chunk].base, 0, limit, &s);
    if (finalizers && !s.finalizers) fixed_arena_chunk_clear_finalizers(oa, chunk);
    if (live) live[chunk] = s.live;
    js->gc.lazy.prompt[chunk] = 1;
  }

  oa->free_list = s.free_list;
  js->objects_old = s.old;
  js->gc.lazy.freed += s.freed;
  js->gc.lazy.sweeping = false;
}

static void gc_lazy_sweep_run(ant_t *js, bool all, uint64_t deadline_ns) {
  ant_fixed_arena_t *oa = &js->obj_arena;
  size_t elem = oa->elem_size;
  size_t batch = GC_LAZY_BATCH_CELLS * elem;

  if (js->gc.lazy.sweeping) return;
  js->gc.lazy.sweeping = true;

  bool timed = sv_debug_unlikely(SV_DEBUG_GC_TRACE);
  uint64_t start_ns = timed ? gc_now_ns() : 0;
  
  gc_lazy_cells_t s = { .free_list = oa->free_list, .old = js->objects_old };
  size_t visited = 0;

  while (all || (deadline_ns ? gc_now_ns() < deadline_ns : !s.free_list)) {
    uint32_t chunk = js->gc.lazy.chunk;
    size_t limit = chunk == js->gc.lazy.end_chunk ? js->gc.lazy.end_off : fixed_arena_chunk_used(oa, chunk);
    size_t lo = js->gc.lazy.off;

    if (lo >= limit) {
      if (chunk == js->gc.lazy.end_chunk) {
        oa->free_list = s.free_list;
        js->objects_old = s.old;
        js->gc.lazy.freed += s.freed;
        s.freed = 0;
        gc_lazy_sweep_complete(js);
        s.free_list = oa->free_list;
        s.old = js->objects_old;
        break;
      }
      js->gc.lazy.chunk = chunk + 1;
      js->gc.lazy.off = 0;
      continue;
    }

    if (js->gc.lazy.prompt && chunk < js->gc.lazy.prompt_cap && js->gc.lazy.prompt[chunk]) {
      js->gc.lazy.off = limit;
      continue;
    }

    size_t hi = limit - lo > batch ? lo + batch : limit;
    visited += (hi - lo) / elem;
    s.finalizers = false;
    s.live = 0;
    gc_lazy_sweep_cells(js, oa->chunks[chunk].base, lo, hi, &s);
    if (chunk < js->gc.lazy.chunk_live_len) js->gc.lazy.chunk_live[chunk] = (lo ? js->gc.lazy.chunk_live[chunk] : 0) + s.live;
    js->gc.lazy.off = hi;
  }

  oa->free_list = s.free_list;
  js->objects_old = s.old;
  js->gc.lazy.freed += s.freed;
  
  uint64_t spent_ns = timed ? gc_now_ns() - start_ns : 0;
  if (all || deadline_ns) {
    js->gc.lazy.stat_forced += visited;
    js->gc.lazy.stat_forced_ns += spent_ns;
  } else {
    js->gc.lazy.stat_demand += visited;
    js->gc.lazy.stat_demand_ns += spent_ns;
  }
  
  js->gc.lazy.sweeping = false;
}

__attribute__((noinline)) void gc_lazy_sweep_step(ant_t *js) {
  if (js->gc.lazy.pending) gc_lazy_sweep_run(js, false, 0);
}

void gc_lazy_sweep_finish(ant_t *js) {
  if (js && js->gc.lazy.pending) gc_lazy_sweep_run(js, true, 0);
}

void gc_lazy_sweep_idle(ant_t *js, int64_t budget_ms) {
  if (!js->gc.lazy.pending) return;
  if (budget_ms < 0) gc_lazy_sweep_run(js, true, 0);
  else gc_lazy_sweep_run(js, false, gc_now_ns() + (uint64_t)budget_ms * 500000u);
  gc_scrub_dead_stack();
}

static void gc_sweep(ant_t *js) {
  ant_object_t *old = NULL;
  js->objects = NULL;
  
  gc_sweep_arena(js, &js->obj_large_arena, &old, false);
  gc_sweep_arena(js, &js->obj_wide_arena, &old, false);
  
  bool lazy = gc_lazy_sweep_wanted(js);
  gc_sweep_arena(js, &js->obj_arena, &old, lazy);
  js->objects_old = old;

  if (lazy) {
    gc_lazy_sweep_begin(js);
    gc_lazy_sweep_prompt_chunks(js);
  }
}

void gc_pin_existing_objects(ant_t *js) {
  if (!js) return;
  gc_lazy_sweep_finish(js);

  ant_fixed_arena_t *ua = &js->upvalue_arena;
  uint64_t stamp = js->gc.epoch ? js->gc.epoch : ~0ull;
  
  for (uint32_t chunk = 0; chunk < ua->chunk_count; chunk++) {
    uint8_t *base = ua->chunks[chunk].base;
    size_t used = fixed_arena_chunk_used(ua, chunk);
    
    for (size_t off = 0; off < used; off += ua->elem_size) {
      sv_upvalue_t *uv = (sv_upvalue_t *)(base + off);
      if (uv->gc_epoch == 0) uv->gc_epoch = stamp;
    }
  }

  ant_object_t *tail = NULL;
  for (ant_object_t *obj = js->objects; obj; obj = obj->next) {
    obj->flags.gc_permanent = 1;
    obj->flags.generation = 1;
    tail = obj;
  }
  
  if (tail) {
    tail->next = js->permanent_objects;
    js->permanent_objects = js->objects;
    js->objects = NULL;
  }
  
  tail = NULL;
  for (ant_object_t *obj = js->objects_old; obj; obj = obj->next) {
    obj->flags.gc_permanent = 1;
    tail = obj;
  }
  
  if (tail) {
    tail->next = js->permanent_objects;
    js->permanent_objects = js->objects_old;
    js->objects_old = NULL;
  }

  js->young_closure_len = 0;
  js->young_upvalue_len = 0;
  js->young_closure_trigger = GC_CLOSURE_NURSERY_THRESHOLD;

  js->gc.last_live = js->obj_arena.live_count;
  js->old_live_count = js->obj_arena.live_count;
  
  gc_array_limits_init(js);
  gc_refresh_alloc_limit(js);
}

uint64_t gc_objects_run(ant_t *js, gc_extra_roots_fn extra_roots) {
  if (!js) return 0;
  
  uint64_t mark_start_ns = gc_now_ns();
  gc_lazy_sweep_finish(js);
  
  js->gc.lazy.last_demand = js->gc.lazy.stat_demand;
  js->gc.lazy.last_forced = js->gc.lazy.stat_forced;
  js->gc.lazy.last_demand_ns = js->gc.lazy.stat_demand_ns;
  js->gc.lazy.last_forced_ns = js->gc.lazy.stat_forced_ns;
  
  js->gc.lazy.stat_demand = 0;
  js->gc.lazy.stat_forced = 0;
  js->gc.lazy.stat_demand_ns = 0;
  js->gc.lazy.stat_forced_ns = 0;
  js->gc.marked = (gc_major_tally_t){0};

  js->gc_objects_running = true;
  js->gc.realm_reach = ant_realm_multiple(js);
  if (js->gc.func_profile.enabled) js->gc.func_profile.collections++;
  
  js->gc.epoch++;
  if (js->gc.epoch == 0) js->gc.epoch = 1;

  js->gc.obj_epoch = (uint8_t)(js->gc.obj_epoch + 1u);
  if (js->gc.obj_epoch == 0 || js->gc.obj_epoch == ANT_GC_DEAD) {
    js->gc.obj_epoch = 1;
    gc_obj_epoch_wrapped(js);
  }

  ant_gc_shapes_begin(js);
  
  for (size_t i = 0; i < js->remember_set_len; i++) {
    js->remember_set[i]->flags.in_remember_set = 0;
    gc_cards_clear(js->remember_set[i]);
  }
  
  js->remember_set_len = 0;
  
  gc_clear_remembered_upvalues(js);
  gc_clear_remembered_closures(js);
  gc_clear_remembered_coroutines(js);

  if (js->remember_set_cap > 512) {
    ant_object_t **ns = realloc(js->remember_set, 256 * sizeof(*ns));
    if (ns) { js->remember_set = ns; js->remember_set_cap = 256; }
  }

  js->gc.parallel_cpu_ns = 0;
  js->gc.parallel_mark = js->obj_arena.live_count + js->obj_wide_arena.live_count >= GC_PARALLEL_MIN_LIVE;
  
  if (extra_roots) extra_roots(js);
  gc_mark_roots(js);
  
  opt_tier_gc_doom(js);
  gc_drain_mark_stack(js);
  js->gc.parallel_mark = false;
  
  gc_weak_process(
    js, false, gc_mark_value, gc_drain_mark_stack_weak,
    gc_weak_key_alive, gc_weak_collection_live
  );
  
  opt_tier_gc_weak(js);
  gc_abandon_dead_promise_waiters(js, js->pending_promises_young);
  gc_abandon_dead_promise_waiters(js, js->pending_promises_old);
  gc_clear_host_weak_refs(js, gc_weak_key_alive);

  #define GC_CORE_WEAK(name) gc_clear_##name##_weak_refs(js, gc_weak_key_alive);
  #include "gc/module_hooks.h"
  gc_age_regex_cache(js, false);
  ant_realm_collect(js);
  
  uint64_t mark_ns = gc_now_ns() - mark_start_ns;
  
  gc_sweep(js);
  gc_promote_pending_promises(js);
  
  sv_ic_shape_refs_mark(js);
  if (ant_gc_shapes_sweep(js)) ant_ic_epoch_bump(js);
  js->permanent_root_traced = js->permanent_root_len;
  js->code_units.young_len = 0;

  GC_VERIFY_QUARANTINE_RESET();
  ant_fixed_arena_t *ca = &js->closure_arena;
  ca->free_list = NULL;
  ca->live_count = 0;
  
  for (uint32_t chunk = 0; chunk < ca->chunk_count; chunk++) {
    uint8_t *base = ca->chunks[chunk].base;
    size_t used = fixed_arena_chunk_used(ca, chunk);
    
    for (size_t off = 0; off < used; off += ca->elem_size) {
      sv_closure_t *c = (sv_closure_t *)(base + off);
      
      if (c->gc_epoch == js->gc.epoch) {
        c->generation = 1;
        ca->live_count++;
      } else {
        gc_release_closure_payload(c);
        if (GC_VERIFY_QUARANTINE_CLOSURE(c)) continue;
        *(void **)c = ca->free_list;
        ca->free_list = c;
      }
    }
  }

  ant_fixed_arena_t *ua = &js->upvalue_arena;
  ua->free_list = NULL;
  ua->live_count = 0;
  
  for (uint32_t chunk = 0; chunk < ua->chunk_count; chunk++) {
    uint8_t *base = ua->chunks[chunk].base;
    size_t used = fixed_arena_chunk_used(ua, chunk);
    
    for (size_t off = 0; off < used; off += ua->elem_size) {
      uint8_t *slot = base + off;
      uint64_t epoch;
      memcpy(&epoch, slot + ua->epoch_offset, sizeof(epoch));
      
      if (epoch == js->gc.epoch) ua->live_count++;
      else {
        *(void **)slot = ua->free_list;
        ua->free_list = slot;
      }
    }
  }

  js->young_closure_len = 0;
  js->young_upvalue_len = 0;
  js->young_closure_trigger = GC_CLOSURE_NURSERY_THRESHOLD;

  gc_clear_dead_call_targets(js);
  sv_code_units_sweep(js, js->gc.epoch);
  gc_func_worklists_trim(js);

  if (js->gc.mark_cap > GC_MARK_STACK_INIT) {
    size_t target = js->obj_arena.live_count * 2;
    if (target < GC_MARK_STACK_INIT) target = GC_MARK_STACK_INIT;
    if (target < js->gc.mark_cap / 2) {
      ant_object_t **ns = realloc(js->gc.mark_stack, target * sizeof(*ns));
      if (ns) { js->gc.mark_stack = ns; js->gc.mark_cap = target; }
    }
  }

  Ant_Assert(
    js->remembered_upvalue_len == 0,
    "upvalue remembered set mutated during collection"
  );
  
  js->gc_objects_running = false;
  
  return mark_ns;
}

void gc_objects_run_minor(ant_t *js) {
  if (!js) return;
  uint8_t next_epoch = (uint8_t)(js->gc.obj_epoch + 1u);
  
  bool weak_fallback =
    js->weak_gc.registry_overflow   || 
    js->weak_gc.minor_edge_overflow || 
    js->weak_gc.kept_alive_overflow;
    
  if (next_epoch == 0 || next_epoch == ANT_GC_DEAD || weak_fallback) gc_lazy_sweep_finish(js);
  
  js->gc_objects_running = true;
  js->gc.epoch++;

  if (js->gc.epoch == 0) js->gc.epoch = 1;
  js->gc.obj_epoch = (uint8_t)(js->gc.obj_epoch + 1u);

  if (js->gc.obj_epoch == 0 || js->gc.obj_epoch == ANT_GC_DEAD) {
    js->gc.obj_epoch = 1;
    gc_obj_epoch_wrapped(js);
  }
  
  js->gc.minor = true;
  js->gc.realm_reach = false;
  GC_VERIFY_CARDS(js);

  for (size_t i = 0; i < js->remember_set_len; i++)
    gc_scan_obj(js, js->remember_set[i]);

  gc_mark_remembered_upvalues(js);
  gc_mark_remembered_closures(js);
  gc_mark_remembered_coroutines(js);

  for (size_t i = 0; i < js->remember_set_len; i++) {
    js->remember_set[i]->flags.in_remember_set = 0;
    gc_cards_clear(js->remember_set[i]);
  }
  js->remember_set_len = 0;

  gc_mark_roots(js);
  gc_weak_process(
    js, true, gc_mark_value, gc_drain_mark_stack_weak,
    gc_weak_key_alive, gc_weak_collection_live
  );
  
  gc_clear_host_weak_refs(js, gc_weak_key_alive);
  #define GC_CORE_WEAK(name) gc_clear_##name##_weak_refs(js, gc_weak_key_alive);
  #include "gc/module_hooks.h"
  js->gc.minor = false;

  gc_age_regex_cache(js, true);
  gc_sweep_young_and_promote(js);
  gc_promote_pending_promises(js);
  
  js->permanent_root_traced = js->permanent_root_len;
  js->code_units.young_len = 0;

  gc_sweep_young_closures(js);
  gc_sweep_young_upvalues(js);
  gc_clear_remembered_closures(js);
  gc_clear_remembered_coroutines(js);
  gc_clear_remembered_upvalues(js);

  js->gc_objects_running = false;
}

uint64_t gc_get_epoch(ant_t *js) { 
  return js->gc.epoch;
}
