// meson test -C build gc-plain-arrays
#include "internal.h"
#include "arrays.h"
#include "gc/objects.h"
#include "gc.h"
#include "gc/roots.h"
#include <assert.h>
#include <stdio.h>

static unsigned finalized;
static void test_finalizer(ant_t *js, ant_object_t *obj) {
  (void)js;
  assert(obj->type_tag == kTypeArray && obj->u.array.data);
  finalized++;
}

static void count_dead_object(ant_t *js, ant_object_t *obj) {
  assert(obj->type_tag == kTypeObject);
  finalized++;
}

static void finalizer_only(ant_t *js) {
  unsigned before = finalized;
  ant_value_t value = Ant_Object_CreateBare(js);
  js_set_finalizer(value, count_dead_object);
  GC_ROOT_SAVE(roots, js);
  GC_ROOT_PIN(js, value);
  gc_run_minor(js);
  assert(finalized == before);
  GC_ROOT_RESTORE(js, roots);
  gc_run(js);
  assert(finalized == before + 1);
  for (unsigned i = 0; i < 256; i++) Ant_Object_CreateBare(js);
  gc_run_minor(js);
  gc_run(js);
  assert(finalized == before + 1);
}

static void inline_capacity_fills_cell(ant_t *js) {
  size_t before = js->alloc_bytes.arrays;
  ant_value_t array = alloc_array_with_proto_capacity(js, js->sym.array_proto, 8, 0, false);
  GC_ROOT_SAVE(roots, js);
  GC_ROOT_PIN(js, array);
  ant_object_t *obj = js_obj_ptr(array);
  assert(Ant_Array_HasInlineElements(obj));
  uint32_t cap = obj->u.array.cap;
  assert((uint8_t *)(obj->u.array.data + cap) == (uint8_t *)obj + Ant_ObjectHeap_Chunk(obj)->elem_size);
  for (uint32_t i = 0; i < cap; i++) js_arr_push(js, array, Ant_Value_FromNumber(i));
  assert(Ant_Array_HasInlineElements(obj) && js->alloc_bytes.arrays == before);
  js_arr_push(js, array, Ant_Value_FromNumber(cap));
  assert(!Ant_Array_HasInlineElements(obj) && js->alloc_bytes.arrays > before);
  for (uint32_t i = 0; i <= cap; i++) assert(js_arr_get(js, array, i) == Ant_Value_FromNumber(i));
  GC_ROOT_RESTORE(js, roots);
}

int main(void) {
  ant_t *js = Ant_Create(nullptr);
  assert(js);
  js_setstackbase(js, NULL);
  gc_run(js);

  finalizer_only(js);
  inline_capacity_fills_cell(js);
  gc_run(js);
  size_t baseline_bytes = js->alloc_bytes.arrays;
  for (unsigned variant = 0; variant < 4; variant++) {
    ant_value_t array = Ant_Array_Create(js);
    for (unsigned i = 0; i < 32; i++) js_arr_push(js, array, Ant_Value_FromNumber(i));
    if (variant == 1) js_set_finalizer(array, test_finalizer);
    if (variant == 2) js_set_slot(array, SLOT_CTOR, Ant_Value_FromNumber(42));
    if (variant == 3) {
      for (unsigned i = 0; i <= ANT_INOBJ_MAX_SLOTS; i++) {
        char key[16];
        int len = snprintf(key, sizeof(key), "property%u", i);
        ant_value_t result = js_setprop(js, array, js_mkstr(js, key, (size_t)len), Ant_Value_FromNumber(i));
        assert(!is_err(result));
      }
    }
    ant_object_t *obj = js_obj_ptr(array);
    assert(obj && obj->u.array.len == 32 && obj->u.array.data);
    if (variant == 2) assert(obj->extra_slots);
    if (variant == 3) assert(obj->overflow_prop);
    unsigned before_finalized = finalized;
    gc_run_minor(js);
    assert(!gc_obj_is_marked(js, obj));
    assert(js->alloc_bytes.arrays == baseline_bytes);
    gc_run(js);
    assert(finalized == before_finalized + (variant == 1));
  }
  Ant_Destroy(js);
  puts("PASS array reclamation releases dense storage and preserves stateful cleanup");
}
