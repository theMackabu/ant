#include "shim.h"
#include "_cgo_export.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif

static const char external_tag = 0;

uintptr_t ant_go_thread(void) {
#ifdef _WIN32
  return (uintptr_t)GetCurrentThreadId();
#else
  return (uintptr_t)pthread_self();
#endif
}

static void Host_Finalize(void *data) {
  antGoFinalize((uintptr_t)data);
}

static bool Host_Call(ant_t *js, const ant_embed_call_t *call, ant_value_t *result) {
  return antGoCall((uintptr_t)call->data, (ant_embed_call_t *)call, result);
}

static bool Host_Resolve(ant_t *js, const char *specifier, const char *referrer, void *data, ant_value_t *result) {
  return antGoResolve((uintptr_t)data, (char *)specifier, (char *)referrer, result);
}

static bool Host_Load(ant_t *js, const char *key, void *data, ant_value_t *result) {
  return antGoLoad((uintptr_t)data, (char *)key, result);
}

static void Host_Uncaught(ant_t *js, ant_value_t promise, ant_value_t reason, void *data) {
  antGoUncaught((uintptr_t)data, promise, reason);
}

uintptr_t ant_go_external_data(ant_value_t value) {
  return (uintptr_t)Ant_Embed_ExternalData(value, &external_tag);
}

ant_value_t ant_go_create_external(ant_t *js, uintptr_t data) {
  return Ant_Embed_CreateExternal(js, &external_tag, (void *)data, Host_Finalize);
}

void ant_go_set_module_loader(ant_t *js, uintptr_t data) {
  if (data) Ant_Embed_SetModuleLoader(js, Host_Resolve, Host_Load, (void *)data);
  else Ant_Embed_SetModuleLoader(js, NULL, NULL, NULL);
}

void ant_go_set_uncaught_handler(ant_t *js, uintptr_t data) {
  if (data) Ant_Embed_SetUncaughtHandler(js, Host_Uncaught, (void *)data);
  else Ant_Embed_SetUncaughtHandler(js, NULL, NULL);
}

ant_value_t ant_go_create_function(
  ant_t *js, const char *name, size_t name_len, uint32_t arity, uintptr_t data
) {
  return Ant_Embed_CreateFunction(js, name, name_len, arity, Host_Call, (void *)data, Host_Finalize);
}
