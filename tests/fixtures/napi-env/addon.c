#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct napi_env__ *napi_env;
typedef struct napi_value__ *napi_value;
typedef struct napi_ref__ *napi_ref;
typedef struct napi_callback_info__ *napi_callback_info;
typedef int napi_status;
typedef napi_value (*napi_callback)(napi_env, napi_callback_info);
typedef void (*napi_finalize)(napi_env, void *, void *);

typedef struct {
  const char *error_message;
  void *engine_reserved;
  uint32_t engine_error_code;
  napi_status error_code;
} napi_extended_error_info;

extern napi_status napi_create_function(napi_env, const char *, size_t, napi_callback, void *, napi_value *);
extern napi_status napi_create_int32(napi_env, int32_t, napi_value *);
extern napi_status napi_create_object(napi_env, napi_value *);
extern napi_status napi_create_reference(napi_env, napi_value, uint32_t, napi_ref *);
extern napi_status napi_create_string_utf8(napi_env, const char *, size_t, napi_value *);
extern napi_status napi_delete_reference(napi_env, napi_ref);
extern napi_status napi_get_cb_info(napi_env, napi_callback_info, size_t *, napi_value *, napi_value *, void **);
extern napi_status napi_get_instance_data(napi_env, void **);
extern napi_status napi_get_last_error_info(napi_env, const napi_extended_error_info **);
extern napi_status napi_get_value_int32(napi_env, napi_value, int32_t *);
extern napi_status napi_get_undefined(napi_env, napi_value *);
extern napi_status napi_set_instance_data(napi_env, void *, napi_finalize, void *);
extern napi_status napi_set_named_property(napi_env, napi_value, const char *, napi_value);
extern napi_status napi_wrap(napi_env, napi_value, void *, napi_finalize, void *, napi_ref *);
extern napi_status node_api_get_module_file_name(napi_env, const char **);
extern napi_status node_api_post_finalizer(napi_env, napi_finalize, void *, void *);

enum { RELEASE, POST, MISUSE };

typedef struct {
  const char *name;
  int released;
  int posted;
  int foreign;
} state_t;

typedef struct {
  state_t *owner;
  napi_ref held;
  char bytes[1024];
} payload_t;

static state_t *state_of(napi_env env) {
  void *data = NULL;
  napi_get_instance_data(env, &data);
  return data;
}

static void finish(napi_env env, void *data, void *hint) {
  printf("%s done\n", ((state_t *)data)->name);
  fflush(stdout);
  free(data);
}

static void after_gc(napi_env env, void *data, void *hint) {
  napi_value object;
  if (napi_create_object(env, &object) == 0) state_of(env)->posted++;
}

static void release(napi_env env, void *data, void *hint) {
  payload_t *payload = data;
  state_t *state = state_of(env);
  if (state != payload->owner) payload->owner->foreign++;
  napi_delete_reference(env, payload->held);
  free(payload);
  state->released++;
}

static void release_and_post(napi_env env, void *data, void *hint) {
  release(env, data, hint);
  node_api_post_finalizer(env, after_gc, NULL, NULL);
}

static void misuse(napi_env env, void *data, void *hint) {
  napi_value object;
  napi_create_object(env, &object);
}

static napi_value wrap(napi_env env, napi_callback_info info) {
  static const napi_finalize finalizers[] = { release, release_and_post, misuse };
  size_t argc = 2;
  napi_value argv[2], held;
  int32_t kind = RELEASE;
  napi_get_cb_info(env, info, &argc, argv, NULL, NULL);
  napi_get_value_int32(env, argv[1], &kind);

  payload_t *payload = calloc(1, sizeof(*payload));
  payload->owner = state_of(env);
  napi_create_object(env, &held);
  napi_create_reference(env, held, 0, &payload->held);
  napi_wrap(env, argv[0], payload, finalizers[kind], NULL, NULL);
  return NULL;
}

static napi_value fail(napi_env env, napi_callback_info info) {
  napi_get_undefined(env, NULL);
  return NULL;
}

static napi_value last_error(napi_env env, napi_callback_info info) {
  const napi_extended_error_info *error = NULL;
  napi_value result;
  napi_get_last_error_info(env, &error);
  napi_create_int32(env, error->error_code, &result);
  return result;
}

static napi_value text(napi_env env, const char *value) {
  napi_value result;
  napi_create_string_utf8(env, value, SIZE_MAX, &result);
  return result;
}

static napi_value name(napi_env env, napi_callback_info info) {
  return text(env, state_of(env)->name);
}

static napi_value file(napi_env env, napi_callback_info info) {
  const char *path = NULL;
  node_api_get_module_file_name(env, &path);
  return text(env, path);
}

static napi_value counts(napi_env env, napi_callback_info info) {
  const state_t *state = state_of(env);
  char line[96];
  snprintf(line, sizeof(line), "%d %d %d", state->released, state->posted, state->foreign);
  return text(env, line);
}

#ifdef IN_GC
__attribute__((visibility("default"))) int32_t node_api_module_get_api_version_v1(void) {
  return INT32_MAX;
}
#endif

__attribute__((visibility("default"))) napi_value napi_register_module_v1(napi_env env, napi_value exports) {
  static const struct { const char *name; napi_callback callback; } functions[] = {
    { "wrap", wrap }, { "fail", fail }, { "lastError", last_error },
    { "name", name }, { "file", file }, { "counts", counts },
  };

  state_t *state = calloc(1, sizeof(*state));
  state->name = NAME;
  napi_set_instance_data(env, state, finish, NULL);

  for (size_t i = 0; i < sizeof(functions) / sizeof(*functions); i++) {
    napi_value function;
    napi_create_function(env, functions[i].name, SIZE_MAX, functions[i].callback, NULL, &function);
    napi_set_named_property(env, exports, functions[i].name, function);
  }
  return exports;
}
