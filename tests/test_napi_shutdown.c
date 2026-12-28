#include "ant.h"
#include "bootstrap.h"
#include "gc.h"
#include "internal.h"
#include "modules/napi.h"
#include "reactor.h"
#include <assert.h>
#include <string.h>
#include <uv.h>

extern napi_status node_api_post_finalizer(node_api_basic_env, napi_finalize, void *, void *);
extern napi_status napi_add_env_cleanup_hook(node_api_basic_env, napi_cleanup_hook, void *);
extern napi_status napi_add_async_cleanup_hook(node_api_basic_env, napi_async_cleanup_hook, void *, napi_async_cleanup_hook_handle *);
extern napi_status napi_remove_async_cleanup_hook(napi_async_cleanup_hook_handle);
extern napi_status napi_get_uv_event_loop(node_api_basic_env, uv_loop_t **);
extern napi_status napi_get_last_error_info(node_api_basic_env, const napi_extended_error_info **);
extern napi_status napi_create_async_work(napi_env, napi_value, napi_value, napi_async_execute_callback,
                                         napi_async_complete_callback, void *, napi_async_work *);
extern napi_status napi_queue_async_work(node_api_basic_env, napi_async_work);
extern napi_status napi_delete_async_work(napi_env, napi_async_work);
extern napi_status napi_cancel_async_work(node_api_basic_env, napi_async_work);
extern napi_status napi_create_threadsafe_function(napi_env, napi_value, napi_value, napi_value, size_t, size_t, void *,
                                                  napi_finalize, void *, napi_threadsafe_function_call_js, napi_threadsafe_function *);
extern napi_status napi_call_threadsafe_function(napi_threadsafe_function, void *, napi_threadsafe_function_call_mode);
extern napi_status napi_release_threadsafe_function(napi_threadsafe_function, napi_threadsafe_function_release_mode);
extern napi_status napi_acquire_threadsafe_function(napi_threadsafe_function);
extern napi_status napi_get_threadsafe_function_context(napi_threadsafe_function, void **);
extern napi_status napi_unref_threadsafe_function(node_api_basic_env, napi_threadsafe_function);
extern napi_status napi_create_object(napi_env, napi_value *);
extern napi_status napi_get_global(napi_env, napi_value *);
extern napi_status napi_set_named_property(napi_env, napi_value, const char *, napi_value);
extern napi_status napi_set_instance_data(napi_env, void *, node_api_basic_finalize, void *);
extern napi_status napi_get_instance_data(napi_env, void **);
extern napi_status napi_create_external_arraybuffer(napi_env, void *, size_t, node_api_basic_finalize, void *, napi_value *);
extern napi_status napi_is_exception_pending(napi_env, bool *);
extern napi_status napi_create_string_utf8(napi_env, const char *, size_t, napi_value *);
extern napi_status napi_run_script(napi_env, napi_value, napi_value *);
extern napi_status napi_get_value_int32(napi_env, napi_value, int32_t *);
extern napi_status napi_create_external(napi_env, void *, node_api_basic_finalize, void *, napi_value *);
extern napi_status napi_wrap(napi_env, napi_value, void *, node_api_basic_finalize, void *, napi_ref *);
extern napi_status napi_add_finalizer(napi_env, napi_value, void *, node_api_basic_finalize, void *, napi_ref *);
extern napi_status napi_remove_wrap(napi_env, napi_value, void **);
extern napi_status napi_delete_reference(node_api_basic_env, napi_ref);
extern napi_status napi_open_handle_scope(napi_env, napi_handle_scope *);
extern napi_status napi_close_handle_scope(napi_env, napi_handle_scope);

static const napi_value empty = {0};

typedef struct {
  uv_loop_t *loop;
  napi_env env;
  napi_async_work running, waiting, idle;
  uv_sem_t started, resume;
  uv_timer_t timer;
  napi_async_cleanup_hook_handle hook;
  bool posted, completed, cancelled, cleaned;
} shutdown_t;

static void execute(napi_env env, void *data) {
  shutdown_t *state = data;
  uv_sem_post(&state->started);
  uv_sem_wait(&state->resume);
}

