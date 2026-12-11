// meson test -C build arguments-storage
#include "internal.h"
#include "silver/engine.h"
#include "gc/roots.h"
#include "gc/objects.h"
#include "modules/symbol.h"
#include "modules/iterator.h"
#include <assert.h>
#include <stdio.h>

int main(void) {
  ant_t *js = Ant_Create(nullptr);
  assert(js);
  js_setstackbase(js, NULL);
  assert(ant_object_flag_masks_match_layout());
  sv_frame_t empty_frame = {0};
  ant_value_t early = js_create_arguments_object(js, js->vm, Ant_Value_Undefined, &empty_frame, 0, 0, true);
  assert(!is_err(early) && js_get_slot(early, SLOT_ARGUMENTS_OBJECT) == Ant_Value_True);
  init_symbol_module(js);
  init_intrinsic_symbols(js);
  init_iterator_module(js);
  const uint32_t counts[] = {0, 1, 2, 7, 8, 9, 33};
  ant_value_t values[33];
  for (uint32_t i = 0; i < 33; i++) values[i] = Ant_Value_FromNumber(i);
  for (size_t test = 0; test < sizeof counts / sizeof *counts; test++) {
    uint32_t count = counts[test];
    sv_frame_t frame = {.bp = values, .argc = (int)count};
    GC_ROOT_SAVE(roots, js);
    size_t before = js->alloc_bytes.arrays;
    ant_value_t args = js_create_arguments_object(js, js->vm, Ant_Value_Undefined, &frame, (int)count, 0, true);
    assert(!is_err(args));
    GC_ROOT_PIN(js, args);
    ant_object_t *ptr = js_obj_ptr(args);
    uint32_t capacity = gc_array_storage_fit(count ? count : 1);
    bool inline_elements = capacity <= ANT_INOBJ_MAX_SLOTS - ant_object_inobj_limit(ptr);
    assert(Ant_Array_HasInlineElements(ptr) == inline_elements && ptr->u.array.len == count);
    if (inline_elements) {
      uint8_t *cell_end = (uint8_t *)ptr + Ant_ObjectHeap_Chunk(ptr)->elem_size;
      assert((uint8_t *)(ptr->u.array.data + ptr->u.array.cap) == cell_end && ptr->u.array.cap >= capacity);
    } else assert(ptr->u.array.cap == capacity);
    assert(js->alloc_bytes.arrays - before == (inline_elements ? 0 : capacity * sizeof(ant_value_t)));
    assert(ptr->extra_slots == NULL && ptr->flags.arguments_object);
    assert(js_get_slot(args, SLOT_ARGUMENTS_OBJECT) == Ant_Value_True);
    for (uint32_t i = 0; i < count; i++) assert(js_arr_get(js, args, i) == values[i]);
    js_arr_push(js, args, Ant_Value_FromNumber(99));
    assert(js_arr_get(js, args, count) == Ant_Value_FromNumber(99));
    assert(ptr->u.array.cap >= count + 1);
    for (uint32_t i = 0; i < count; i++) assert(js_arr_get(js, args, i) == values[i]);

    // Preserve the internal slot API for non-marker values as well.
    ant_value_t payload = Ant_Object_CreateBare(js);
    js_set_slot_wb(js, args, SLOT_ARGUMENTS_OBJECT, payload);
    assert(js_get_slot(args, SLOT_ARGUMENTS_OBJECT) == payload);
    js_set_slot(args, SLOT_ARGUMENTS_OBJECT, Ant_Value_True);
    assert(js_get_slot(args, SLOT_ARGUMENTS_OBJECT) == Ant_Value_True);
    GC_ROOT_RESTORE(js, roots);
  }
  Ant_Destroy(js);
  puts("PASS compact arguments capacity, growth and inline strict marker");
}
