#include "cfunc.h"
#include "errors.h"
#include "internal.h"
#include "props.h"
#include "modules/microtasks.h"
#include "silver/engine.h"
#include "utf8.h"
#include "wasm_embed.h"

static double deadline;
static bool timed_out;

bool ant_wasm_should_interrupt(ant_t *js) {
  if (js->wasm_interrupt_enabled && !timed_out)
    timed_out = ant_wasm_now_ms() >= deadline;
  return timed_out;
}

void ant_wasm_begin(ant_t *js, uint32_t timeout) {
  timed_out = false;
  js->wasm_interrupt_ticks = 0;
  js->wasm_interrupt_enabled = timeout != 0;
  if (timeout) deadline = ant_wasm_now_ms() + timeout;
}

bool ant_wasm_finish(ant_t *js) {
  bool expired = ant_wasm_should_interrupt(js);
  js->wasm_interrupt_enabled = false;
  timed_out = false;
  Ant_Exception_Clear(js);
  if (expired) ant_microtasks_discard(js);
  return expired;
}

size_t ant_wasm_wtf8(const uint16_t *input, size_t count, char *output) {
  size_t written = 0;
  bool surrogate = false;
  for (size_t i = 0; i < count; i++) {
    uint16_t unit = input[i];
    if (unit < 128) output[written++] = (char)unit;
    else {
      surrogate |= (unit & 0xfc00) == 0xd800;
      written += utf16_code_unit_to_wtf8(unit, output + written);
    }
  }
  if (surrogate) written = wtf8_join_surrogate_pairs(output, written);
  output[written] = 0;
  return written;
}

size_t ant_wasm_utf16(const char *input, size_t len, uint16_t *output) {
  size_t count = 0;
  while (count < len && (uint8_t)input[count] < 128) {
    output[count] = (uint8_t)input[count];
    count++;
  }
  utf16_iterator_t it = utf16_iterator(input + count, len - count);
  while (count < len && utf16_next_code_unit(&it, &output[count])) count++;
  return count;
}

bool ant_wasm_define(ant_t *js, ant_value_t object, const char *bytes, size_t len, ant_value_t value) {
  GC_ROOT_SCOPE(mark, js);
  GC_ROOT_PIN(js, value);
  const char *key = intern_string(js, bytes, len);
  return key && !is_err(mkprop_interned_exact(js, object, key, value, 0));
}

ant_value_t ant_wasm_bigint(ant_t *js, const char *text, size_t len) {
  bool negative = len && text[0] == '-';
  return js_mkbigint(js, text + negative, len - negative, negative);
}

bool ant_wasm_object(ant_value_t value) {
  return vtype(value) == kTypeObject;
}

bool ant_wasm_failed(ant_value_t value) {
  return is_err(value);
}

extern bool ant_invoke_host(ant_t *, uint32_t, const ant_value_t *, size_t, ant_value_t *);

static ant_value_t host_call(ant_params_t) {
  ant_value_t id = js_get_slot(js_as_obj(call_func), SLOT_DATA);
  ant_value_t result = Ant_Value_Undefined;
  if (vtype(id) != kTypeNumber || nargs < 0)
    return js_mkerr_typed(js, JS_ERR_INTERNAL, "Invalid host function");
  if (ant_invoke_host(js, (uint32_t)Ant_Value_AsNumberUnchecked(id), args, (size_t)nargs, &result))
    return result;

  Ant_Exception_Clear(js);
  GC_ROOT_SCOPE(mark, js);
  GC_ROOT_PIN(js, result);
  size_t len = 0;
  const char *message = js_getstr(js, result, &len);
  return message ? js_mkerr_typed(js, JS_ERR_TYPE, "%.*s", (int)len, message)
                 : js_mkerr_typed(js, JS_ERR_TYPE, "Host function failed");
}

ant_value_t ant_wasm_function(ant_t *js, uint32_t id) {
  return js_heavy_mkfun(js, host_call, Ant_Value_FromNumber(id));
}

static bool error_data_prop(
  ant_t *js, ant_value_t obj, const char *key, size_t key_length, ant_value_t *out
) {
  for (int depth = 0; is_object_type(obj) && depth < 64; depth++) {
    if (js_try_get_own_data_prop(js, obj, key, key_length, out)) return true;
    prop_meta_t meta;
    if (is_proxy(obj) || lookup_string_prop_meta(js, obj, key, key_length, &meta)) return false;
    obj = js_get_proto(js, obj);
  }
  return false;
}

void ant_wasm_error(ant_t *js, ant_value_t thrown, ant_value_t *name, ant_value_t *message, ant_value_t *stack) {
  if (vtype(thrown) == kTypeString) *message = thrown;
  if (!is_object_type(thrown)) return;
  GC_ROOT_SCOPE(mark, js);
  GC_ROOT_PIN(js, *name);
  GC_ROOT_PIN(js, *message);
  bool plain = error_data_prop(js, thrown, "name", 4, name) &&
    error_data_prop(js, thrown, "message", 7, message);
  js_try_get_own_data_prop(js, thrown, "stack", 5, stack);
  if (plain && vtype(*stack) != kTypeString)
    *stack = Ant_Error_ConsumeMarker(js, js_error_stack_value(js, thrown));
}