static void complete(napi_env env, napi_status status, void *data) {
  shutdown_t *state = data;
  assert(status == napi_ok && !state->completed);
  uv_loop_t *loop;
  assert(napi_get_uv_event_loop(env, &loop) == napi_ok && loop == state->loop && loop->data);
  assert(napi_queue_async_work(env, state->running) == napi_closing);
  assert(napi_delete_async_work(env, state->running) == napi_ok);
  state->completed = true;
}

static void never_execute(napi_env env, void *data) {
  assert(false);
}

static void cancelled(napi_env env, napi_status status, void *data) {
  shutdown_t *state = data;
  assert(status == napi_cancelled && !state->cancelled);
  assert(napi_delete_async_work(env, state->waiting) == napi_ok);
  state->cancelled = true;
}

static void late_submit(napi_env env, void *data, void *hint) {
  shutdown_t *state = data;
  napi_async_work other;
  assert(napi_create_async_work(env, empty, empty, execute, complete, state, &other) == napi_closing);
  assert(napi_queue_async_work(env, state->idle) == napi_closing);
  const napi_extended_error_info *error;
  assert(napi_get_last_error_info(env, &error) == napi_ok && error->error_code == napi_closing);
  assert(napi_delete_async_work(env, state->idle) == napi_ok);
  assert(napi_get_last_error_info(env, &error) == napi_ok && error->error_code == napi_ok);
  assert(strcmp(error->error_message, "ok") == 0);
  state->posted = true;
}

static void cleanup_finished(uv_handle_t *handle) {
  shutdown_t *state = handle->data;
  uv_loop_t *loop;
  assert(napi_get_uv_event_loop(state->env, &loop) == napi_ok && loop == state->loop && loop->data);
  assert(napi_remove_async_cleanup_hook(state->hook) == napi_ok);
  state->cleaned = true;
  if (state->running) uv_sem_post(&state->resume);
}

static void finish_timer(uv_timer_t *timer) {
  uv_close((uv_handle_t *)timer, cleanup_finished);
}

static void async_cleanup(napi_async_cleanup_hook_handle hook, void *data) {
  shutdown_t *state = data;
  assert(!state->running || state->posted);
  assert(napi_add_async_cleanup_hook(state->env, async_cleanup, state, NULL) == napi_closing);
  state->hook = hook;
  assert(uv_timer_init(state->loop, &state->timer) == 0);
  state->timer.data = state;
  assert(uv_timer_start(&state->timer, finish_timer, 5, 0) == 0);
  uv_unref((uv_handle_t *)&state->timer);
}

static void host_execute(uv_work_t *req) {
  uv_sem_wait(req->data);
}

static void host_complete(uv_work_t *req, int status) {
  assert(status == 0 && !req->loop->data);
  req->data = NULL;
}

static void finish_before_poll(uv_prepare_t *prepare) {
  assert(uv_prepare_stop(prepare) == 0);
  assert(napi_remove_async_cleanup_hook(prepare->data) == napi_ok);
  prepare->data = NULL;
}

static void prepare_cleanup(napi_async_cleanup_hook_handle hook, void *data) {
  uv_prepare_t *prepare = data;
  prepare->data = hook;
  assert(uv_prepare_start(prepare, finish_before_poll) == 0);
}

static void remove_on_worker(void *data) {
  assert(napi_remove_async_cleanup_hook(data) == napi_ok);
}

static void worker_cleanup(napi_async_cleanup_hook_handle hook, void *data) {
  assert(uv_thread_create(data, remove_on_worker, hook) == 0);
}

static void test_cleanup_on_workers(uv_loop_t *host) {
  ant_t *js = Ant_Create(&(ant_isolate_options_t){ .loop = host, .stack_base = __builtin_frame_address(0) });
  assert(js && ant_bootstrap_bare(js));
  uv_thread_t workers[4];
  for (size_t i = 0; i < 4; i++)
    assert(napi_add_async_cleanup_hook(Ant_Napi_CreateEnv(js), worker_cleanup, &workers[i], NULL) == napi_ok);
  Ant_Destroy(js);
  for (size_t i = 0; i < 4; i++) assert(uv_thread_join(&workers[i]) == 0);
  assert(!host->data && !uv_loop_alive(host));
}

