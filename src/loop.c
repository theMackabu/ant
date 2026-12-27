#include <stdlib.h>

#include "loop.h"
#include "reactor.h"
#include "isolate.h"

bool Ant_Loop_Init(ant_t *js) {
  if (js->loop) {
    if (js->loop->data) {
      js->loop = NULL;
      return false;
    }
  } else {
    uv_loop_t *loop = malloc(sizeof(*loop));
    if (!loop || uv_loop_init(loop) != 0) {
      free(loop);
      return false;
    }
    js->loop = loop;
    js->owns_loop = true;
  }

  js->loop->data = js;
  return true;
}

void Ant_Loop_Drain(ant_t *js) {
  uv_loop_t *loop = js->loop;
  if (!loop) return;
  for (int pass = 0; pass < 64 && uv_loop_alive(loop); pass++) ant_uv_run(loop, UV_RUN_NOWAIT);
  if (js->owns_loop) while (loop->active_reqs.count > 0) ant_uv_run(loop, UV_RUN_ONCE);
}

static void loop_close_handle(uv_handle_t *handle, void *arg) {
  if (!uv_is_closing(handle)) uv_close(handle, NULL);
}

void Ant_Loop_Destroy(ant_t *js) {
  uv_loop_t *loop = js->loop;
  if (!loop) return;
  
  loop->data = NULL;
  js->loop = NULL;
  
  if (!js->owns_loop) return;
  
  uv_walk(loop, loop_close_handle, NULL);
  while (uv_loop_close(loop) == UV_EBUSY) uv_run(loop, UV_RUN_NOWAIT);
  free(loop);
  js->owns_loop = false;
}
