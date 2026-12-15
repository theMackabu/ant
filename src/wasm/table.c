#include "wasm_internal.h"

static bool wasm_parse_table_descriptor(ant_t *js, ant_value_t descriptor, wasm_limits_t *limits, wasm_valkind_t *element, ant_value_t *err) {
  ant_value_t initial_val, maximum_val;
  const char *element_name;
  ant_offset_t element_len = 0;
  uint32_t initial, maximum = UINT32_MAX;

  if (!is_object_type(descriptor)) {
    *err = js_mkerr_typed(js, JS_ERR_TYPE, "WebAssembly.Table requires a descriptor object");
    return false;
  }

  element_name = get_str_prop(js, descriptor, "element", 7, &element_len);
  if (!element_name) {
    *err = js_mkerr_typed(js, JS_ERR_TYPE, "WebAssembly.Table descriptor requires an element type");
    return false;
  }
  if (element_len == 7 && memcmp(element_name, "anyfunc", 7) == 0) {
    *element = WASM_FUNCREF;
  } else {
    bool ok = false;
    *element = wasm_valkind_from_string(element_name, element_len, &ok);
    if (!ok || (*element != WASM_FUNCREF && *element != WASM_EXTERNREF)) {
      *err = js_mkerr_typed(js, JS_ERR_TYPE, "Unsupported WebAssembly.Table element type");
      return false;
    }
  }

  initial_val = js_get(js, descriptor, "initial");
  if (vtype(initial_val) == kTypeUndefined || !wasm_to_page_count(js, initial_val, &initial)) {
    *err = js_mkerr_typed(js, JS_ERR_TYPE, "WebAssembly.Table descriptor requires a valid initial length");
    return false;
  }

  maximum_val = js_get(js, descriptor, "maximum");
  if (vtype(maximum_val) != kTypeUndefined) {
    if (!wasm_to_page_count(js, maximum_val, &maximum)) {
      *err = js_mkerr_typed(js, JS_ERR_TYPE, "WebAssembly.Table descriptor maximum must be a valid length");
      return false;
    }
    if (maximum < initial) {
      *err = js_mkerr_typed(js, JS_ERR_RANGE, "WebAssembly.Table maximum must be greater than or equal to initial");
      return false;
    }
  }

  limits->min = initial;
  limits->max = maximum;
  *err = Ant_Value_Undefined;
  return true;
}

static void wasm_table_retain(ant_t *js, ant_value_t table, uint32_t index, ant_value_t value) {
  ant_value_t entries = js_get_slot(table, SLOT_AUX);
  if (vtype(entries) != kTypeArray) {
    entries = Ant_Array_Create(js);
    js_set_slot_wb(js, table, SLOT_AUX, entries);
  }

  js_arr_set_index(js, entries, (ant_offset_t)index, value);
}

ant_value_t js_wasm_table_length_getter(ant_params_t) {
  wasm_extern_handle_t *handle = wasm_extern_handle(call_this, WASM_EXTERN_TABLE);
  if (!handle) return js_mkerr_typed(js, JS_ERR_TYPE, "Expected a WebAssembly.Table");

  wasm_valkind_t element;
  return Ant_Value_FromNumber((double)sf_table_size(handle->external, &element));
}

ant_value_t js_wasm_table_get(ant_params_t) {
  wasm_extern_handle_t *handle = wasm_extern_handle(call_this, WASM_EXTERN_TABLE);
  if (!handle) return js_mkerr_typed(js, JS_ERR_TYPE, "Expected a WebAssembly.Table");

  uint32_t index;
  wasm_val_t val = {0};
  if (!nargs || !wasm_to_page_count(js, args[0], &index) || index >= sf_table_size(handle->external, &val.kind))
    return js_mkerr_typed(js, JS_ERR_RANGE, "WebAssembly.Table index out of bounds");

  val.of.bits = sf_table_get(handle->external, index);
  return wasm_value_to_js(js, &val);
}

static ant_value_t wasm_table_write(ant_t *js, ant_value_t table, bool grow, uint32_t index, ant_value_t value) {
  wasm_extern_handle_t *handle = wasm_extern_handle(table, WASM_EXTERN_TABLE);
  if (!handle) return js_mkerr_typed(js, JS_ERR_TYPE, "Expected a WebAssembly.Table");

  wasm_val_t val = {0};
  size_t old = sf_table_size(handle->external, &val.kind);
  if (!grow && index >= old)
    return js_mkerr_typed(js, JS_ERR_RANGE, "WebAssembly.Table index out of bounds");

  if (!js_value_to_wasm(js, value, val.kind, &val))
    return js_mkerr_typed(js, JS_ERR_TYPE, "WebAssembly.Table expects a WebAssembly function or null");
  if (!sf_table_write(wasm_store(js), handle->external, grow, index, val))
    return js_mkerr_typed(js, JS_ERR_RANGE, "WebAssembly.Table operation failed");

  bool funcref = val.kind == WASM_FUNCREF;
  if (!grow) {
    if (funcref) wasm_table_retain(js, table, index, value);
    return Ant_Value_Undefined;
  }

  if (funcref && vtype(value) != kTypeNull) {
    for (uint32_t i = 0; i < index; i++)
      wasm_table_retain(js, table, (uint32_t)old + i, value);
  }

  return Ant_Value_FromNumber((double)old);
}

ant_value_t js_wasm_table_set(ant_params_t) {
  uint32_t index;
  if (nargs < 2 || !wasm_to_page_count(js, args[0], &index))
    return js_mkerr_typed(js, JS_ERR_TYPE, "WebAssembly.Table.set requires an index and value");
  return wasm_table_write(js, call_this, false, index, args[1]);
}

ant_value_t js_wasm_table_grow(ant_params_t) {
  uint32_t delta;
  if (!nargs || !wasm_to_page_count(js, args[0], &delta))
    return js_mkerr_typed(js, JS_ERR_TYPE, "WebAssembly.Table.grow requires a count");
  return wasm_table_write(js, call_this, true, delta, nargs > 1 ? args[1] : Ant_Value_Null);
}

ant_value_t js_wasm_table_ctor(ant_params_t) {
  wasm_limits_t limits;
  wasm_valkind_t element;
  ant_value_t err;

  if (vtype(call_new_target) == kTypeUndefined)
    return js_mkerr_typed(js, JS_ERR_TYPE, "WebAssembly.Table constructor requires 'new'");
  if (!wasm_parse_table_descriptor(js, nargs ? args[0] : Ant_Value_Undefined, &limits, &element, &err))
    return err;

  sf_extern_t *external = sf_table_new(limits.min, limits.max, element);
  if (!external) return js_mkerr_typed(js, JS_ERR_RANGE, "Invalid WebAssembly.Table size");

  ant_value_t table = wasm_wrap_extern_object(js, WASM_EXTERN_TABLE, external, Ant_Value_Undefined);
  if (is_err(table) || nargs < 2) return table;

  for (uint32_t i = 0; i < limits.min; i++) {
    err = wasm_table_write(js, table, false, i, args[1]);
    if (is_err(err)) return err;
  }

  return table;
}
