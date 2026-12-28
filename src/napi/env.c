#include "gc.h"
#include "internal.h"
#include "gc/modules.h"
#include "silver/vm.h"
#include "loop.h"
#include "reactor.h"
#include "modules/process.h"
#include "napi_internal.h"

static constexpr uint32_t NAPI_VERSION = 8;

static const napi_node_version g_napi_node_version = {
  .major = 25,
  .minor = 9,
  .patch = 0,
  .release = "ant",
};

static const char *napi_status_text(napi_status status) {
  switch (status) {
    case napi_ok: return "ok";
    case napi_invalid_arg: return "invalid argument";
    case napi_object_expected: return "object expected";
    case napi_string_expected: return "string expected";
    case napi_name_expected: return "name expected";
    case napi_function_expected: return "function expected";
    case napi_number_expected: return "number expected";
    case napi_boolean_expected: return "boolean expected";
    case napi_array_expected: return "array expected";
    case napi_generic_failure: return "generic failure";
    case napi_pending_exception: return "pending exception";
    case napi_cancelled: return "cancelled";
    case napi_escape_called_twice: return "escape called twice";
    case napi_handle_scope_mismatch: return "handle scope mismatch";
    case napi_callback_scope_mismatch: return "callback scope mismatch";
    case napi_queue_full: return "queue full";
    case napi_closing: return "closing";
    case napi_bigint_expected: return "bigint expected";
    case napi_date_expected: return "date expected";
    case napi_arraybuffer_expected: return "arraybuffer expected";
    case napi_detachable_arraybuffer_expected: return "detachable arraybuffer expected";
    case napi_would_deadlock: return "would deadlock";
    case napi_no_external_buffers_allowed: return "no external buffers allowed";
    case napi_cannot_run_js: return "cannot run js";
    default: return "unknown";
  }
}

napi_status Ant_Napi_SetLastError(napi_env env, napi_status status, const char *message) {
  if (!env) return status;

  const char *text = message ? message : napi_status_text(status);
  snprintf(env->last_error_msg, sizeof(env->last_error_msg), "%s", text);

  env->last_error = (napi_extended_error_info){
    .error_message = env->last_error_msg,
    .error_code = status,
  };

  return status;
}

static ant_napi_state_t *napi_create_state(ant_t *js) {
  ant_napi_state_t *state = calloc(1, sizeof(*state));
  uv_idle_t *idle = malloc(sizeof(*idle));
  if (!state || !idle || uv_idle_init(js->loop, idle) != 0) {
    free(idle);
    free(state);
    return NULL;
  }

  idle->data = state;
  state->js = js;
  state->finalizer_idle = idle;
  state->external_next_id = 1;
  state->wrap_next_id = 1;
  js->napi = state;
  js->buffers.external_released = Ant_Napi_ExternalBufferReleased;

  return state;
}

napi_env Ant_Napi_CreateEnv(ant_t *js) {
  if (js->destroying || !js->loop) return NULL;
  ant_napi_state_t *state = js->napi ? js->napi : napi_create_state(js);
  napi_env env = state ? calloc(1, sizeof(*env)) : NULL;
  if (!env) return NULL;

  env->js = js;
  env->state = state;
  env->exception = Ant_Value_Undefined;
  env->next = state->envs;
  state->envs = env;

  return env;
}

void Ant_Napi_ReportException(napi_env env) {
  ant_t *js = env->js;
  ant_value_t exception = env->exception;
  env->exception = Ant_Value_Undefined;

  if (is_err(exception) && !Ant_Exception_Pending(js)) js_throw(js, exception);
  if (!js->destroying) process_report_uncaught_exception_if_pending(js);
  else if (Ant_Exception_Pending(js)) js_take_thrown(js, Ant_Value_Undefined);
}

static constexpr size_t NAPI_POST_BATCH_SIZE = 16;

typedef struct napi_posted_batch {
  struct napi_posted_batch *next;
  size_t count;
  struct {
    napi_env env;
    napi_finalize callback;
    void *data, *hint;
  } items[NAPI_POST_BATCH_SIZE];
} napi_posted_batch_t;

static void napi_run_posted_finalizers(ant_napi_state_t *state) {
  napi_posted_batch_t *batch = state->posted_finalizers;
  state->posted_finalizers = NULL;
  while (batch) {
    while (batch->count) {
      const auto item = batch->items[--batch->count];
      Napi_CallFinalizer(item.env, item.callback, item.data, item.hint);
    }
    napi_posted_batch_t *next = batch->next;
    if (!next && !state->posted_finalizers && !state->js->destroying) state->posted_finalizers = batch;
    else free(batch);
    batch = next;
  }
}

