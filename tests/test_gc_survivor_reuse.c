#include "internal.h"
#include "gc.h"
#include "gc/objects.h"
#include "gc/roots.h"
#include <assert.h>
#include <stdio.h>

static void minors_between_majors(ant_t *js, unsigned gap) {
  GC_ROOT_SAVE(roots, js);
  ant_value_t root = Ant_Object_CreateBare(js);
  GC_ROOT_PIN(js, root);
  ant_value_t parents = Ant_Array_Create(js);
  js_set(js, root, "parents", parents);
  gc_run(js);

  for (unsigned i = 0; i < gap; i++) {
    ant_value_t parent = Ant_Object_CreateBare(js);
    js_arr_push(js, parents, parent);
    gc_run_minor(js);
    js_set(js, parent, "child", Ant_Object_CreateBare(js));
  }

  gc_run(js);
  assert(gc_obj_is_marked(js, js_obj_ptr(root)));
  assert(gc_obj_is_marked(js, js_obj_ptr(parents)));
  for (unsigned i = 0; i < gap; i++) {
    ant_value_t parent = js_arr_get(js, parents, i);
    ant_value_t child = js_get(js, parent, "child");
    assert(gc_obj_is_marked(js, js_obj_ptr(parent)));
    assert(is_object_type(child) && gc_obj_is_marked(js, js_obj_ptr(child)));
  }
  GC_ROOT_RESTORE(js, roots);
}

static void pinned_graph(ant_t *js) {
  GC_ROOT_SAVE(roots, js);
  ant_value_t holder = Ant_Object_CreateBare(js);
  GC_ROOT_PIN(js, holder);
  ant_value_t permanent = Ant_Object_CreateBare(js);
  js_set(js, holder, "permanent", permanent);
  gc_run(js);

  js_set(js, holder, "permanent", Ant_Value_Undefined);
  gc_pin_existing_objects(js);

  for (unsigned n = 0; n < 32; n++) {
    if (n % 10 == 9) gc_run(js);
    else gc_run_minor(js);
  }

  ant_value_t child = Ant_Object_CreateBare(js);
  js_set(js, permanent, "child", child);
  js_set(js, holder, "permanent", permanent);
  gc_run(js);
  assert(gc_obj_is_marked(js, js_obj_ptr(child)));
  GC_ROOT_RESTORE(js, roots);
}

static void pinned_root(ant_t *js) {
  GC_ROOT_SAVE(roots, js);
  ant_value_t pinned = Ant_Object_CreateBare(js);
  assert(gc_pin_permanent(js, pinned));
  gc_run(js);
  gc_run(js);

  for (unsigned i = 0; i < 32; i++) gc_run_minor(js);

  ant_value_t child = Ant_Object_CreateBare(js);
  js_set(js, pinned, "child", child);
  gc_run(js);
  assert(gc_obj_is_marked(js, js_obj_ptr(child)));
  GC_ROOT_RESTORE(js, roots);
}

static void reuse_around_survivors(ant_t *js, uint8_t slots) {
  GC_ROOT_SAVE(roots, js);
  ant_value_t kept[9];
  for (unsigned i = 0; i < 9 * 64; i++) {
    ant_value_t value = js_obj_from_ptr(obj_alloc(js, kTypeObject, slots));
    if (i % 64 != 31) continue;
    unsigned index = i / 64;
    kept[index] = value;
    GC_ROOT_PIN(js, kept[index]);
    js_set(js, value, "id", Ant_Value_FromNumber(index));
  }
  for (unsigned round = 0; round < 4; round++) {
    if (round & 1) gc_run(js);
    else gc_run_minor(js);
    for (unsigned i = 0; i < 2048; i++) {
      ant_value_t value = js_obj_from_ptr(obj_alloc(js, kTypeObject, slots));
      js_set(js, value, "id", Ant_Value_FromNumber(999));
    }
    for (unsigned i = 0; i < 9; i++) {
      ant_value_t id = js_get(js, kept[i], "id");
      assert(vtype(id) == kTypeNumber && Ant_Value_AsNumberUnchecked(id) == i);
    }
  }
  GC_ROOT_RESTORE(js, roots);
}

int main(void) {
  ant_t *js = Ant_Create(nullptr);
  assert(js);
  js_setstackbase(js, NULL);

  minors_between_majors(js, 1);
  minors_between_majors(js, 64);

  reuse_around_survivors(js, ANT_INOBJ_BASE_SLOTS);
  reuse_around_survivors(js, ANT_INOBJ_WIDE_SLOTS);
  reuse_around_survivors(js, ANT_INOBJ_MEDIUM_SLOTS);
  reuse_around_survivors(js, ANT_INOBJ_LARGE_SLOTS);
  pinned_graph(js);
  pinned_root(js);

  Ant_Destroy(js);
  puts("PASS ordinary and pinned object graphs survive repeated minor and major collections");
}
