#include "napi_internal.h"
#include "modules/async_context.h"

struct napi_async_work__ {
  napi_env env;
  napi_async_execute_callback execute;
  napi_async_complete_callback complete;
  void *data;
  uv_work_t req;
  napi_async_work next;
  napi_async_work *pprev;
  unsigned completing;
  bool queued;
  bool deleted;
};

static void AsyncWork_Execute(uv_work_t *req) {
  napi_async_work work = req->data;
  work->execute(work->env, work->data);
}

static void AsyncWork_Release(napi_async_work work) {
  if (!work->deleted || work->queued || work->completing) return;
  Ant_List_Remove(work);
  free(work);
}

void Ant_Napi_CancelAsyncWork(ant_napi_state_t *state) {
  for (napi_async_work work = state->work_handles; work; work = work->next)
    if (work->queued) uv_cancel((uv_req_t *)&work->req);
}

void Ant_Napi_FreeAsyncWork(ant_napi_state_t *state) {
  while (state->work_handles) {
    napi_async_work work = state->work_handles;
    Ant_List_Remove(work);
    free(work);
  }
}

static void AsyncWork_Complete(uv_work_t *req, int status) {
  napi_async_work work = req->data;
  work->queued = false;
  work->completing++;

  ant_t *js = work->env->js;
  ant_async_scope_t scope;
  Ant_AsyncContext_EnterHost(js, &scope, js->async_context);
  if (work->complete) NAPI_CALL_ADDON(js, work->env, work->complete, work->env, status == UV_ECANCELED ? napi_cancelled : napi_ok, work->data);
  Napi_SettleCallback(work->env);
  Ant_AsyncContext_LeaveHost(js, &scope);

  work->env->state->pending_work--;
  work->completing--;
  AsyncWork_Release(work);
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_create_async_work(
  napi_env env, napi_value async_resource, napi_value async_resource_name,
  napi_async_execute_callback execute, napi_async_complete_callback complete, void *data,
  napi_async_work *result
) {
  if (Napi_EnvMissing(env) || !execute || !result) return Napi_InvalidArg(env);
  if (env->js->destroying) return Napi_Closing(env);

  napi_async_work work = calloc(1, sizeof(*work));
  if (!work) return Napi_OutOfMemory(env);

  work->env = env;
  work->execute = execute;
  work->complete = complete;
  work->data = data;
  work->req.data = work;
  Ant_List_Insert(&env->state->work_handles, work);

  *result = work;
  return Napi_Ok(env);
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_delete_async_work(napi_env env, napi_async_work work) {
  if (Napi_EnvMissing(env) || !work || work->env != env || work->deleted) return Napi_InvalidArg(env);

  work->deleted = true;
  AsyncWork_Release(work);
  return Napi_Ok(env);
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_queue_async_work(node_api_basic_env env, napi_async_work work) {
  if (!env || !work || work->env != env || work->deleted) return Napi_InvalidArg(env);
  if (env->state->js->destroying) return Napi_Closing(env);
  if (work->queued) return Ant_Napi_SetLastError(env, napi_invalid_arg, "already queued");

  if (uv_queue_work(env->state->js->loop, &work->req, AsyncWork_Execute, AsyncWork_Complete) != 0)
    return Ant_Napi_SetLastError(env, napi_generic_failure, "uv_queue_work failed");

  work->queued = true;
  env->state->pending_work++;
  return Napi_Ok(env);
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_cancel_async_work(node_api_basic_env env, napi_async_work work) {
  if (!env || !work || work->env != env || work->deleted || !work->queued) return Napi_InvalidArg(env);

  if (uv_cancel((uv_req_t *)&work->req) != 0)
    return Ant_Napi_SetLastError(env, napi_generic_failure, "uv_cancel failed");
  return Napi_Ok(env);
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_async_init(
  napi_env env, napi_value async_resource, napi_value async_resource_name,
  napi_async_context *result
) {
  if (Napi_EnvMissing(env) || !result) return Napi_InvalidArg(env);

  napi_async_context context = calloc(1, sizeof(*context));
  if (!context) return Napi_OutOfMemory(env);

  context->env = env;
  *result = context;
  return Napi_Ok(env);
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_async_destroy(napi_env env, napi_async_context async_context) {
  if (Napi_EnvMissing(env) || !async_context) return Napi_InvalidArg(env);
  free(async_context);
  return Napi_Ok(env);
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_open_callback_scope(
  napi_env env, napi_value resource_object, napi_async_context context,
  napi_callback_scope *result
) {
  if (Napi_EnvMissing(env) || !result) return Napi_InvalidArg(env);

  napi_callback_scope scope = calloc(1, sizeof(*scope));
  if (!scope) return Napi_OutOfMemory(env);

  scope->env = env;
  env->js->async_scopes++;
  *result = scope;
  return Napi_Ok(env);
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_close_callback_scope(napi_env env, napi_callback_scope scope) {
  if (Napi_EnvMissing(env) || !scope) return Napi_InvalidArg(env);
  scope->env->js->async_scopes--;
  Ant_AsyncContext_Settle(scope->env->js);
  free(scope);
  return Napi_Ok(env);
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_make_callback(
  napi_env env, napi_async_context async_context, napi_value recv, napi_value func, size_t argc,
  const napi_value *argv, napi_value *result
) {
  return napi_call_function(env, recv, func, argc, argv, result);
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_get_uv_event_loop(node_api_basic_env env, struct uv_loop_s **loop) {
  if (!env || !loop) return Napi_InvalidArg(env);
  *loop = env->state->js->loop;
  return Napi_Ok(env);
}
