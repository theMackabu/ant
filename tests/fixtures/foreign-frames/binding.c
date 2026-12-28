#include "frame_pointer.h"
#include <stdbool.h>
#include <stddef.h>

typedef struct napi_env__ *napi_env;
typedef struct napi_value__ *napi_value;
typedef struct napi_callback_info__ *napi_callback_info;
typedef napi_value (*napi_callback)(napi_env, napi_callback_info);

int napi_get_cb_info(napi_env, napi_callback_info, size_t *, napi_value *, napi_value *, void **);
int napi_get_value_int32(napi_env, napi_value, int32_t *);
int napi_create_int32(napi_env, int32_t, napi_value *);
int napi_get_undefined(napi_env, napi_value *);
int napi_call_function(napi_env, napi_value, napi_value, size_t, const napi_value *, napi_value *);
int napi_create_function(napi_env, const char *, size_t, napi_callback, void *, napi_value *);
int napi_has_named_property(napi_env, napi_value, const char *, bool *);
int napi_get_named_property(napi_env, napi_value, const char *, napi_value *);
int napi_set_named_property(napi_env, napi_value, const char *, napi_value);

static const struct {
  uintptr_t value;
  bool relative;
  bool indirect;
} cases[] = {
  {0}, {1}, {8}, {1, true}, {UINTPTR_MAX}, {UINTPTR_MAX - 7}, {1u << 30, true},
  {0, false, true}, {0, true, true}, {8, true, true}, {1u << 30, true, true}, {UINTPTR_MAX - 7, false, true},
};

enum { CASE_COUNT = sizeof(cases) / sizeof(cases[0]) };

static void call_through(void (*fn)(void *), void *arg, int kind) {
  if (kind < 0 || kind >= CASE_COUNT) return;
  uintptr_t record[4] = {0};
  uintptr_t here = (uintptr_t)record;
  uintptr_t value = cases[kind].value + (cases[kind].relative ? here : 0);
  if (cases[kind].indirect) record[0] = value;
  call_with_frame_pointer(fn, arg, cases[kind].indirect ? here : value);
}

typedef struct {
  void (*fn)(int);
  int kind;
} ffi_call_t;

static void run_ffi(void *data) {
  ffi_call_t *call = data;
  call->fn(call->kind);
}

__attribute__((visibility("default"))) void ffi_through(void (*fn)(int), int kind) {
  ffi_call_t call = { fn, kind };
  call_through(run_ffi, &call, kind);
}

typedef struct {
  napi_env env;
  napi_value fn, kind, result;
} addon_call_t;

static void run_addon(void *data) {
  addon_call_t *call = data;
  napi_value receiver;
  napi_get_undefined(call->env, &receiver);
  napi_call_function(call->env, receiver, call->fn, 1, &call->kind, &call->result);
}

static napi_value Addon_Through(napi_env env, napi_callback_info info) {
  size_t argc = 2;
  napi_value argv[2];
  int32_t kind = 0;
  napi_get_cb_info(env, info, &argc, argv, NULL, NULL);
  napi_get_value_int32(env, argv[1], &kind);
  addon_call_t call = { env, argv[0], argv[1], NULL };
  call_through(run_addon, &call, kind);
  return call.result;
}

__attribute__((visibility("default"))) napi_value napi_register_module_v1(napi_env env, napi_value exports) {
  bool on_register = false;
  napi_has_named_property(env, exports, "onRegister", &on_register);
  if (on_register) {
    addon_call_t call = { .env = env };
    int32_t kind = 0;
    napi_get_named_property(env, exports, "onRegister", &call.fn);
    napi_get_named_property(env, exports, "kind", &call.kind);
    napi_get_value_int32(env, call.kind, &kind);
    call_through(run_addon, &call, kind);
    return exports;
  }

  napi_value fn, count;
  napi_create_int32(env, CASE_COUNT, &count);
  napi_set_named_property(env, exports, "kinds", count);
  napi_create_function(env, "through", (size_t)-1, Addon_Through, NULL, &fn);
  napi_set_named_property(env, exports, "through", fn);
  return exports;
}
