#include "ant.h"
#include "bootstrap.h"
#include "cfunc.h"
#include "gc/uv.h"
#include "modules/napi.h"
#include "reactor.h"
#include "silver/call.h"
#include <assert.h>
#include <uv.h>

extern napi_status node_api_post_finalizer(node_api_basic_env, napi_finalize, void *, void *);
extern napi_status napi_add_env_cleanup_hook(node_api_basic_env, napi_cleanup_hook, void *);
extern napi_status napi_set_instance_data(napi_env, void *, node_api_basic_finalize, void *);
extern napi_status napi_create_external_arraybuffer(napi_env, void *, size_t, node_api_basic_finalize, void *, napi_value *);

static void count_post(napi_env env, void *data, void *hint) {
  (*(int *)hint)++;
}

static void post_next_turn(napi_env env, void *data, void *hint) {
  (*(int *)hint)++;
  assert(node_api_post_finalizer(env, count_post, NULL, hint) == napi_ok);
}

static void try_late_post(napi_env env, void *data, void *hint) {
  (*(int *)hint)++;
  assert(node_api_post_finalizer(env, count_post, NULL, hint) == napi_closing);
}

static void check_posts_before_cleanup(void *data) {
  assert(*(int *)data == 2);
}

static void test_finalizer_shutdown(uv_loop_t *host) {
  ant_t *js = Ant_Create(&(ant_isolate_options_t){ .loop = host, .stack_base = __builtin_frame_address(0) });
  assert(js && ant_bootstrap_bare(js));
  napi_env env = Ant_Napi_GetEnv(js);
  int turns = 0;
  assert(node_api_post_finalizer(env, post_next_turn, NULL, &turns) == napi_ok);
  uv_run(host, UV_RUN_NOWAIT);
  assert(turns == 1);
  uv_run(host, UV_RUN_NOWAIT);
  assert(turns == 2);

  int queued = 0, instance = 0, buffer = 0;
  unsigned char bytes[16] = {0};
  napi_value value;
  assert(napi_set_instance_data(env, NULL, try_late_post, &instance) == napi_ok);
  assert(napi_create_external_arraybuffer(env, bytes, sizeof(bytes), try_late_post, &buffer, &value) == napi_ok);
  assert(napi_add_env_cleanup_hook(env, check_posts_before_cleanup, &queued) == napi_ok);
  assert(node_api_post_finalizer(env, try_late_post, NULL, &queued) == napi_ok);
  assert(node_api_post_finalizer(env, count_post, NULL, &queued) == napi_ok);
  assert(queued == 0);

  uv_stop(host);
  Ant_Destroy(js);
  assert(turns == 2 && queued == 2 && instance == 1 && buffer == 1);
  assert(!host->data && !uv_loop_alive(host));
  assert(uv_run(host, UV_RUN_NOWAIT) == 0);
  assert(queued == 2 && instance == 1 && buffer == 1);
}

#ifndef _WIN32
#include "fixtures/foreign-frames/frame_pointer.h"

static void reenter(void *data) {
  ant_t *js = data;
  ant_value_t fn = js_get(js, js_glob(js), "capture");
  assert(!is_err(sv_call_value(js, fn, Ant_Value_Undefined, NULL, 0)));
}

static void on_idle(uv_idle_t *idle) {
  GC_UV_CALLBACK(idle);
  ant_t *js = idle->loop->data;
  assert(js->uv_segs->hi == js->uv_run_sp && js->uv_segs->lo < js->uv_segs->hi);
  call_with_frame_pointer(reenter, js, 0);
}

static ant_value_t poll_once(ant_params_t) {
  ant_uv_run(js->loop, UV_RUN_NOWAIT);
  return Ant_Value_Undefined;
}

static void on_posted_finalize(napi_env env, void *data, void *hint) {
  call_with_frame_pointer(reenter, data, 0);
}

static ant_value_t poll_host_once(ant_params_t) {
  assert(node_api_post_finalizer(Ant_Napi_GetEnv(js), on_posted_finalize, js, NULL) == napi_ok);
  // An embedder can drive its own loop without ant_uv_run's outer record.
  uv_run(js->loop, UV_RUN_NOWAIT);
  return Ant_Value_Undefined;
}

static void check_stack(ant_t *js, ant_value_t poll) {
  js_set(js, js_glob(js), "pollOnce", poll);
  static const char source[] =
    "(() => {"
    "let stack = '', ready = false;"
    "globalThis.capture = () => { if (ready) stack = new Error().stack; };"
    "function inner(i) { pollOnce(); return i; }"
    "function outer(i) { return inner(i) + 1; }"
    "for (let i = 0; i < 6000; i++) outer(i);"
    "ready = true; outer(0);"
    "return stack.includes('at inner (') && stack.includes('at outer (');"
    "})()";
  assert(js_eval_bytecode_eval(js, source, sizeof(source) - 1, false) == Ant_Value_True);
  assert(!js->uv_run_sp && !js->uv_segs && !js->foreign_calls);
}

static void test_reentry(ant_t *js) {
  assert(ant_bootstrap_bare(js));
  uv_idle_t idle;
  assert(uv_idle_init(js->loop, &idle) == 0);
  assert(uv_idle_start(&idle, on_idle) == 0);
  check_stack(js, Ant_Function_Create(poll_once));
  uv_close((uv_handle_t *)&idle, NULL);
  ant_uv_run(js->loop, UV_RUN_NOWAIT);
  check_stack(js, Ant_Function_Create(poll_host_once));
}
#endif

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

  assert(!Ant_Create(&(ant_isolate_options_t){ .loop = host }));
  assert(host->data == &sentinel);
  host->data = NULL;

  ant_t *guest = Ant_Create(&(ant_isolate_options_t){ .loop = host });
  assert(guest);
  assert(host->data == guest);
  assert(!Ant_Create(&(ant_isolate_options_t){ .loop = host }));
  assert(host->data == guest);
#ifndef _WIN32
  js_setstackbase(guest, __builtin_frame_address(0));
  test_reentry(guest);
#endif
  Ant_Destroy(guest);
  assert(!host->data);
  test_finalizer_shutdown(host);
  assert(uv_loop_close(host) == 0);
  return 0;
}