static void test_cleanup_before_poll(uv_loop_t *host) {
  ant_t *js = Ant_Create(&(ant_isolate_options_t){ .loop = host, .stack_base = __builtin_frame_address(0) });
  assert(js && ant_bootstrap_bare(js));
  uv_prepare_t prepare;
  assert(uv_prepare_init(host, &prepare) == 0);
  uv_unref((uv_handle_t *)&prepare);
  assert(napi_add_async_cleanup_hook(Ant_Napi_CreateEnv(js), prepare_cleanup, &prepare, NULL) == napi_ok);
  // Nothing else is scheduled to wake the host after the prepare callback.
  Ant_Destroy(js);
  assert(!prepare.data && !uv_is_active((uv_handle_t *)&prepare));
  uv_close((uv_handle_t *)&prepare, NULL);
  assert(uv_run(host, UV_RUN_DEFAULT) == 0);
}

static void test_async_shutdown(uv_loop_t *host, bool with_work) {
  ant_t *js = Ant_Create(&(ant_isolate_options_t){ .loop = host, .stack_base = __builtin_frame_address(0) });
  assert(js && ant_bootstrap_bare(js));
  napi_env env = Ant_Napi_CreateEnv(js);
  shutdown_t state = { .env = env };
  assert(napi_get_uv_event_loop(env, &state.loop) == napi_ok);
  assert(napi_add_async_cleanup_hook(env, async_cleanup, &state, NULL) == napi_ok);

  uv_sem_t host_resume;
  uv_work_t unrelated = { .data = &host_resume };
  if (with_work) {
    assert(uv_sem_init(&state.started, 0) == 0 && uv_sem_init(&state.resume, 0) == 0);
    assert(napi_create_async_work(env, empty, empty, execute, complete, &state, &state.running) == napi_ok);
    assert(napi_create_async_work(env, empty, empty, execute, complete, &state, &state.idle) == napi_ok);
    assert(napi_cancel_async_work(env, state.idle) == napi_invalid_arg);
    assert(napi_queue_async_work(env, state.running) == napi_ok);
    uv_sem_wait(&state.started);
    assert(node_api_post_finalizer(env, late_submit, &state, NULL) == napi_ok);
    if (host) {
      // This request cannot finish until Ant_Destroy returns.
      assert(uv_sem_init(&host_resume, 0) == 0);
      assert(uv_queue_work(host, &unrelated, host_execute, host_complete) == 0);
    }
    // The sole worker is blocked until the async cleanup hook completes.
    assert(napi_create_async_work(env, empty, empty, never_execute, cancelled, &state, &state.waiting) == napi_ok);
    assert(napi_queue_async_work(env, state.waiting) == napi_ok);
  }
  uv_stop(state.loop);
  Ant_Destroy(js);
  assert(state.cleaned && state.completed == with_work && state.cancelled == with_work);
  if (with_work) {
    uv_sem_destroy(&state.started);
    uv_sem_destroy(&state.resume);
    if (host) {
      assert(unrelated.data && !host->data);
      uv_sem_post(&host_resume);
      assert(uv_run(host, UV_RUN_DEFAULT) == 0 && !unrelated.data);
      uv_sem_destroy(&host_resume);
    }
  }
}

typedef struct {
  napi_threadsafe_function func;
  int delivered, discarded, finalized;
  bool destroying;
  uv_sem_t started;
} queue_t;

static void blocked_producer(void *data) {
  queue_t *q = data;
  uv_sem_post(&q->started);
  assert(napi_call_threadsafe_function(q->func, NULL, napi_tsfn_blocking) == napi_closing);
}

static void dispatch(napi_env env, napi_value callback, void *context, void *data) {
  queue_t *queue = context;
  assert(data == queue && !queue->finalized);
  if (env) queue->delivered++;
  else {
    assert(!callback.bits);
    queue->discarded++;
  }
}

static void unexpected_hook(void *data) {
  assert(false);
}

static void finalized(napi_env env, void *data, void *context) {
  queue_t *queue = context;
  queue->finalized++;
  if (queue->destroying) {
    napi_threadsafe_function late;
    assert(napi_add_env_cleanup_hook(env, unexpected_hook, NULL) == napi_closing);
    assert(napi_create_threadsafe_function(env, empty, empty, empty, 0, 1, NULL, NULL, NULL, dispatch, &late) == napi_closing);
  }
}

