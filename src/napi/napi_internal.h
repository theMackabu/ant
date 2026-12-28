#pragma once

#include <compat.h> // IWYU pragma: keep
#include <uv.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "uthash_keyed.h"

#include "foreign_call.h"
#include "gc/weak.h"
#include "internal.h"
#include "list.h"
#include "errors.h"
#include "native_tag.h"
#include "modules/buffer.h"
#include "modules/napi.h"

#define NAPI_CALL_ADDON(isolate, environment, fn, ...) ({              \
  ant_napi_state_t *const addon_state_ = (environment)->state;         \
  size_t const addon_mark_ = addon_state_->handle_slots_len;           \
  _Defer addon_state_->handle_slots_len = addon_mark_;                 \
  ANT_FOREIGN_CALL((isolate), ANT_FOREIGN_NATIVE, (fn)(__VA_ARGS__));  \
})

#if defined(__has_include) && __has_include(<uchar.h>)
#include <uchar.h>
#else
typedef uint16_t char16_t;
#endif

typedef struct napi_cleanup_hook_entry {
  napi_env env;
  napi_cleanup_hook hook;
  void *arg;
  struct napi_cleanup_hook_entry *next;
} napi_cleanup_hook_entry_t;

typedef struct napi_finalizer {
  napi_env env;
  napi_finalize callback;
  void *data;
  void *hint;
  struct napi_finalizer *next;
} napi_finalizer_t;

struct napi_async_cleanup_hook_handle__ {
  napi_env env;
  napi_async_cleanup_hook hook;
  void *arg;
  uv_async_t done;
  bool started;
  struct napi_async_cleanup_hook_handle__ *next;
  struct napi_async_cleanup_hook_handle__ **pprev;
};

typedef union {
  node_api_basic_finalize with_env;
  node_api_noenv_finalize without_env;
} napi_external_buffer_finalizer_t;

typedef struct napi_external_buffer {
  ArrayBufferData storage;
  napi_env env;
  void *bytes;
  napi_external_buffer_finalizer_t finalizer;
  void *finalize_hint;
  struct napi_external_buffer *next;
} napi_external_buffer_t;

struct ant_napi_env__ {
  ant_t *js;
  ant_napi_state_t *state;
  ant_value_t exception;
  napi_extended_error_info last_error;
  char last_error_msg[256];
  void *instance_data;
  node_api_basic_finalize instance_data_finalize_cb;
  void *instance_data_finalize_hint;
  const char *module_file_name;
  bool finalizes_in_gc;
  struct ant_napi_env__ *next;
};

struct ant_napi_state {
  ant_t *js;
  napi_env envs;
  ant_value_t *handle_slots;
  size_t handle_slots_len;
  size_t handle_slots_cap;
  int open_handle_scopes;
  napi_cleanup_hook_entry_t *cleanup_hooks;
  struct napi_async_cleanup_hook_handle__ *async_cleanup_hooks;
  struct napi_async_cleanup_hook_handle__ *running_cleanup_hooks;
  size_t pending_work;
  napi_async_work work_handles;
  uv_idle_t *finalizer_idle;
  struct napi_posted_batch *posted_finalizers;
  napi_finalizer_t *pending_finalizers;
  napi_external_buffer_t *external_buffers;
  bool external_sweep_posted;
  struct napi_ref__ *refs;
  struct napi_deferred__ *deferreds;
  struct napi_threadsafe_function__ *tsfns;
  struct napi_external_entry *externals;
  struct napi_wrap_entry *wraps;
  struct napi_external_entry *young_externals;
  struct napi_wrap_entry *young_wraps;
  uint64_t external_next_id;
  uint64_t wrap_next_id;
  int64_t external_memory;
};

typedef struct napi_callback_binding {
  napi_env env;
  napi_callback cb;
  void *data;
} napi_callback_binding_t;

struct napi_callback_info__ {
  napi_env env;
  const ant_value_t *argv;
  size_t argc;
  ant_value_t this_arg;
  ant_value_t new_target;
  void *data;
};