static void napi_finalizer_idle_cb(uv_idle_t *idle) {
  uv_idle_stop(idle);
  ant_napi_state_t *state = idle->data;
  napi_finalizer_t *pending = state->pending_finalizers;
  state->pending_finalizers = NULL;
  napi_run_posted_finalizers(state);
  Ant_Napi_RunFinalizers(pending);

  if (!state->external_sweep_posted) return;
  state->external_sweep_posted = false;
  Ant_Napi_SweepExternalBuffers(state);
}

static void napi_finalizer_idle_closed(uv_handle_t *handle) {
  free(handle);
}

static void napi_cleanup_closed(uv_handle_t *handle) {
  napi_async_cleanup_hook_handle hook = handle->data;
  Ant_List_Remove(hook);
  free(hook);
}

static void napi_cleanup_done(uv_async_t *done) {
  uv_close((uv_handle_t *)done, napi_cleanup_closed);
}

void cleanup_napi_module(ant_t *js) {
  ant_napi_state_t *state = js->napi;
  if (!state) return;

  Ant_Napi_AbortThreadsafeFunctions(state);
  if (state->pending_work) Ant_Napi_CancelAsyncWork(state);
  if (state->finalizer_idle) {
    uv_close((uv_handle_t *)state->finalizer_idle, napi_finalizer_idle_closed);
    state->finalizer_idle = NULL;
    napi_run_posted_finalizers(state);
  }

  while (state->cleanup_hooks) {
    napi_cleanup_hook_entry_t *entry = state->cleanup_hooks;
    state->cleanup_hooks = entry->next;
    NAPI_CALL_ADDON(js, entry->env, entry->hook, entry->arg);
    free(entry);
  }

  while (state->async_cleanup_hooks) {
    napi_async_cleanup_hook_handle handle = state->async_cleanup_hooks;
    Ant_List_Remove(handle);
    Ant_List_Insert(&state->running_cleanup_hooks, handle);
    handle->started = true;
    uv_ref((uv_handle_t *)&handle->done);
    NAPI_CALL_ADDON(js, handle->env, handle->hook, handle, handle->arg);
  }

  while (state->pending_work) ant_uv_run(js, UV_RUN_ONCE);
  Ant_Napi_CloseThreadsafeFunctions(state);
  while (state->running_cleanup_hooks || state->tsfns) ant_uv_run(js, UV_RUN_ONCE);
}

void finalize_napi_module(ant_t *js) {
  ant_napi_state_t *state = js->napi;
  if (!state) return;

  Ant_Napi_FinalizeObjects(state);
  Ant_Napi_FinalizeExternalBuffers(state);
  for (napi_env env = state->envs; env; env = env->next) {
    Napi_CallFinalizer(env, env->instance_data_finalize_cb, env->instance_data, env->instance_data_finalize_hint);
    env->instance_data = NULL;
  }
  Ant_Loop_Drain(js);
}

void free_napi_module(ant_t *js) {
  ant_napi_state_t *state = js->napi;
  if (!state) return;

  Ant_Napi_FreeExternalBuffers(state);
  Ant_Napi_FreeAsyncWork(state);

  for (struct napi_ref__ *r = state->refs, *next; r; r = next) {
    next = r->next;
    free(r);
  }
  for (struct napi_deferred__ *d = state->deferreds, *next; d; d = next) {
    next = d->next;
    free(d);
  }

  for (napi_env env = state->envs, next; env; env = next) {
    next = env->next;
    free(env);
  }

  free(state->handle_slots);
  free(state);
  js->napi = NULL;
}

static bool napi_ref_weakly_held(ant_value_t value) {
  uint8_t type = vtype(value);
  return type == kTypeFunction || type == kTypeSymbol || ((1u << type) & GC_OBJ_TYPE_MASK) != 0;
}

