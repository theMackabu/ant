#include "ant.h"
#include <assert.h>
#include <uv.h>

int main(void) {
  uv_loop_t *host = uv_default_loop();
  int sentinel;
  host->data = &sentinel;
  ant_t *left = Ant_Create(NULL);
  assert(left);
  assert(host->data == &sentinel);
  ant_t *right = Ant_Create(NULL);
  assert(right);
  assert(host->data == &sentinel);
  Ant_Destroy(left);
  assert(host->data == &sentinel);
  Ant_Destroy(right);
  assert(host->data == &sentinel);
  host->data = NULL;
  assert(uv_loop_close(host) == 0);
  return 0;
}
