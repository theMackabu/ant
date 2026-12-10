#include "internal.h"
#include "gc/roots.h"
#include <assert.h>
#include <stdio.h>

static ant_value_t linked_array(ant_t *js, uint32_t site) {
  ant_value_t arr = Ant_Array_CreateAtSite(js, NULL, 0, site);
  assert(!is_err(arr));
  return arr;
}

static void grow(ant_t *js, ant_value_t arr) {
  for (int i = 0; i < 6; i++) js_arr_push(js, arr, Ant_Value_FromNumber(i));
}

int main(void) {
  ant_t *js = Ant_Create(nullptr);
  assert(js);
  js_setstackbase(js, NULL);
  GC_ROOT_SAVE(roots, js);

  uint32_t live = Ant_ArraySite_Alloc(js);
  ant_value_t trained = linked_array(js, live);
  GC_ROOT_PIN(js, trained);
  grow(js, trained);
  assert(js->array_sites.entries[live].hint > ANT_ARRAY_SITE_WIDE);

  uint32_t released = Ant_ArraySite_Alloc(js);
  ant_value_t survivor = linked_array(js, released);
  GC_ROOT_PIN(js, survivor);
  Ant_ArraySite_Release(js, released);

  uint32_t reused = Ant_ArraySite_Alloc(js);
  assert(reused == released);
  grow(js, survivor);
  assert(js->array_sites.entries[reused].hint == ANT_ARRAY_SITE_WIDE);

  GC_ROOT_RESTORE(js, roots);
  Ant_Destroy(js);
  puts("PASS a link from a released array site does not train the site that reuses its id");
  return 0;
}