void gc_mark_napi(ant_t *js, gc_mark_fn mark) {
  ant_napi_state_t *state = js->napi;
  if (!state) return;

  for (napi_env env = state->envs; env; env = env->next)
    if (is_err(env->exception)) mark(js, env->exception);

  for (struct napi_ref__ *r = state->refs; r; r = r->next) {
    ant_value_t weak = r->value;
    if (r->refcount > 0) mark(js, r->ref_val);
    else if (r->live && !napi_ref_weakly_held(weak) && gc_value_is_heap_ref(weak)) mark(js, weak);
  }

  for (struct napi_deferred__ *d = state->deferreds; d; d = d->next)
    mark(js, d->promise_val);

  for (struct napi_threadsafe_function__ *t = state->tsfns; t; t = t->next)
    mark(js, t->func_val);
  for (size_t i = 0; i < state->handle_slots_len; i++)
    mark(js, state->handle_slots[i]);
}

void gc_clear_napi_weak_refs(ant_t *js, gc_weak_key_alive_fn alive) {
  ant_napi_state_t *state = js->napi;
  if (!state) return;

  for (struct napi_ref__ *r = state->refs; r; r = r->next) {
    if (r->refcount > 0 || !r->live) continue;
    if (napi_ref_weakly_held(r->value) && !alive(js, r->value)) r->live = false;
  }
  Ant_Napi_SweepObjects(state, alive);
  if (state->pending_finalizers && state->finalizer_idle)
    uv_idle_start(state->finalizer_idle, napi_finalizer_idle_cb);
  Ant_Napi_PostReleasedBuffers(state);
}