static void test_threadsafe_shutdown(uv_loop_t *host) {
  ant_t *js = Ant_Create(&(ant_isolate_options_t){ .loop = host, .stack_base = __builtin_frame_address(0) });
  assert(js && ant_bootstrap_bare(js));
  napi_env env = Ant_Napi_CreateEnv(js);
  queue_t normal = {0}, aborted = {0}, late = { .destroying = true };
  queue_t *queues[] = { &normal, &aborted, &late };
  for (size_t i = 0; i < 3; i++) {
    queue_t *q = queues[i];
    assert(napi_create_threadsafe_function(env, empty, empty, empty, 1, 1, NULL, finalized, q, dispatch, &q->func) == napi_ok);
  }

  assert(napi_call_threadsafe_function(normal.func, &normal, napi_tsfn_nonblocking) == napi_ok);
  assert(napi_release_threadsafe_function(normal.func, napi_tsfn_release) == napi_ok);
  assert(napi_acquire_threadsafe_function(aborted.func) == napi_ok);
  assert(napi_call_threadsafe_function(aborted.func, &aborted, napi_tsfn_nonblocking) == napi_ok);
  assert(napi_release_threadsafe_function(aborted.func, napi_tsfn_abort) == napi_ok);
  void *context = NULL;
  assert(napi_get_threadsafe_function_context(aborted.func, &context) == napi_ok && context == &aborted);
  uv_run(host, UV_RUN_NOWAIT);
  assert(normal.delivered == 1 && normal.finalized == 1);
  assert(aborted.discarded == 1 && !aborted.delivered && aborted.finalized == 1);
  assert(napi_call_threadsafe_function(aborted.func, NULL, napi_tsfn_nonblocking) == napi_closing);
  uv_run(host, UV_RUN_NOWAIT);
  assert(aborted.finalized == 1);

  assert(napi_unref_threadsafe_function(env, late.func) == napi_ok);
  assert(napi_call_threadsafe_function(late.func, &late, napi_tsfn_nonblocking) == napi_ok);
  assert(napi_call_threadsafe_function(late.func, NULL, napi_tsfn_nonblocking) == napi_queue_full);
  assert(napi_call_threadsafe_function(late.func, NULL, napi_tsfn_blocking) == napi_queue_full);
  assert(napi_acquire_threadsafe_function(late.func) == napi_ok);
  uv_thread_t producer;
  assert(uv_sem_init(&late.started, 0) == 0);
  assert(uv_thread_create(&producer, blocked_producer, &late) == 0);
  uv_sem_wait(&late.started);
  Ant_Destroy(js);
  assert(uv_thread_join(&producer) == 0);
  uv_sem_destroy(&late.started);
  assert(late.discarded == 1 && !late.delivered && late.finalized == 1);
  assert(napi_call_threadsafe_function(late.func, NULL, napi_tsfn_nonblocking) == napi_closing);
  assert(!host->data && !uv_loop_alive(host));
}

static void count_release(napi_env env, void *data, void *hint) {
  (*(int *)data)++;
  if (hint) assert(napi_delete_reference(env, *(napi_ref *)hint) == napi_ok);
}

static void create_temporary(napi_env env, void *data, void *hint) {
  napi_value temporary;
  assert(napi_create_external(env, data, count_release, NULL, &temporary) == napi_ok);
}

typedef struct {
  ant_t *js;
  napi_value other;
  int calls, removed;
} finalizer_state_t;

static void reenter(napi_env env, void *data, void *hint) {
  finalizer_state_t *state = data;
  assert(!state->js->gc_running && state->js->vm);
  if (state->other.bits) {
    void *unwrapped;
    assert(napi_remove_wrap(env, state->other, &unwrapped) == napi_ok && unwrapped == &state->removed);
    state->other = empty;
  }
  napi_value object, script, result;
  int32_t answer;
  assert(napi_create_object(env, &object) == napi_ok);
  assert(napi_create_string_utf8(env, "(() => 42)()", NAPI_AUTO_LENGTH, &script) == napi_ok);
  assert(napi_run_script(env, script, &result) == napi_ok);
  assert(napi_get_value_int32(env, result, &answer) == napi_ok && answer == 42);
  state->calls++;
  gc_run(state->js);
}