struct napi_ref__ {
  napi_env env;
  ant_value_t ref_val;
  ant_value_t value;
  bool live;
  uint32_t refcount;
  struct napi_ref__ *next;
  struct napi_ref__ *prev;
};

struct napi_deferred__ {
  napi_env env;
  ant_value_t promise_val;
  struct napi_deferred__ *next;
  struct napi_deferred__ *prev;
};

struct napi_handle_scope__ {
  napi_env env;
  size_t gc_root_mark;
  size_t handle_slots_mark;
};

struct napi_escapable_handle_scope__ {
  struct napi_handle_scope__ base;
  bool escaped;
  ant_value_t escaped_val;
};

struct napi_async_context__ {
  napi_env env;
};

struct napi_callback_scope__ {
  napi_env env;
};

struct napi_threadsafe_function__ {
  napi_env env;
  ant_value_t func_val;
  napi_threadsafe_function_call_js call_js_cb;
  node_api_basic_finalize thread_finalize_cb;
  void *thread_finalize_data;
  void *context;
  size_t max_queue_size;
  size_t queue_size;
  size_t thread_count;
  bool closing;
  bool aborted;
  bool dispatching;
  uv_thread_t owner;
  uv_async_t async;
  uv_mutex_t mutex;
  uv_cond_t space;
  struct napi_tsfn_item *head;
  struct napi_tsfn_item *tail;
  struct napi_threadsafe_function__ *next;
  struct napi_threadsafe_function__ **pprev;
};

static constexpr uint32_t NAPI_CALLBACK_NATIVE_TAG = Ant_NativeTag("NCBK");
static constexpr ant_value_t NAPI_ZERO_HANDLE = Ant_SentinelTag("NZRO");
static constexpr size_t NAPI_INLINE_ARGS = 8;
static constexpr int32_t NAPI_VERSION_EXPERIMENTAL = INT32_MAX;

static inline napi_value Napi_Encode(ant_value_t value) {
  return (napi_value){ value == 0 ? NAPI_ZERO_HANDLE : value };
}

static inline ant_value_t Napi_Decode(napi_value handle) {
  return handle.bits == NAPI_ZERO_HANDLE ? 0 : handle.bits;
}

static inline bool Napi_IsEmpty(napi_value handle) {
  return handle.bits == 0;
}

typedef struct {
  const ant_value_t *values;
  ant_value_t inline_values[NAPI_INLINE_ARGS];
  ant_value_t *heap_values;
} napi_args_t;

static inline bool Napi_DecodeArgs(napi_args_t *out, const napi_value *handles, size_t count) {
  out->heap_values = NULL;
  out->values = (const ant_value_t *)handles;

  size_t i = 0;
  while (i < count && handles[i].bits != NAPI_ZERO_HANDLE) i++;
  if (i == count) return true;

  ant_value_t *values = out->inline_values;
  if (count > NAPI_INLINE_ARGS && !(values = out->heap_values = malloc(count * sizeof(*values)))) return false;
  for (i = 0; i < count; i++) values[i] = Napi_Decode(handles[i]);
  out->values = values;
  return true;
}

static inline void Napi_FreeArgs(napi_args_t *args) {
  free(args->heap_values);
}

[[noreturn]] void Ant_Napi_RejectGcCall(void);
napi_status Ant_Napi_SetLastError(napi_env env, napi_status status, const char *message);

static inline bool Napi_EnvMissing(napi_env env) {
  if (!env) return true;
  if (__builtin_expect(!env->js, 0)) Ant_Napi_RejectGcCall();
  return false;
}

static inline napi_status Napi_Ok(napi_env env) {
  if (env) env->last_error.error_code = napi_ok;
  return napi_ok;
}

static inline napi_status Napi_InvalidArg(napi_env env) {
  return Ant_Napi_SetLastError(env, napi_invalid_arg, "invalid argument");
}

static inline napi_status Napi_Closing(napi_env env) {
  return Ant_Napi_SetLastError(env, napi_closing, NULL);
}

