#include "internal.h"
#include "gc.h"
#include "gc/objects.h"
#include "gc/object_arenas.h"
#include "gc/roots.h"
#include <assert.h>

static uint32_t last_chunk_holding(ant_t *js, ant_value_t value) {
  ant_fixed_arena_t *a = &js->obj_arena;
  uint8_t *chunk = (uint8_t *)Ant_ObjectHeap_Chunk(js_obj_ptr(value));
  for (uint32_t c = 0; c < a->chunk_count; c++) if (a->chunks[c].base == chunk) return c;
  return UINT32_MAX;
}

static void fill_chunks(ant_t *js, ant_value_t owner, uint32_t chunks) {
  ant_value_t hold = Ant_Array_Create(js);
  js_set(js, owner, "hold", hold);
  while (js->obj_arena.chunk_count < chunks) js_arr_push(js, hold, Ant_Object_CreateBare(js));
}

int main(void) {
  ant_t *js = Ant_Create(nullptr);
  assert(js);
  js_setstackbase(js, NULL);
  ant_fixed_arena_t *a = &js->obj_arena;

  GC_ROOT_SAVE(roots, js);
  ant_value_t owner = Ant_Object_CreateBare(js);
  GC_ROOT_PIN(js, owner);

  fill_chunks(js, owner, 4);
  ant_value_t last = Ant_Object_CreateBare(js);
  GC_ROOT_PIN(js, last);
  js_set(js, last, "mark", Ant_Value_FromNumber(42));
  assert(last_chunk_holding(js, last) == a->chunk_count - 1);

  js_set(js, owner, "hold", Ant_Value_Undefined);
  gc_run(js);

  assert(a->chunk_count < 4);
  assert(last_chunk_holding(js, last) == a->chunk_count - 1);
  assert(Ant_ObjectHeap_CellAt(js, js_obj_ptr(last)) == js_obj_ptr(last));
  assert(gc_obj_is_marked(js, js_obj_ptr(last)));
  assert(Ant_Value_AsNumberUnchecked(js_get(js, last, "mark")) == 42);
  assert(gc_obj_is_marked(js, js_obj_ptr(owner)));

  fill_chunks(js, owner, 4);
  gc_run(js);
  ant_value_t hold = js_get(js, owner, "hold");
  assert(gc_obj_is_marked(js, js_obj_ptr(hold)));
  assert(Ant_Value_AsNumberUnchecked(js_get(js, last, "mark")) == 42);

  js_set(js, owner, "hold", Ant_Value_Undefined);
  gc_run(js);
  assert(a->chunk_count < 4);
  assert(Ant_Value_AsNumberUnchecked(js_get(js, last, "mark")) == 42);

  GC_ROOT_RESTORE(js, roots);
  Ant_Destroy(js);
  return 0;
}