static void test_reentrant_finalizers(void) {
  ant_t *js = Ant_Create(NULL);
  assert(js && ant_bootstrap_bare(js));
  js_setstackbase(js, NULL);
  napi_env env = Ant_Napi_CreateEnv(js);
  finalizer_state_t state = { .js = js };
  assert(napi_create_object(env, &state.other) == napi_ok);
  napi_handle_scope scope;
  napi_value target;
  assert(napi_open_handle_scope(env, &scope) == napi_ok);
  assert(napi_create_external(env, &state, reenter, NULL, &target) == napi_ok);
  assert(napi_wrap(env, target, &state, reenter, NULL, NULL) == napi_ok);
  assert(napi_add_finalizer(env, target, &state, reenter, NULL, NULL) == napi_ok);
  assert(napi_wrap(env, state.other, &state.removed, count_release, NULL, NULL) == napi_ok);
  assert(napi_close_handle_scope(env, scope) == napi_ok);
  gc_run_minor(js);
  gc_run(js);
  assert(!state.calls);
  ant_uv_run(js, UV_RUN_NOWAIT);
  assert(state.calls == 3 && !state.removed);

  assert(napi_open_handle_scope(env, &scope) == napi_ok);
  assert(napi_create_external(env, &state, reenter, NULL, &target) == napi_ok);
  assert(napi_close_handle_scope(env, scope) == napi_ok);
  gc_run(js);
  assert(napi_create_object(env, &target) == napi_ok);
  assert(napi_wrap(env, target, &state, reenter, NULL, NULL) == napi_ok);
  assert(state.calls == 3);
  Ant_Destroy(js);
  assert(state.calls == 5 && !state.removed);
}

typedef struct {
  napi_threadsafe_function func;
  uv_sem_t started, stop;
  _Atomic bool finalized;
  bool completed;
} late_user_t;

static void use_during_shutdown(napi_env env, void *data) {
  late_user_t *user = data;
  uv_sem_post(&user->started);
  uv_sem_wait(&user->stop);
  for (int i = 0; i < 50; i++) {
    assert(napi_call_threadsafe_function(user->func, NULL, napi_tsfn_nonblocking) == napi_closing);
    assert(!user->finalized);
    uv_sleep(1);
  }
}

static void late_user_completed(napi_env env, napi_status status, void *data) {
  late_user_t *user = data;
  assert(status == napi_ok && !user->finalized);
  assert(napi_release_threadsafe_function(user->func, napi_tsfn_release) == napi_ok);
  user->completed = true;
}

static void late_user_finalized(napi_env env, void *data, void *context) {
  late_user_t *user = context;
  assert(user->completed && !user->finalized);
  user->finalized = true;
}

static void stop_late_user(void *data) {
  uv_sem_post(&((late_user_t *)data)->stop);
}

static void test_late_user_shutdown(void) {
  ant_t *js = Ant_Create(NULL);
  assert(js && ant_bootstrap_bare(js));
  napi_env env = Ant_Napi_CreateEnv(js);
  late_user_t user = {0};
  napi_async_work work;
  assert(uv_sem_init(&user.started, 0) == 0 && uv_sem_init(&user.stop, 0) == 0);
  assert(napi_create_threadsafe_function(env, empty, empty, empty, 0, 1, NULL, late_user_finalized, &user, dispatch, &user.func) == napi_ok);
  assert(napi_create_async_work(env, empty, empty, use_during_shutdown, late_user_completed, &user, &work) == napi_ok);
  assert(napi_add_env_cleanup_hook(env, stop_late_user, &user) == napi_ok);
  assert(napi_queue_async_work(env, work) == napi_ok);
  uv_sem_wait(&user.started);
  Ant_Destroy(js);
  assert(user.completed && user.finalized);
  uv_sem_destroy(&user.started);
  uv_sem_destroy(&user.stop);
}

typedef struct {
  ant_t *js;
  int buffers;
  bool finalized;
} teardown_t;

