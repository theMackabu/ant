#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#include "wire.h"
#include "bridge.h"
#include "response.h"
#include "embed.h"
#include "errors.h"
#include "modules/microtasks.h"

ant_wasm_runtime_t *active_runtime;

bool ant_wasm_should_interrupt(ant_t *js) {
  return active_runtime && active_runtime->js == js &&
    ant_wasm_deadline_expired(active_runtime);
}

ANT_WASM_EXPORT("ant_alloc")
void *ant_wasm_alloc(uint32_t size) {
  return size ? malloc(size) : NULL;
}

ANT_WASM_EXPORT("ant_free")
void ant_wasm_free(void *pointer) {
  free(pointer);
}

ANT_WASM_EXPORT("ant_create")
ant_wasm_runtime_t *ant_wasm_create(void) {
  if (active_runtime) return NULL;

  ant_wasm_runtime_t *runtime = calloc(1, sizeof(*runtime));
  if (!runtime) return NULL;

  volatile char stack_base;
  const ant_embed_options_t options = { .stack_base = (void *)&stack_base };
  runtime->js = Ant_Embed_Create(&options);
  if (!runtime->js) {
    free(runtime);
    return NULL;
  }

  active_runtime = runtime;
  return runtime;
}

ANT_WASM_EXPORT("ant_destroy")
void ant_wasm_destroy(ant_wasm_runtime_t *runtime) {
  if (!runtime) return;
  
  ant_microtasks_discard(runtime->js);
  if (active_runtime == runtime) active_runtime = NULL;
  
  Ant_Embed_Destroy(runtime->js);
  clear_last_result(runtime);
  free(runtime);
}

ANT_WASM_EXPORT("ant_result_length")
uint32_t ant_wasm_result_length(const ant_wasm_runtime_t *runtime) {
  return runtime ? runtime->last_result_length : 0;
}

ANT_WASM_EXPORT("ant_release_result")
void ant_wasm_release_result(ant_wasm_runtime_t *runtime) {
  clear_last_result(runtime);
}

ANT_WASM_EXPORT("ant_set_global")
const uint8_t *ant_wasm_set_global(
  ant_wasm_runtime_t *runtime,
  const uint8_t *name, uint32_t name_units,
  const uint8_t *wire_value, uint32_t wire_length,
  int32_t function_id
) {
  if (!runtime || !name) return NULL;

  ant_t *js = runtime->js;
  volatile char stack_base;
  Ant_Embed_SetStackBase(js, (void *)&stack_base);

  GC_ROOT_SCOPE(root_mark, js);
  ant_value_t value = Ant_Value_Undefined;
  GC_ROOT_PIN(js, value);
  
  if (function_id >= 0)
    value = js_heavy_mkfun(js, host_function_call, Ant_Value_FromNumber((double)function_id));
  else if (!wire_value || !wire_decode(js, wire_value, wire_length, &value)) {
    return serialize_transfer_error(runtime);
  }

  if (is_err(value)) {
    ant_value_t payload = error_payload(runtime, value);
    return serialize_value(runtime, ANT_WASM_RESPONSE_ERROR, payload);
  }

  size_t name_length = 0;
  char *name_bytes = wire_utf16_to_wtf8(name, name_units, &name_length);
  
  const char *interned_name = name_bytes ? intern_string(js, name_bytes, name_length) : NULL;
  free(name_bytes);
  
  ant_value_t set_result = interned_name
    ? mkprop_interned_exact(js, js->global, interned_name, value, 0)
    : js_mkerr_typed(js, JS_ERR_INTERNAL, "Unable to intern global name");
  
  if (is_err(set_result)) {
    ant_value_t payload = error_payload(runtime, set_result);
    return serialize_value(runtime, ANT_WASM_RESPONSE_ERROR, payload);
  }

  return serialize_value(runtime, ANT_WASM_RESPONSE_OK, Ant_Value_Undefined);
}

ANT_WASM_EXPORT("ant_eval")
const uint8_t *ant_wasm_eval(
  ant_wasm_runtime_t *runtime, const uint8_t *source_units, 
  uint32_t source_unit_count, uint32_t timeout_ms
) {
  if (!runtime || !source_units) return NULL;

  size_t source_length = 0;
  char *source = wire_utf16_to_wtf8(source_units, source_unit_count, &source_length);
  if (!source) return NULL;

  ant_t *js = runtime->js;
  volatile char stack_base;
  Ant_Embed_SetStackBase(js, (void *)&stack_base);
  
  js->wasm_interrupt_ticks = 0;
  js->wasm_interrupt_enabled = timeout_ms > 0;
  
  runtime->timed_out = false;
  runtime->deadline_ms = js->wasm_interrupt_enabled
    ? ant_wasm_now_ms() + (double)timeout_ms : 0.0;

  GC_ROOT_SCOPE(root_mark, js);
  ant_value_t result = Ant_Value_Undefined;
  
  GC_ROOT_PIN(js, result);
  bool ok = Ant_Embed_Eval(js, source, source_length, &result);
  if (!runtime->timed_out) Ant_Embed_RunMicrotasks(js);

  const uint8_t *response = NULL;
  if (!runtime->timed_out) {
    if (!ok) result = error_payload(runtime, result);
    response = serialize_value(runtime, ok ? ANT_WASM_RESPONSE_OK : ANT_WASM_RESPONSE_ERROR, result);
  }
  
  if (runtime->timed_out) {
    Ant_Exception_Clear(js);
    ant_microtasks_discard(js);
    response = serialize_timeout(runtime);
  } else if (!response) response = serialize_transfer_error(runtime);

  js->wasm_interrupt_enabled = false;
  runtime->deadline_ms = 0.0;
  free(source);
  
  return response;
}
