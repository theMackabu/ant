#include "silver/call.h"
#include "napi_internal.h"
#include "modules/async_context.h"

struct napi_tsfn_item {
  void *data;
  struct napi_tsfn_item *next;
};

static void ThreadsafeFunction_Free(napi_threadsafe_function tsfn) {
  if (tsfn->max_queue_size) uv_cond_destroy(&tsfn->space);
  uv_mutex_destroy(&tsfn->mutex);
  free(tsfn);
}

static void ThreadsafeFunction_AbortLocked(napi_threadsafe_function tsfn) {
  tsfn->aborted = true;
  if (tsfn->max_queue_size) uv_cond_broadcast(&tsfn->space);
}

static void ThreadsafeFunction_ReleaseLocked(napi_threadsafe_function tsfn) {
  if (tsfn->thread_count) tsfn->thread_count--;
  bool last = !tsfn->thread_count;
  bool detached = !tsfn->env;
  if (!tsfn->closing && (last || tsfn->aborted)) uv_async_send(&tsfn->async);
  uv_mutex_unlock(&tsfn->mutex);
  if (last && detached) ThreadsafeFunction_Free(tsfn);
}

static void ThreadsafeFunction_Dispatch(napi_threadsafe_function tsfn, void *data, bool aborted) {
  ant_t *js = tsfn->env->js;
  if (aborted) {
    if (tsfn->call_js_cb) NAPI_CALL_ADDON(tsfn->env, tsfn->call_js_cb, NULL, (napi_value){0}, tsfn->context, data);
    return;
  }

  ant_value_t callback = tsfn->func_val;
  ant_async_scope_t scope;
  Ant_AsyncContext_EnterHost(js, &scope, js->async_context);
  if (tsfn->call_js_cb) NAPI_CALL_ADDON(tsfn->env, tsfn->call_js_cb, tsfn->env, Napi_Encode(callback), tsfn->context, data);
  else if (is_callable(callback)) sv_vm_call(js->vm, js, callback, Ant_Value_Undefined, NULL, 0, NULL, Ant_Value_Undefined);
  Ant_AsyncContext_LeaveHost(js, &scope);
}

static void ThreadsafeFunction_OnClose(uv_handle_t *handle) {
  napi_threadsafe_function tsfn = handle->data;
  napi_env env = tsfn->env;

  while (tsfn->head) {
    struct napi_tsfn_item *item = tsfn->head;
    tsfn->head = item->next;
    ThreadsafeFunction_Dispatch(tsfn, item->data, true);
    free(item);
  }
  if (tsfn->thread_finalize_cb) NAPI_CALL_ADDON(env, tsfn->thread_finalize_cb, env, tsfn->thread_finalize_data, tsfn->context);

  if (tsfn->prev) tsfn->prev->next = tsfn->next;
  else env->tsfns = tsfn->next;
  if (tsfn->next) tsfn->next->prev = tsfn->prev;

  uv_mutex_lock(&tsfn->mutex);
  tsfn->env = NULL;
  bool done = !tsfn->thread_count;
  uv_mutex_unlock(&tsfn->mutex);
  if (done) ThreadsafeFunction_Free(tsfn);
}

static void ThreadsafeFunction_CloseLocked(napi_threadsafe_function tsfn) {
  if (tsfn->closing) return;
  tsfn->closing = true;
  uv_close((uv_handle_t *)&tsfn->async, ThreadsafeFunction_OnClose);
}

static void ThreadsafeFunction_OnAsync(uv_async_t *handle) {
  napi_threadsafe_function tsfn = handle->data;
  if (tsfn->dispatching) return;
  tsfn->dispatching = true;
  uv_mutex_lock(&tsfn->mutex);
  while (tsfn->head) {
    struct napi_tsfn_item *item = tsfn->head;
    tsfn->head = item->next;
    if (!tsfn->head) tsfn->tail = NULL;
    tsfn->queue_size--;
    if (tsfn->max_queue_size) uv_cond_signal(&tsfn->space);
    bool aborted = tsfn->aborted;
    uv_mutex_unlock(&tsfn->mutex);
    ThreadsafeFunction_Dispatch(tsfn, item->data, aborted);
    free(item);
    uv_mutex_lock(&tsfn->mutex);
  }
  if (!tsfn->thread_count) ThreadsafeFunction_CloseLocked(tsfn);
  uv_mutex_unlock(&tsfn->mutex);
  tsfn->dispatching = false;
}

void Ant_Napi_AbortThreadsafeFunctions(napi_env env) {
  for (napi_threadsafe_function tsfn = env->tsfns; tsfn; tsfn = tsfn->next) {
    uv_mutex_lock(&tsfn->mutex);
    ThreadsafeFunction_AbortLocked(tsfn);
    uv_mutex_unlock(&tsfn->mutex);
  }
}