static void finish_buffer(napi_env env, void *data, void *hint) {
  teardown_t *state = NULL;
  assert(napi_get_instance_data(env, (void **)&state) == napi_ok && state && !state->finalized);
  assert(state->js->vm);
  napi_value script, result;
  int32_t length;
  assert(napi_create_string_utf8(env, "bytes.length + kept.byteLength", NAPI_AUTO_LENGTH, &script) == napi_ok);
  assert(napi_run_script(env, script, &result) == napi_ok);
  assert(napi_get_value_int32(env, result, &length) == napi_ok && length == 0);
  assert(napi_create_external_arraybuffer(env, data, 1, finish_buffer, NULL, &result) == napi_closing);
  state->buffers++;
}

static void finish_instance(napi_env env, void *data, void *hint) {
  teardown_t *state = data;
  assert(state->buffers == 2);
  state->finalized = true;
}

static void test_external_buffer_teardown(void) {
  static unsigned char bytes[2][64];
  ant_t *js = Ant_Create(NULL);
  assert(js && ant_bootstrap_bare(js));
  napi_env env = Ant_Napi_CreateEnv(js);
  teardown_t state = { .js = js };
  napi_value global, buffer, script, result;
  assert(napi_set_instance_data(env, &state, finish_instance, NULL) == napi_ok);
  assert(napi_get_global(env, &global) == napi_ok);
  for (int i = 0; i < 2; i++) {
    assert(napi_create_external_arraybuffer(env, bytes[i], sizeof(bytes[i]), finish_buffer, NULL, &buffer) == napi_ok);
    assert(napi_set_named_property(env, global, i ? "kept" : "viewed", buffer) == napi_ok);
  }
  assert(napi_create_string_utf8(env, "globalThis.bytes = new Uint8Array(viewed)", NAPI_AUTO_LENGTH, &script) == napi_ok);
  assert(napi_run_script(env, script, &result) == napi_ok);
  Ant_Destroy(js);
  assert(state.buffers == 2 && state.finalized);
}

static int uncaught;

static bool on_uncaught(ant_t *js, ant_value_t promise, ant_value_t reason) {
  assert(is_object_type(reason));
  uncaught++;
  return true;
}

static void throwing(napi_env env, void *data, void *hint) {
  napi_value script, result;
  assert(napi_create_string_utf8(env, "throw new Error('finalizer')", NAPI_AUTO_LENGTH, &script) == napi_ok);
  assert(napi_run_script(env, script, &result) == napi_pending_exception);
  (*(int *)data)++;
}

static void throwing_dispatch(napi_env env, napi_value callback, void *context, void *data) {
  throwing(env, context, NULL);
}

static void run_nothing(napi_env env, void *data) {}

static void throwing_complete(napi_env env, napi_status status, void *data) {
  throwing(env, data, NULL);
}

static void test_throwing_callbacks(void) {
  ant_t *js = Ant_Create(NULL);
  assert(js && ant_bootstrap_bare(js));
  js->uncaught_hook = on_uncaught;
  uncaught = 0;
  napi_env env = Ant_Napi_CreateEnv(js);
  int calls = 0, quiet = 0;
  napi_threadsafe_function func;
  assert(napi_create_threadsafe_function(env, empty, empty, empty, 0, 1, NULL, NULL, &calls, throwing_dispatch, &func) == napi_ok);
  for (int i = 0; i < 2; i++) assert(napi_call_threadsafe_function(func, NULL, napi_tsfn_nonblocking) == napi_ok);
  assert(napi_release_threadsafe_function(func, napi_tsfn_release) == napi_ok);
  napi_async_work work;
  assert(napi_create_async_work(env, empty, empty, run_nothing, throwing_complete, &calls, &work) == napi_ok);
  assert(napi_queue_async_work(env, work) == napi_ok);
  while (calls < 3) ant_uv_run(js, UV_RUN_ONCE);
  assert(node_api_post_finalizer(env, count_release, &quiet, NULL) == napi_ok);
  ant_uv_run(js, UV_RUN_NOWAIT);
  assert(quiet == 1 && uncaught == 3);
  Ant_Destroy(js);
}

