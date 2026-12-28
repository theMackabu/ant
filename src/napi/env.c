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

napi_env Ant_Napi_GetEnv(ant_t *js) {
  if (js->napi_env) return js->napi_env;

  napi_env env = calloc(1, sizeof(*env));
  if (!env) return NULL;

  env->js = js;
  env->version = NAPI_VERSION;
  env->external_next_id = 1;
  env->wrap_next_id = 1;
  js->napi_env = env;
  js->buffers.external_released = Ant_Napi_ExternalBufferReleased;
  Napi_Ok(env);

  return env;
}

void Ant_Napi_SettleFinalizer(napi_env env) {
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
    napi_finalize callback;
    void *data, *hint;
  } items[NAPI_POST_BATCH_SIZE];
} napi_posted_batch_t;

static void napi_run_posted_finalizers(napi_env env) {
  napi_posted_batch_t *batch = env->posted_finalizers;
  env->posted_finalizers = NULL;
  while (batch) {
    while (batch->count) {
      const auto item = batch->items[--batch->count];
      NAPI_CALL_ADDON(env, item.callback, env, item.data, item.hint);
      Ant_Napi_SettleFinalizer(env);
    }
    napi_posted_batch_t *next = batch->next;
    if (!next && !env->posted_finalizers && !env->js->destroying) env->posted_finalizers = batch;
    else free(batch);
    batch = next;
  }
}

static void napi_posted_finalizer_cb(uv_idle_t *idle) {
  uv_idle_stop(idle);
  napi_env env = idle->data;
  napi_finalizer_t *pending = env->pending_finalizers;
  env->pending_finalizers = NULL;
  napi_run_posted_finalizers(env);
  Ant_Napi_RunFinalizers(env, pending);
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
  napi_env env = js->napi_env;
  if (!env) return;

  Ant_Napi_AbortThreadsafeFunctions(env);
  if (env->pending_work) Ant_Napi_CancelAsyncWork(env);
  if (env->finalizer_idle) {
    uv_close((uv_handle_t *)env->finalizer_idle, napi_finalizer_idle_closed);
    env->finalizer_idle = NULL;
    napi_run_posted_finalizers(env);
  }

  while (env->cleanup_hooks) {
    napi_cleanup_hook_entry_t *entry = env->cleanup_hooks;
    env->cleanup_hooks = entry->next;
    NAPI_CALL_ADDON(env, entry->hook, entry->arg);
    free(entry);
  }

  while (env->async_cleanup_hooks) {
    napi_async_cleanup_hook_handle handle = env->async_cleanup_hooks;
    Ant_List_Remove(handle);
    Ant_List_Insert(&env->running_cleanup_hooks, handle);
    handle->started = true;
    uv_ref((uv_handle_t *)&handle->done);
    NAPI_CALL_ADDON(env, handle->hook, handle, handle->arg);
  }

  Ant_Napi_CloseThreadsafeFunctions(env);
  while (env->pending_work || env->running_cleanup_hooks || env->tsfns) ant_uv_run(js, UV_RUN_ONCE);
}

void finish_napi_module(ant_t *js) {
  napi_env env = js->napi_env;
  if (!env) return;

  Ant_Napi_FinishObjects(env);
  Ant_Napi_FinishExternalBuffers(env);
  if (env->instance_data_finalize_cb) {
    NAPI_CALL_ADDON(env, env->instance_data_finalize_cb, env, env->instance_data, env->instance_data_finalize_hint);
    Ant_Napi_SettleFinalizer(env);
  }
  env->instance_data = NULL;
  Ant_Loop_Drain(js);
}

void free_napi_module(ant_t *js) {
  napi_env env = js->napi_env;
  if (!env) return;

  Ant_Napi_SweepExternalBuffers(env, true);
  Ant_Napi_FreeAsyncWork(env);

  for (struct napi_ref__ *r = env->refs, *next; r; r = next) {
    next = r->next;
    free(r);
  }
  for (struct napi_deferred__ *d = env->deferreds, *next; d; d = next) {
    next = d->next;
    free(d);
  }

  free(env->handle_slots);
  free(env);
  js->napi_env = NULL;
}

static bool napi_ref_weakly_held(ant_value_t value) {
  uint8_t type = vtype(value);
  return type == kTypeFunction || type == kTypeSymbol || ((1u << type) & GC_OBJ_TYPE_MASK) != 0;
}

void gc_mark_napi(ant_t *js, gc_mark_fn mark) {
  napi_env env = js->napi_env;
  if (!env) return;

  if (is_err(env->exception))
    mark(js, env->exception);

  for (struct napi_ref__ *r = env->refs; r; r = r->next) {
    ant_value_t weak = r->value;
    if (r->refcount > 0) mark(js, r->ref_val);
    else if (r->live && !napi_ref_weakly_held(weak) && gc_value_is_heap_ref(weak)) mark(js, weak);
  }

  for (struct napi_deferred__ *d = env->deferreds; d; d = d->next)
    mark(js, d->promise_val);

  for (struct napi_threadsafe_function__ *t = env->tsfns; t; t = t->next)
    mark(js, t->func_val);
  for (size_t i = 0; i < env->handle_slots_len; i++)
    mark(js, env->handle_slots[i]);
}