static inline napi_status Napi_OutOfMemory(napi_env env) {
  return Ant_Napi_SetLastError(env, napi_generic_failure, "out of memory");
}

static inline napi_status Napi_ObjectExpected(napi_env env) {
  return Ant_Napi_SetLastError(env, napi_object_expected, NULL);
}

static inline bool Napi_Failed(napi_env env, ant_value_t result) {
  return is_err(result) || Ant_Exception_Pending(env->js);
}

void Ant_Napi_ReportException(napi_env env);

static inline void Napi_SettleCallback(napi_env env) {
  bool pending = env->exception != Ant_Value_Undefined || env->js->exception != Ant_Value_Undefined;
  if (__builtin_expect(pending, 0)) Ant_Napi_ReportException(env);
}

static inline void Napi_CallFinalizer(napi_env env, napi_finalize callback, void *data, void *hint) {
  if (!callback) return;
  NAPI_CALL_ADDON(env->js, env, callback, env, data, hint);
  Napi_SettleCallback(env);
}

static inline ArrayBufferData *Napi_ArrayBufferData(napi_value value) {
  ant_value_t buffer = Napi_Decode(value);
  return is_object_type(buffer) ? buffer_get_arraybuffer_data(buffer) : NULL;
}

napi_value Ant_Napi_Pin(napi_env env, ant_value_t value);
napi_status Ant_Napi_CapturePending(napi_env env, ant_value_t result);
napi_status Ant_Napi_CheckPending(napi_env env);
napi_status Ant_Napi_ThrowMessage(napi_env env, js_err_type_t type, const char *code, const char *message);

napi_status Ant_Napi_CreateFunction(
  napi_env env, const char *utf8name, size_t length,
  napi_callback cb, void *data, napi_value *result
);

bool Ant_Napi_IsExternal(ant_t *js, napi_value value);
void Ant_Napi_SweepObjects(ant_napi_state_t *state, gc_weak_key_alive_fn alive);
void Ant_Napi_RunFinalizers(napi_finalizer_t *pending);
void Ant_Napi_FinalizeObjects(ant_napi_state_t *state);
void Ant_Napi_FreeAsyncWork(ant_napi_state_t *state);
void Ant_Napi_CancelAsyncWork(ant_napi_state_t *state);
void Ant_Napi_AbortThreadsafeFunctions(ant_napi_state_t *state);
void Ant_Napi_CloseThreadsafeFunctions(ant_napi_state_t *state);
void Ant_Napi_SweepExternalBuffers(ant_napi_state_t *state);
void Ant_Napi_PostReleasedBuffers(ant_napi_state_t *state);
void Ant_Napi_FinalizeExternalBuffers(ant_napi_state_t *state);
void Ant_Napi_FreeExternalBuffers(ant_napi_state_t *state);
void Ant_Napi_ExternalBufferReleased(ant_t *js);

NAPI_EXTERN napi_status NAPI_CDECL
napi_create_reference(napi_env env, napi_value value, uint32_t initial_refcount, napi_ref *result);

NAPI_EXTERN napi_status NAPI_CDECL
napi_call_function(
  napi_env env, napi_value recv, napi_value func, size_t argc, const napi_value *argv,
  napi_value *result
);

NAPI_EXTERN napi_status NAPI_CDECL
napi_define_properties(
  napi_env env, napi_value object, size_t property_count,
  const napi_property_descriptor *properties
);

NAPI_EXTERN napi_status NAPI_CDECL
napi_create_bigint_int64(napi_env env, int64_t value, napi_value *result);

NAPI_EXTERN napi_status NAPI_CDECL
napi_create_promise(napi_env env, napi_deferred *deferred, napi_value *promise);

NAPI_EXTERN napi_status NAPI_CDECL
napi_create_string_utf8(napi_env env, const char *str, size_t length, napi_value *result);

NAPI_EXTERN napi_status NAPI_CDECL
napi_typeof(napi_env env, napi_value value, napi_valuetype *result);

NAPI_EXTERN napi_status NAPI_CDECL
napi_get_uv_event_loop(node_api_basic_env env, struct uv_loop_s **loop);