static void test_throwing_finalizers(void) {
  ant_t *js = Ant_Create(NULL);
  assert(js && ant_bootstrap_bare(js));
  js_setstackbase(js, NULL);
  js->uncaught_hook = on_uncaught;
  uncaught = 0;
  napi_env env = Ant_Napi_CreateEnv(js);
  int calls = 0;
  napi_value object;
  napi_handle_scope scope;
  assert(napi_open_handle_scope(env, &scope) == napi_ok);
  assert(napi_create_external(env, &calls, throwing, NULL, &object) == napi_ok);
  assert(napi_wrap(env, object, &calls, throwing, NULL, NULL) == napi_ok);
  assert(napi_close_handle_scope(env, scope) == napi_ok);
  assert(node_api_post_finalizer(env, throwing, &calls, NULL) == napi_ok);
  gc_run(js);
  ant_uv_run(js, UV_RUN_NOWAIT);
  assert(calls == 3 && uncaught == 3);
  napi_threadsafe_function func;
  assert(napi_create_threadsafe_function(env, empty, empty, empty, 0, 1, &calls, throwing, NULL, dispatch, &func) == napi_ok);
  assert(napi_release_threadsafe_function(func, napi_tsfn_abort) == napi_ok);
  ant_uv_run(js, UV_RUN_NOWAIT);
  assert(calls == 4 && uncaught == 4);
  bool pending = true;
  assert(napi_is_exception_pending(env, &pending) == napi_ok && !pending);

  assert(napi_create_external(env, &calls, throwing, NULL, &object) == napi_ok);
  Ant_Destroy(js);
  assert(calls == 5 && uncaught == 4);
}

static void test_native_finalizers(void) {
  ant_t *js = Ant_Create(NULL);
  assert(js && ant_bootstrap_bare(js));
  js_setstackbase(js, NULL);
  napi_env env = Ant_Napi_CreateEnv(js);
  uv_loop_t *loop;
  assert(napi_get_uv_event_loop(env, &loop) == napi_ok);
  int temporary = 0;
  assert(node_api_post_finalizer(env, create_temporary, &temporary, NULL) == napi_ok);
  uv_run(loop, UV_RUN_NOWAIT);
  gc_run(js);
  assert(temporary == 0);
  uv_run(loop, UV_RUN_NOWAIT);
  assert(temporary == 1);
  int ext = 0, wrapped = 0, removed = 0, first = 0, second = 0;
  napi_value object;
  napi_handle_scope scope;
  napi_ref weak;
  assert(napi_open_handle_scope(env, &scope) == napi_ok);
  assert(napi_create_external(env, &ext, count_release, NULL, &object) == napi_ok);
  assert(napi_wrap(env, object, &removed, count_release, NULL, NULL) == napi_ok);
  assert(napi_add_finalizer(env, object, &first, count_release, &weak, &weak) == napi_ok);
  assert(napi_add_finalizer(env, object, &second, count_release, NULL, NULL) == napi_ok);
  assert(napi_remove_wrap(env, object, NULL) == napi_ok);
  gc_run(js);
  assert(!ext && !first && !second && !removed);
  assert(napi_close_handle_scope(env, scope) == napi_ok);
  gc_run(js);
  assert(!ext && !first && !second && !removed);
  uv_run(loop, UV_RUN_NOWAIT);
  assert(ext == 1 && first == 1 && second == 1 && !removed);

  assert(napi_create_external(env, &ext, count_release, NULL, &object) == napi_ok);
  assert(napi_wrap(env, object, &wrapped, count_release, &weak, &weak) == napi_ok);
  assert(napi_wrap(env, object, &removed, count_release, NULL, NULL) == napi_invalid_arg);
  Ant_Destroy(js);
  assert(ext == 2 && wrapped == 1 && !removed && first == 1 && second == 1);
}

int main(void) {
  assert(uv_os_setenv("UV_THREADPOOL_SIZE", "1") == 0);
  uv_loop_t loop = {0};
  assert(uv_loop_init(&loop) == 0);
  test_cleanup_before_poll(&loop);
  test_cleanup_on_workers(&loop);
  test_async_shutdown(&loop, true);
  test_async_shutdown(&loop, false);
  test_async_shutdown(NULL, true);
  test_threadsafe_shutdown(&loop);
  assert(uv_loop_close(&loop) == 0);
  test_native_finalizers();
  test_reentrant_finalizers();
  test_throwing_callbacks();
  test_throwing_finalizers();
  test_late_user_shutdown();
  test_external_buffer_teardown();
  return 0;
}
