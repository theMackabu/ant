// meson test -C build gc-two-isolates
#include "internal.h"
#include "gc.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void run(ant_t *js, const char *source) {
  ant_value_t result = js_eval_bytecode(js, source, strlen(source));
  assert(!is_err(result));
}

// globalThis.keep.child is an intact object whose tag is `tag`
static void check_child(ant_t *js, double tag) {
  ant_value_t keep = js_get(js, js->global, "keep");
  assert(vtype(keep) == kTypeObject);
  ant_value_t child = js_get(js, keep, "child");
  assert(vtype(child) == kTypeObject);
  assert(gc_obj_is_marked(js, js_obj_ptr(child)));
  ant_value_t value = js_get(js, child, "tag");
  assert(vtype(value) == kTypeNumber && Ant_Value_AsNumberUnchecked(value) == tag);
}

int main(void) {
  void *stack_base = __builtin_frame_address(0);
  ant_t *a = Ant_Create(nullptr);
  ant_t *b = Ant_Create(nullptr);
  assert(a && b);
  js_setstackbase(a, stack_base);
  js_setstackbase(b, stack_base);

  run(a, "globalThis.junk = [];");
  run(b, "globalThis.keep = { child: null };");
  gc_run(b);

  for (unsigned gap = 250; gap <= 258; gap++) {
    char source[96];
    snprintf(source, sizeof(source), "keep.child = { tag: %u };", gap);
    run(b, source);

    // collections in A only; B's objects must not notice
    for (unsigned i = 0; i < gap; i++) gc_run_minor(a);

    gc_run(b);
    check_child(b, gap);
  }

  Ant_Destroy(a);
  Ant_Destroy(b);
  puts("PASS collections in one isolate leave another isolate's marks alone");
}