void Ant_Napi_CloseThreadsafeFunctions(napi_env env) {
  for (napi_threadsafe_function tsfn = env->tsfns; tsfn; tsfn = tsfn->next) {
    uv_mutex_lock(&tsfn->mutex);
    ThreadsafeFunction_CloseLocked(tsfn);
    uv_mutex_unlock(&tsfn->mutex);
  }
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_create_threadsafe_function(
  napi_env env, napi_value func, napi_value async_resource, napi_value async_resource_name,
  size_t max_queue_size, size_t initial_thread_count, void *thread_finalize_data,
  napi_finalize thread_finalize_cb, void *context, napi_threadsafe_function_call_js call_js_cb,
  napi_threadsafe_function *result
) {
  if (!env || !env->js || !result || initial_thread_count == 0) return Napi_InvalidArg(env);
  if (Napi_IsEmpty(func) && !call_js_cb) return Napi_InvalidArg(env);
  if (env->js->destroying) return Napi_Closing(env);

  napi_threadsafe_function tsfn = calloc(1, sizeof(*tsfn));
  if (!tsfn) return Napi_OutOfMemory(env);

  if (uv_mutex_init(&tsfn->mutex) != 0) {
    free(tsfn);
    return Ant_Napi_SetLastError(env, napi_generic_failure, "uv_mutex_init failed");
  }
  if (max_queue_size && uv_cond_init(&tsfn->space) != 0) {
    ThreadsafeFunction_Free(tsfn);
    return Ant_Napi_SetLastError(env, napi_generic_failure, "uv_cond_init failed");
  }
  tsfn->max_queue_size = max_queue_size;
  if (uv_async_init(env->js->loop, &tsfn->async, ThreadsafeFunction_OnAsync) != 0) {
    ThreadsafeFunction_Free(tsfn);
    return Ant_Napi_SetLastError(env, napi_generic_failure, "uv_async_init failed");
  }

  tsfn->async.data = tsfn;
  tsfn->owner = uv_thread_self();
  tsfn->env = env;
  tsfn->func_val = Napi_IsEmpty(func) ? Ant_Value_Undefined : Napi_Decode(func);
  tsfn->call_js_cb = call_js_cb;
  tsfn->thread_finalize_cb = thread_finalize_cb;
  tsfn->thread_finalize_data = thread_finalize_data;
  tsfn->context = context;
  tsfn->thread_count = initial_thread_count;

  tsfn->next = env->tsfns;
  if (tsfn->next) tsfn->next->prev = tsfn;
  env->tsfns = tsfn;

  *result = tsfn;
  return Napi_Ok(env);
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_get_threadsafe_function_context(napi_threadsafe_function func, void **result) {
  if (!func || !result) return napi_invalid_arg;
  uv_mutex_lock(&func->mutex);
  napi_status status = func->aborted || !func->thread_count ? napi_closing : napi_ok;
  if (status == napi_ok) *result = func->context;
  uv_mutex_unlock(&func->mutex);
  return status;
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_call_threadsafe_function(
  napi_threadsafe_function func, void *data, napi_threadsafe_function_call_mode mode
) {
  if (!func) return napi_invalid_arg;

  uv_mutex_lock(&func->mutex);
  while (!func->aborted && func->thread_count && func->max_queue_size && func->queue_size >= func->max_queue_size) {
    uv_thread_t caller = uv_thread_self();
    if (mode == napi_tsfn_nonblocking || uv_thread_equal(&caller, &func->owner)) {
      uv_mutex_unlock(&func->mutex);
      return napi_queue_full;
    }
    uv_cond_wait(&func->space, &func->mutex);
  }
  if (func->aborted || !func->thread_count) {
    ThreadsafeFunction_ReleaseLocked(func);
    return napi_closing;
  }

  struct napi_tsfn_item *item = calloc(1, sizeof(*item));
  if (!item) {
    uv_mutex_unlock(&func->mutex);
    return napi_generic_failure;
  }
  item->data = data;
  if (func->tail) func->tail->next = item;
  else func->head = item;
  func->tail = item;
  func->queue_size++;
  uv_async_send(&func->async);
  uv_mutex_unlock(&func->mutex);
  return napi_ok;
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_acquire_threadsafe_function(napi_threadsafe_function func) {
  if (!func) return napi_invalid_arg;

  uv_mutex_lock(&func->mutex);
  napi_status status = func->aborted || !func->thread_count ? napi_closing : napi_ok;
  if (status == napi_ok) func->thread_count++;
  uv_mutex_unlock(&func->mutex);

  return status;
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_release_threadsafe_function(napi_threadsafe_function func, napi_threadsafe_function_release_mode mode) {
  if (!func) return napi_invalid_arg;

  uv_mutex_lock(&func->mutex);
  if (mode == napi_tsfn_abort) ThreadsafeFunction_AbortLocked(func);
  ThreadsafeFunction_ReleaseLocked(func);
  return napi_ok;
}

static napi_status ThreadsafeFunction_Ref(napi_env env, napi_threadsafe_function func, bool ref) {
  if (!env || !func) return napi_invalid_arg;
  uv_mutex_lock(&func->mutex);
  napi_status status = napi_ok;
  if (func->aborted || !func->thread_count) status = napi_closing;
  else if (func->env != env) status = napi_invalid_arg;
  else if (ref) uv_ref((uv_handle_t *)&func->async);
  else uv_unref((uv_handle_t *)&func->async);
  uv_mutex_unlock(&func->mutex);
  return status;
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_ref_threadsafe_function(node_api_basic_env env, napi_threadsafe_function func) {
  return ThreadsafeFunction_Ref(env, func, true);
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_unref_threadsafe_function(node_api_basic_env env, napi_threadsafe_function func) {
  return ThreadsafeFunction_Ref(env, func, false);
}
