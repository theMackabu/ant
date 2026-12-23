#include <stddefer.h>

#include "wasm_internal.h"

static ant_value_t wasm_call_failure(ant_t *js, const sf_error_t *error) {
  if (js->wasm_pending_import_throw) return js_throw(js, wasm_consume_pending_import_throw(js));
  if (!error->exited) return js_throw(js, wasm_make_runtime_error(js, error->message));
  if (error->code) exit(error->code);
  return Ant_Value_Undefined;
}

static ant_value_t wasm_results_to_js(ant_t *js, const wasm_val_t *results, size_t count) {
  if (count == 0) return Ant_Value_Undefined;
  if (count == 1) return wasm_value_to_js(js, results);

  GC_ROOT_SCOPE(mark, js);
  ant_value_t arr = Ant_Array_Create(js);
  GC_ROOT_PIN(js, arr);

  for (size_t i = 0; i < count; i++)
    js_arr_push(js, arr, wasm_value_to_js(js, &results[i]));

  return arr;
}

static ant_value_t js_wasm_exported_func_call(ant_params_t) {
  ant_value_t state = js_get_slot(call_func, SLOT_DATA);
  wasm_func_handle_t *handle = js_get_native(state, WASM_FUNC_STATE_TAG);
  if (!handle) return js_mkerr(js, "Invalid WebAssembly function");

  GC_ROOT_SCOPE(mark, js);
  ant_value_t owner = js_get_slot(state, SLOT_ENTRIES);
  GC_ROOT_PIN(js, owner);

  const wasm_valkind_t *params = handle->params;
  size_t count = handle->param_count, nresults = handle->result_count;
  if (count > (size_t)nargs) return js_mkerr_typed(js, JS_ERR_TYPE, "Missing WebAssembly argument");

  js->wasm_call_depth++;
  defer js->wasm_call_depth--;

  wasm_val_t local[WASM_INLINE_VALUES] = {0};
  size_t total = count + nresults;
  wasm_val_t *values = total <= WASM_INLINE_VALUES ? local : calloc(total, sizeof(*values));
  if (!values) return Ant_Error_CreateOutOfMemory(js);
  defer { if (values != local) free(values); }

  for (size_t i = 0; i < count; i++) {
    if (!js_value_to_wasm(js, args[i], params[i], &values[i]))
      return js_mkerr_typed(js, JS_ERR_TYPE, "Unsupported WebAssembly argument type");
  }

  sf_error_t error = {0};
  wasm_val_t *results = values + count;

  wasm_clear_pending_import_throw(js);
  bool ok = sf_call(handle->instance, handle->index, values, count, results, nresults, &error);
  wasm_sync_memory_views(js);

  if (!ok) return wasm_call_failure(js, &error);
  return wasm_results_to_js(js, results, nresults);
}

static void wasm_func_state_finalize(ant_t *js, ant_object_t *obj) {
  ant_value_t value = js_obj_from_ptr(obj);
  free(js_get_native(value, WASM_FUNC_STATE_TAG));
  js_clear_native(value, WASM_FUNC_STATE_TAG);
}

ant_value_t wasm_wrap_func(ant_t *js, ant_value_t owner, size_t index) {
  ant_value_t cache = js_get_slot(owner, SLOT_AUX);
  ant_value_t fn = js_arr_get(js, cache, (ant_offset_t)index);
  if (is_callable(fn)) return fn;

  wasm_module_handle_t *module = wasm_module_handle(js_get_slot(owner, SLOT_CTOR));
  if (!module) return js_mkerr(js, "Invalid WebAssembly module");

  wasm_func_handle_t *handle = malloc(sizeof(*handle));
  if (!handle) return Ant_Error_CreateOutOfMemory(js);

  handle->instance = js_get_native(owner, WASM_INSTANCE_NATIVE_TAG);
  handle->module = module->module;
  handle->index = index;
  sf_signature(handle->module, index, &handle->params, &handle->param_count, &handle->result_count);

  ant_value_t state = Ant_Object_CreateBare(js);
  js_set_native(state, handle, WASM_FUNC_STATE_TAG);
  js_set_slot_wb(js, state, SLOT_ENTRIES, owner);
  js_set_finalizer(state, wasm_func_state_finalize);

  fn = js_heavy_mkfun(js, js_wasm_exported_func_call, state);
  js_arr_set_index(js, cache, (ant_offset_t)index, fn);
  return fn;
}