void gc_clear_napi_weak_refs(ant_t *js, gc_weak_key_alive_fn alive) {
  napi_env env = js->napi_env;
  if (!env) return;

  for (struct napi_ref__ *r = env->refs; r; r = r->next) {
    if (r->refcount > 0 || !r->live) continue;
    if (napi_ref_weakly_held(r->value) && !alive(js, r->value)) r->live = false;
  }
  Ant_Napi_SweepObjects(env, alive);
  if (env->pending_finalizers && env->finalizer_idle)
    uv_idle_start(env->finalizer_idle, napi_posted_finalizer_cb);
  Ant_Napi_PostReleasedBuffers(env);
}

napi_value Ant_Napi_Pin(napi_env env, ant_value_t v) {
  napi_value val = Napi_Encode(v);
  if (!env || !is_object_type(v)) return val;

  if (env->handle_slots_len >= env->handle_slots_cap) {
    size_t new_cap = env->handle_slots_cap ? env->handle_slots_cap * 2 : 256;
    ant_value_t *new_slots = realloc(env->handle_slots, new_cap * sizeof(ant_value_t));
    if (!new_slots) return val;
    env->handle_slots = new_slots;
    env->handle_slots_cap = new_cap;
  }
  env->handle_slots[env->handle_slots_len++] = v;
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
  *result = env->version;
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
  if (!env || !env->js || !result) return Napi_InvalidArg(env);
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
  env->external_memory += change_in_bytes;
  if (adjusted_value) *adjusted_value = env->external_memory;
  return Napi_Ok(env);
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_add_env_cleanup_hook(node_api_basic_env env, napi_cleanup_hook fun, void *arg) {
  if (!env || !fun) return Napi_InvalidArg(env);
  if (env->js->destroying) return Napi_Closing(env);

  napi_cleanup_hook_entry_t *entry = calloc(1, sizeof(*entry));
  if (!entry) return Napi_OutOfMemory(env);
  entry->hook = fun;
  entry->arg = arg;
  entry->next = env->cleanup_hooks;
  env->cleanup_hooks = entry;
  return Napi_Ok(env);
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_remove_env_cleanup_hook(node_api_basic_env env, napi_cleanup_hook fun, void *arg) {
  if (!env || !fun) return Napi_InvalidArg(env);

  napi_cleanup_hook_entry_t **pp = &env->cleanup_hooks;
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
  if (env->js->destroying) return Napi_Closing(env);

  struct napi_async_cleanup_hook_handle__ *handle = calloc(1, sizeof(*handle));
  if (!handle) return Napi_OutOfMemory(env);

  if (uv_async_init(env->js->loop, &handle->done, napi_cleanup_done) != 0) {
    free(handle);
    return Ant_Napi_SetLastError(env, napi_generic_failure, "uv_async_init failed");
  }
  handle->done.data = handle;
  uv_unref((uv_handle_t *)&handle->done);
  handle->hook = hook;
  handle->arg = arg;
  Ant_List_Insert(&env->async_cleanup_hooks, handle);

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

napi_status Ant_Napi_PrepareFinalizer(napi_env env, napi_finalize callback) {
  if (env->js->destroying) return Napi_Closing(env);

  if (!callback || env->finalizer_idle) return napi_ok;

  uv_idle_t *idle = malloc(sizeof(*idle));
  if (!idle) return Napi_OutOfMemory(env);
  if (uv_idle_init(env->js->loop, idle) != 0) {
    free(idle);
    return Ant_Napi_SetLastError(env, napi_generic_failure, "failed to initialize finalizer handle");
  }
  idle->data = env;
  env->finalizer_idle = idle;
  return napi_ok;
}

NAPI_EXTERN napi_status NAPI_CDECL
node_api_post_finalizer(
  node_api_basic_env env, napi_finalize finalize_cb, void *finalize_data, void *finalize_hint
) {
  if (!env || !env->js || !env->js->loop || !finalize_cb)
    return Napi_InvalidArg(env);
  napi_status ready = Ant_Napi_PrepareFinalizer(env, finalize_cb);
  if (ready != napi_ok) return ready;

  napi_posted_batch_t *batch = env->posted_finalizers;
  if (!batch || batch->count == NAPI_POST_BATCH_SIZE) {
    batch = malloc(sizeof(*batch));
    if (!batch) return Napi_OutOfMemory(env);
    batch->next = env->posted_finalizers;
    batch->count = 0;
    env->posted_finalizers = batch;
  }
  if (!batch->count && !batch->next && uv_idle_start(env->finalizer_idle, napi_posted_finalizer_cb) != 0)
    return Ant_Napi_SetLastError(env, napi_generic_failure, "failed to start finalizer");
  batch->items[batch->count++] = (typeof(batch->items[0])){ finalize_cb, finalize_data, finalize_hint };
  return Napi_Ok(env);
}

static void External_SweepPosted(napi_env env, void *data, void *hint) {
  env->external_sweep_posted = false;
  Ant_Napi_SweepExternalBuffers(env, false);
}

void Ant_Napi_ExternalBufferReleased(ant_t *js) {
  napi_env env = js->napi_env;
  if (!env || env->external_sweep_posted) return;
  env->external_sweep_posted = node_api_post_finalizer(env, External_SweepPosted, NULL, NULL) == napi_ok;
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
  if (env->js->destroying) return Napi_Closing(env);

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
