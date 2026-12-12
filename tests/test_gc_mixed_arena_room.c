#include "internal.h"
#include "gc/roots.h"
#include <assert.h>
#include <stdio.h>

int main(void) {
  ant_t *js = Ant_Create(&(ant_isolate_options_t){ .object_arena_bytes = (size_t)16 << 20 });
  assert(js);
  js_setstackbase(js, NULL);

  GC_ROOT_SAVE(roots, js);
  ant_value_t wide = Ant_Array_Create(js);
  GC_ROOT_PIN(js, wide);
  ant_value_t plain = Ant_Array_Create(js);
  GC_ROOT_PIN(js, plain);

  for (uint32_t i = 0; i < 20000; i++) {
    ant_object_t *obj = obj_alloc(js, kTypeObject, ANT_INOBJ_WIDE_SLOTS);
    assert(obj);
    js_arr_push(js, wide, js_obj_from_ptr(obj));
  }

  uint32_t filled = 0;
  for (ant_object_t *obj; (obj = obj_alloc(js, kTypeObject, ANT_INOBJ_BASE_SLOTS)); filled++)
    js_arr_push(js, plain, js_obj_from_ptr(obj));
  assert(filled > 20000);

  for (uint32_t i = 0; i < 10000; i++) js_arr_set_index(js, plain, i, Ant_Value_Undefined);
  assert(obj_alloc(js, kTypeObject, ANT_INOBJ_BASE_SLOTS));

  GC_ROOT_RESTORE(js, roots);
  Ant_Destroy(js);
  printf("PASS a full base arena reclaims freed cells while other arenas hold %u objects\n", 20000u);
  return 0;
}