napi_value Ant_Napi_Pin(napi_env env, ant_value_t v) {
  napi_value val = Napi_Encode(v);
  if (!env || !is_object_type(v)) return val;
  ant_napi_state_t *state = env->state;

  if (state->handle_slots_len >= state->handle_slots_cap) {
    size_t new_cap = state->handle_slots_cap ? state->handle_slots_cap * 2 : 256;
    ant_value_t *new_slots = realloc(state->handle_slots, new_cap * sizeof(ant_value_t));
    if (!new_slots) return val;
    state->handle_slots = new_slots;
    state->handle_slots_cap = new_cap;
  }
  state->handle_slots[state->handle_slots_len++] = v;
  return val;
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_get_last_error_info(node_api_basic_env env, const napi_extended_error_info **result) {
  if (!env || !result) return napi_invalid_arg;
  if (env->last_error.error_code == napi_ok) env->last_error.error_message = napi_status_text(napi_ok);
  *result = &env->last_error;
  return napi_ok;
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_get_version(node_api_basic_env env, uint32_t *result) {
  if (!env || !result) return Napi_InvalidArg(env);
  *result = NAPI_VERSION;
  return Napi_Ok(env);
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_get_node_version(node_api_basic_env env, const napi_node_version **version) {
  if (!env || !version) return Napi_InvalidArg(env);
  *version = &g_napi_node_version;
  return Napi_Ok(env);
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_run_script(napi_env env, napi_value script, napi_value *result) {
  if (Napi_EnvMissing(env) || !result) return Napi_InvalidArg(env);
  if (vtype(Napi_Decode(script)) != kTypeString) return Ant_Napi_SetLastError(env, napi_string_expected, "script must be string");

  size_t len = 0;
  const char *src = js_getstr(env->js, Napi_Decode(script), &len);
  if (!src) return Ant_Napi_SetLastError(env, napi_string_expected, "script must be string");

  ant_value_t out = js_eval_bytecode_eval(env->js, src, len, false);
  if (Napi_Failed(env, out)) return Ant_Napi_CapturePending(env, out);
  *result = Ant_Napi_Pin(env, out);

  return Napi_Ok(env);
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_adjust_external_memory(node_api_basic_env env, int64_t change_in_bytes, int64_t *adjusted_value) {
  if (!env) return napi_invalid_arg;
  env->state->external_memory += change_in_bytes;
  if (adjusted_value) *adjusted_value = env->state->external_memory;
  return Napi_Ok(env);
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_add_env_cleanup_hook(node_api_basic_env env, napi_cleanup_hook fun, void *arg) {
  if (!env || !fun) return Napi_InvalidArg(env);
  if (env->state->js->destroying) return Napi_Closing(env);

  napi_cleanup_hook_entry_t *entry = calloc(1, sizeof(*entry));
  if (!entry) return Napi_OutOfMemory(env);
  entry->env = env;
  entry->hook = fun;
  entry->arg = arg;
  entry->next = env->state->cleanup_hooks;
  env->state->cleanup_hooks = entry;
  return Napi_Ok(env);
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_remove_env_cleanup_hook(node_api_basic_env env, napi_cleanup_hook fun, void *arg) {
  if (!env || !fun) return Napi_InvalidArg(env);

  napi_cleanup_hook_entry_t **pp = &env->state->cleanup_hooks;
  while (*pp) {
    if ((*pp)->hook == fun && (*pp)->arg == arg) {
      napi_cleanup_hook_entry_t *victim = *pp;
      *pp = victim->next;
      free(victim);
      return Napi_Ok(env);
    }
    pp = &(*pp)->next;
  }
  return Ant_Napi_SetLastError(env, napi_invalid_arg, "cleanup hook not found");
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_add_async_cleanup_hook(
  node_api_basic_env env, napi_async_cleanup_hook hook, void *arg,
  napi_async_cleanup_hook_handle *remove_handle
) {
  if (!env || !hook) return Napi_InvalidArg(env);
  if (env->state->js->destroying) return Napi_Closing(env);

  struct napi_async_cleanup_hook_handle__ *handle = calloc(1, sizeof(*handle));
  if (!handle) return Napi_OutOfMemory(env);

  if (uv_async_init(env->state->js->loop, &handle->done, napi_cleanup_done) != 0) {
    free(handle);
    return Ant_Napi_SetLastError(env, napi_generic_failure, "uv_async_init failed");
  }
  handle->done.data = handle;
  uv_unref((uv_handle_t *)&handle->done);
  handle->env = env;
  handle->hook = hook;
  handle->arg = arg;
  Ant_List_Insert(&env->state->async_cleanup_hooks, handle);

  if (remove_handle) *remove_handle = handle;
  return Napi_Ok(env);
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_remove_async_cleanup_hook(napi_async_cleanup_hook_handle remove_handle) {
  struct napi_async_cleanup_hook_handle__ *handle = remove_handle;
  if (!handle) return napi_invalid_arg;

  if (handle->started) return uv_async_send(&handle->done) == 0 ? napi_ok : napi_generic_failure;
  Ant_List_Remove(handle);
  uv_close((uv_handle_t *)&handle->done, napi_cleanup_closed);
  return napi_ok;
}

NAPI_EXTERN napi_status NAPI_CDECL
node_api_post_finalizer(
  node_api_basic_env env, napi_finalize finalize_cb, void *finalize_data, void *finalize_hint
) {
  if (!env || !finalize_cb)
    return Napi_InvalidArg(env);
  if (env->state->js->destroying) return Napi_Closing(env);

  ant_napi_state_t *state = env->state;
  napi_posted_batch_t *batch = state->posted_finalizers;
  if (!batch || batch->count == NAPI_POST_BATCH_SIZE) {
    batch = malloc(sizeof(*batch));
    if (!batch) return Napi_OutOfMemory(env);
    batch->next = state->posted_finalizers;
    batch->count = 0;
    state->posted_finalizers = batch;
  }
  if (!batch->count && !batch->next && uv_idle_start(state->finalizer_idle, napi_finalizer_idle_cb) != 0)
    return Ant_Napi_SetLastError(env, napi_generic_failure, "failed to start finalizer");
  batch->items[batch->count++] = (typeof(batch->items[0])){ env, finalize_cb, finalize_data, finalize_hint };
  return Napi_Ok(env);
}

void Ant_Napi_ExternalBufferReleased(ant_t *js) {
  ant_napi_state_t *state = js->napi;
  if (!state || !state->finalizer_idle || state->external_sweep_posted) return;
  state->external_sweep_posted = uv_idle_start(state->finalizer_idle, napi_finalizer_idle_cb) == 0;
}

NAPI_EXTERN napi_status NAPI_CDECL
node_api_get_module_file_name(node_api_basic_env env, const char **result) {
  if (!env || !result) return Napi_InvalidArg(env);
  *result = env->module_file_name;
  return Napi_Ok(env);
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_set_instance_data(napi_env env, void *data, node_api_basic_finalize finalize_cb, void *finalize_hint) {
  if (!env) return Napi_InvalidArg(env);
  if (env->state->js->destroying) return Napi_Closing(env);

  env->instance_data = data;
  env->instance_data_finalize_cb = finalize_cb;
  env->instance_data_finalize_hint = finalize_hint;
  return Napi_Ok(env);
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_get_instance_data(napi_env env, void **data) {
  if (!env || !data) return Napi_InvalidArg(env);

  *data = env->instance_data;
  return Napi_Ok(env);
}
