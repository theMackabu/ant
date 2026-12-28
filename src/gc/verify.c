#include "gc/verify.h"

#ifdef ANT_GC_VERIFY

#include "gc.h"
#include "debug.h"
#include "silver/engine.h"
#include <stdlib.h>
#include <stdio.h>

static long gc_verify_setting(long *cached, const char *name) {
  if (*cached < 0) {
    const char *v = getenv(name);
    *cached = v ? atol(v) : 0;
  }
  return *cached;
}

static long stress_tick = 0;

static void gc_verify_report(void) {
  fprintf(stderr, "gc-stress: %ld points\n", stress_tick);
}

static bool gc_verify_started(void) {
  static long skipped = -1;
  return stress_tick > gc_verify_setting(&skipped, "ANT_GC_STRESS_SKIP");
}

void gc_verify_stress(ant_t *js) {
  static long period = -1, minors_per_major = -1, report = -1;
  long every = gc_verify_setting(&period, "ANT_GC_STRESS");
  
  if (stress_tick++ == 0 && gc_verify_setting(&report, "ANT_GC_STRESS_REPORT")) atexit(gc_verify_report);
  if (!gc_verify_started()) return;
  if (every <= 0 || sv_debug_enabled(SV_DEBUG_GC_DISABLE) || js->gc_running || js->gc_objects_running || !js->cstk.base) return;
  if (stress_tick % every != 0) return;
  
  if (stress_tick / every % (gc_verify_setting(&minors_per_major, "ANT_GC_STRESS_MINORS") + 1)) gc_run_minor(js);
  else gc_run(js);
}

void gc_verify_tighten_limits(ant_t *js) {
  static long window = -1;
  if (gc_verify_setting(&window, "ANT_GC_STRESS_WINDOW") <= 0 || !gc_verify_started()) return;
  
  size_t objects = js->obj_arena.live_count + (size_t)window;
  size_t closures = js->young_closure_len + (size_t)window;
  if (objects < js->gc.alloc_limit) js->gc.alloc_limit = objects;
  if (closures < js->young_closure_trigger) js->young_closure_trigger = closures;
}

void gc_verify_poison_object(ant_object_t *obj) {
  ant_value_t bad = mkval(kTypeObject, UINT64_C(0x7FFFFFFFF000));
  
  obj->shape = NULL;
  obj->overflow_prop = (ant_value_t *)(uintptr_t)0xdead0001;
  
  for (size_t i = 0; i < ant_object_inobj_limit(obj); i++) obj->inobj[i] = bad;
  
  obj->u.array.data = (ant_value_t *)(uintptr_t)0xdead0002;
  obj->u.array.len = 0x7fffffff;
  obj->prop_count = 0x7fffffff;
}

static constexpr size_t GC_VERIFY_CLOSURE_QUARANTINE_MAX = 32768;
static _Thread_local size_t gc_verify_quarantined_closures;

void gc_verify_quarantine_reset(void) {
  gc_verify_quarantined_closures = 0;
}

static inline ant_value_t gc_verify_closure_poison(void) {
  return mkval(kTypeObject, UINT64_C(0x7FFFFFFFF000));
}

bool gc_verify_closure_quarantined(const sv_closure_t *c) {
  return c->module_ctx == gc_verify_closure_poison();
}

bool gc_verify_quarantine_closure(sv_closure_t *c) {
  ant_value_t bad = gc_verify_closure_poison();
  if (c->module_ctx == bad) return false;

  c->call_flags = 0;
  c->bound_argc = 0;
  c->func = NULL;
  c->upvalues = NULL;
  memset(c->inline_upvals, 0xdb, sizeof(c->inline_upvals));

  c->bound_this = bad;
  c->super_val = bad;
  c->func_obj = bad;
  c->module_ctx = bad;
  c->u.bound_argv = NULL;

  if (gc_verify_quarantined_closures >= GC_VERIFY_CLOSURE_QUARANTINE_MAX) return false;
  gc_verify_quarantined_closures++;
  
  return true;
}

static bool gc_verify_ref_is_young(ant_t *js, ant_value_t v) {
  if (!gc_value_is_heap_ref(v)) return false;
  if (vtype(v) != kTypeFunction) return gc_value_ref_is_young(v);
  sv_closure_t *closure = js_func_closure(v);
  return closure && fixed_arena_contains(&js->closure_arena, closure) && closure->generation == 0;
}

static const gc_card_table_t *gc_verify_scanned_cards(const ant_object_t *obj) {
  if (obj->type_tag != kTypeArray || !obj->u.array.data) return NULL;
  const gc_card_table_t *cards = gc_cards_of(obj);
  return cards && !cards->all_dirty ? cards : NULL;
}

static void gc_verify_array_cards(ant_t *js, const ant_object_t *arr, const gc_card_table_t *cards) {
  uint32_t n = arr->u.array.len < arr->u.array.cap ? arr->u.array.len : arr->u.array.cap;
  for (uint32_t slot = 0; slot < n; slot++) {
    if (!gc_verify_ref_is_young(js, arr->u.array.data[slot])) continue;

    uint32_t card = slot >> GC_CARD_SHIFT;
    if (card < cards->ncards && gc_card_is_set(cards, card)) continue;

    fprintf(stderr, "gc verify: young reference in clean card: array %p slot %u card %u\n", (void *)arr, slot, card);
    abort();
  }
}

void gc_verify_cards(ant_t *js) {
  for (size_t i = 0; i < js->remember_set_len; i++) {
    ant_object_t *obj = js->remember_set[i];
    const gc_card_table_t *cards = gc_verify_scanned_cards(obj);
    if (cards) gc_verify_array_cards(js, obj, cards);
  }
}

#endif
