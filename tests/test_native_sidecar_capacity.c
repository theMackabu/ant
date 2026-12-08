#include "ant.h"
#include "bootstrap.h"
#include "gc/roots.h"
#include "internal.h"
#include "ptr.h"

#include <assert.h>
#include <stdint.h>

int main(void) {
  volatile char anchor;
  ant_t *js = Ant_Create(NULL);
  assert(js);
  js_setstackbase(js, (void *)&anchor);
  js_setstacklimit(js, 1024 * 1024);
  assert(ant_bootstrap_bare(js));

  ant_value_t object = Ant_Object_Create(js);
  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, object);
  for (uint32_t tag = 1; tag < 1025; tag++) js_set_native(object, (void *)(uintptr_t)tag, tag);
  for (uint32_t tag = 1; tag < 130; tag++) assert(js_get_native(object, tag) == (void *)(uintptr_t)tag);
  for (uint32_t tag = 130; tag < 1025; tag++) assert(!js_get_native(object, tag));

  js_set_native(object, (void *)(uintptr_t)9001, 128);
  assert(js_get_native(object, 128) == (void *)(uintptr_t)9001);
  js_clear_native(object, 1);
  js_clear_native(object, 129);
  assert(!js_get_native(object, 1));
  assert(!js_get_native(object, 129));
  assert(js_get_native(object, 2) == (void *)(uintptr_t)2);

  js_set_native(object, (void *)(uintptr_t)130, 130);
  assert(js_get_native(object, 130) == (void *)(uintptr_t)130);
  GC_ROOT_RESTORE(js, mark);
  Ant_Destroy(js);
  return 0;
}
