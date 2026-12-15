#include "wasm_internal.h"

ant_value_t js_wasm_global_value_getter(ant_params_t) {
  wasm_extern_handle_t *handle = wasm_extern_handle(call_this, WASM_EXTERN_GLOBAL);
  if (!handle) return js_mkerr_typed(js, JS_ERR_TYPE, "Expected a WebAssembly.Global");

  wasm_val_t value = {0};
  sf_global_get(handle->external, &value);
  return wasm_value_to_js(js, &value);
}

ant_value_t js_wasm_global_value_setter(ant_params_t) {
  wasm_extern_handle_t *handle = wasm_extern_handle(call_this, WASM_EXTERN_GLOBAL);
  if (!handle) return js_mkerr_typed(js, JS_ERR_TYPE, "Expected a WebAssembly.Global");
  if (nargs < 1) return Ant_Value_Undefined;

  wasm_val_t value = {0};
  if (!sf_global_get(handle->external, &value))
    return js_mkerr_typed(js, JS_ERR_TYPE, "WebAssembly.Global is immutable");

  bool stored =
    js_value_to_wasm(js, args[0], value.kind, &value) &&
    sf_global_set(wasm_store(js), handle->external, value);
  if (!stored) return js_mkerr_typed(js, JS_ERR_TYPE, "Unsupported global value");

  if (value.kind == WASM_FUNCREF) js_set_slot_wb(js, call_this, SLOT_AUX, args[0]);
  return Ant_Value_Undefined;
}

ant_value_t js_wasm_global_value_of(ant_params_t) {
  return js_wasm_global_value_getter(js, NULL, 0, Ant_Value_Undefined, call_this, call_func);
}

ant_value_t js_wasm_global_ctor(ant_params_t) {
  ant_value_t descriptor;
  ant_value_t mutable_val;
  
  const char *value_type;
  ant_offset_t value_type_len = 0;
  bool ok = false;
  
  wasm_valkind_t kind;
  wasm_val_t initial;

  if (vtype(call_new_target) == kTypeUndefined)
    return js_mkerr_typed(js, JS_ERR_TYPE, "WebAssembly.Global constructor requires 'new'");
  if (nargs < 1 || !is_object_type(args[0]))
    return js_mkerr_typed(js, JS_ERR_TYPE, "WebAssembly.Global requires a descriptor object");

  descriptor = args[0];
  value_type = get_str_prop(js, descriptor, "value", 5, &value_type_len);
  if (!value_type)
    return js_mkerr_typed(js, JS_ERR_TYPE, "WebAssembly.Global descriptor requires a value type");

  kind = wasm_valkind_from_string(value_type, value_type_len, &ok);
  if (!ok)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Unsupported WebAssembly.Global value type");

  mutable_val = js_get(js, descriptor, "mutable");
  if (is_err(mutable_val)) return mutable_val;

  bool is_ref = kind == WASM_EXTERNREF || kind == WASM_FUNCREF;
  ant_value_t zero = is_ref ? Ant_Value_Null : Ant_Value_FromNumber(0);
  if (!js_value_to_wasm(js, nargs >= 2 ? args[1] : zero, kind, &initial))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Unsupported WebAssembly.Global initial value");

  sf_extern_t *global = sf_global_new(wasm_store(js), initial, js_truthy(js, mutable_val));
  if (!global) return js_mkerr_typed(js, JS_ERR_TYPE, "Unsupported WebAssembly.Global value");

  ant_value_t obj = wasm_wrap_extern_object(js, WASM_EXTERN_GLOBAL, global, Ant_Value_Undefined);
  if (is_err(obj)) return obj;

  if (kind == WASM_FUNCREF && nargs >= 2) js_set_slot_wb(js, obj, SLOT_AUX, args[1]);
  return obj;
}
