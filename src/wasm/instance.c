#include <stddefer.h>

#include "wasm_internal.h"
#include "foreign_call.h"

static void wasm_instance_finalize(ant_t *js, ant_object_t *obj) {
  ant_value_t value = js_obj_from_ptr(obj);
  sf_instance_t *instance = js_get_native(value, WASM_INSTANCE_NATIVE_TAG);
  if (!instance) return;

  ant_ptr_pair_remove(&js->wasm_instance_owners, (uintptr_t)instance, 0);
  sf_instance_free(instance);
  js_clear_native(value, WASM_INSTANCE_NATIVE_TAG);
}

ant_value_t js_wasm_instance_exports_getter(ant_params_t) {
  if (!js_check_brand(call_this, BRAND_WASM_INSTANCE)) return js_mkerr_typed(js, JS_ERR_TYPE, "Expected a WebAssembly.Instance");
  return js_get_slot(call_this, SLOT_ENTRIES);
}

static bool wasm_import_callback(
  ant_t *js, ant_value_t fn,
  const wasm_val_t *args, size_t count,
  wasm_val_t *results, size_t nresults
) {
  ANT_FOREIGN_REQUIRE(js, ANT_FOREIGN_WASM);
  wasm_sync_memory_views(js);

  ant_value_t local[WASM_INLINE_VALUES];
  gc_temp_root_scope_t roots;
  gc_temp_root_scope_begin_with(js, &roots, local, WASM_INLINE_VALUES);
  defer gc_temp_root_scope_end(&roots);

  ant_value_t *argv = gc_temp_root_slots(&roots, count);
  if (count && !argv) return false;
  for (size_t i = 0; i < count; i++) argv[i] = wasm_value_to_js(js, &args[i]);

  ant_value_t result = sv_vm_call(js->vm, js, fn, Ant_Value_Undefined, argv, (int)count, NULL, Ant_Value_Undefined);
  if (is_err(result)) {
    wasm_set_pending_import_throw(js, Ant_Exception_Value(js, result));
    return false;
  }

  if (nresults > 1 && vtype(result) != kTypeArray) return false;
  for (size_t i = 0; i < nresults; i++) {
    ant_value_t item = nresults == 1 ? result : js_arr_get(js, result, (ant_offset_t)i);
    if (!js_value_to_wasm(js, item, results[i].kind, &results[i])) return false;
  }

  return true;
}

static bool wasm_import_slot_callback(
  ant_t *js, ant_value_t fn, const sf_function_types_t *types,
  const uint64_t *args, uint64_t *results
) {
  ANT_FOREIGN_REQUIRE(js, ANT_FOREIGN_WASM);
  wasm_sync_memory_views(js);

  ant_value_t local[WASM_INLINE_VALUES];
  gc_temp_root_scope_t roots;
  gc_temp_root_scope_begin_with(js, &roots, local, WASM_INLINE_VALUES);
  defer gc_temp_root_scope_end(&roots);

  size_t count = types->param_count, nresults = types->result_count;
  ant_value_t *argv = gc_temp_root_slots(&roots, count);
  if (count && !argv) return false;
  for (size_t i = 0; i < count; i++) argv[i] = wasm_slot_to_js(js, types->params[i], args[i]);

  sv_callback_t callback = sv_callback_prepare(js, fn, Ant_Value_Undefined);
  ant_value_t result = sv_callback_call(js->vm, js, &callback, argv, (int)count);
  if (is_err(result)) {
    wasm_set_pending_import_throw(js, Ant_Exception_Value(js, result));
    return false;
  }

  if (nresults == 0) return true;
  if (nresults == 1) return js_value_to_wasm_slot(js, result, types->results[0], results);
  if (vtype(result) != kTypeArray) return false;

  for (size_t i = 0; i < nresults; i++) {
    ant_value_t item = js_arr_get(js, result, (ant_offset_t)i);
    if (!js_value_to_wasm_slot(js, item, types->results[i], &results[i])) return false;
  }

  return true;
}

static bool wasm_bind_function(sf_bindings_t *bindings, sf_module_t *module, size_t pos, ant_value_t value) {
  ant_value_t state = js_get_slot(value, SLOT_DATA);
  if (!is_object_type(state)) return false;

  wasm_func_handle_t *func = js_get_native(state, WASM_FUNC_STATE_TAG);
  if (!func) return false;

  return sf_bind_function(bindings, module, pos, func->instance, func->module, func->index);
}

static ant_value_t wasm_lookup_import(ant_t *js, ant_value_t imports, const sf_descriptor_t *d) {
  if (!is_object_type(imports)) return Ant_Value_Undefined;

  ant_value_t ns = js_getprop_fallback_len(js, imports, d->module, d->module_len);
  if (is_err(ns)) return ns;
  if (!is_object_type(ns)) return Ant_Value_Undefined;

  return js_getprop_fallback_len(js, ns, d->name, d->name_len);
}

static ant_value_t wasm_bind_func_import(
  ant_t *js, sf_bindings_t *bindings,
  sf_module_t *module, size_t pos,
  ant_value_t value
) {
  if (!is_callable(value)) return wasm_make_link_error(js, "Missing function import");
  if (wasm_bind_function(bindings, module, pos, value)) return Ant_Value_Undefined;

  sf_bind_callback(bindings, wasm_store(js), module, pos, js, value, wasm_import_callback, wasm_import_slot_callback);
  return Ant_Value_Undefined;
}

static ant_value_t wasm_bind_extern_import(
  ant_t *js, sf_bindings_t *bindings,
  sf_module_t *module, size_t pos,
  const sf_descriptor_t *d, ant_value_t *value
) {
  wasm_extern_handle_t *handle = wasm_extern_handle(*value, d->kind);
  bool coercible =
    d->kind == WASM_EXTERN_GLOBAL && !d->is_mutable &&
    (vtype(*value) != kTypeUndefined || d->global == WASM_EXTERNREF);

  if (!handle && coercible) {
    wasm_val_t initial;
    if (!js_value_to_wasm(js, *value, d->global, &initial))
      return wasm_make_link_error(js, "Invalid global import");

    sf_extern_t *global = sf_global_new(wasm_store(js), initial, false);
    if (!global) return wasm_make_link_error(js, "Unsupported global import");

    *value = wasm_wrap_extern_object(js, WASM_EXTERN_GLOBAL, global, Ant_Value_Undefined);
    if (is_err(*value)) return *value;
    handle = wasm_extern_handle(*value, d->kind);
  }

  if (!handle) return wasm_make_link_error(js, "Missing or incompatible WebAssembly import");
  sf_bind_extern(bindings, module, pos, handle->external);
  return Ant_Value_Undefined;
}

static ant_value_t wasm_bind_imports(
  ant_t *js, sf_module_t *module,
  sf_bindings_t *bindings,
  ant_value_t imports, ant_value_t retained
) {
  bool wasi;
  ant_value_t err = wasm_configure_wasi(js, module, imports, bindings, &wasi);
  if (is_err(err)) return err;

  sf_descriptor_t d;
  for (size_t i = 0; sf_descriptor(module, true, i, &d); i++) {
    if (wasi && wasm_is_wasi_import(&d)) {
      js_arr_push(js, retained, Ant_Value_Undefined);
      continue;
    }

    ant_value_t value = wasm_lookup_import(js, imports, &d);
    if (is_err(value)) return value;

    err = d.kind == WASM_EXTERN_FUNC
      ? wasm_bind_func_import(js, bindings, module, i, value)
      : wasm_bind_extern_import(js, bindings, module, i, &d, &value);
    if (vtype(err) != kTypeUndefined) return err;

    js_arr_push(js, retained, value);
  }

  return Ant_Value_Undefined;
}

static ant_value_t wasm_export_value(
  ant_t *js, ant_value_t owner,
  sf_instance_t *instance, sf_module_t *module,
  size_t pos, const sf_descriptor_t *d
) {
  if (d->kind == WASM_EXTERN_FUNC) return wasm_wrap_func(js, owner, d->index);

  sf_descriptor_t import;
  for (size_t i = 0; sf_descriptor(module, true, i, &import); i++) {
    if (import.kind == d->kind && import.index == d->index)
      return js_arr_get(js, js_get_slot(owner, SLOT_MAP), (ant_offset_t)i);
  }

  return wasm_wrap_extern_object(js, d->kind, sf_export(instance, module, pos), owner);
}

static void wasm_register_table_owners(ant_t *js, sf_module_t *module, ant_value_t retained, ant_value_t instance) {
  sf_descriptor_t d;
  for (size_t i = 0; sf_descriptor(module, true, i, &d); i++) {
    if (d.kind != WASM_EXTERN_TABLE) continue;

    ant_value_t table = js_arr_get(js, retained, (ant_offset_t)i);
    ant_value_t owners = js_get_slot(table, SLOT_MAP);
    if (vtype(owners) != kTypeArray) {
      owners = Ant_Array_Create(js);
      js_set_slot_wb(js, table, SLOT_MAP, owners);
    }

    js_arr_push(js, owners, instance);
  }
}

ant_value_t wasm_instantiate_module(ant_t *js, ant_value_t module_obj, ant_value_t import_obj, ant_value_t *out_instance) {
  *out_instance = Ant_Value_Undefined;
  wasm_module_handle_t *handle = wasm_module_handle(module_obj);
  if (!handle) return js_mkerr_typed(js, JS_ERR_TYPE, "Expected a WebAssembly.Module");

  GC_ROOT_SCOPE(mark, js);
  GC_ROOT_PIN(js, module_obj);
  ant_value_t retained = Ant_Array_Create(js);
  GC_ROOT_PIN(js, retained);

  sf_module_t *module = handle->module;
  sf_bindings_t *bindings = sf_bindings_new();
  defer sf_bindings_free(bindings);

  ANT_FOREIGN_CALL_SCOPE(foreign, js, ANT_FOREIGN_WASM);

  ant_value_t err = wasm_bind_imports(js, module, bindings, import_obj, retained);
  if (vtype(err) != kTypeUndefined) return err;

  sf_error_t error = {0};
  wasm_clear_pending_import_throw(js);
  
  sf_instance_t *instance = sf_instantiate(wasm_store(js), module, bindings, &error);
  wasm_sync_memory_views(js);

  if (!instance) {
    if (js->wasm_pending_import_throw) return js_throw(js, wasm_consume_pending_import_throw(js));
    return error.trap ? wasm_make_runtime_error(js, error.message) : wasm_make_link_error(js, error.message);
  }

  ant_value_t obj = Ant_Object_CreateBare(js);
  GC_ROOT_PIN(js, obj);

  js_set_proto_init(obj, js->builtins.wasm_instance_proto);
  js_set_slot(obj, SLOT_BRAND, Ant_Value_FromNumber(BRAND_WASM_INSTANCE));
  js_set_native(obj, instance, WASM_INSTANCE_NATIVE_TAG);
  js_set_finalizer(obj, wasm_instance_finalize);
  js_set_slot_wb(js, obj, SLOT_CTOR, module_obj);
  js_set_slot_wb(js, obj, SLOT_MAP, retained);
  js_set_slot_wb(js, obj, SLOT_AUX, Ant_Array_Create(js));

  if (!ant_ptr_pair_put(&js->wasm_instance_owners, (uintptr_t)instance, 0, obj))
    return Ant_Error_CreateOutOfMemory(js);
  wasm_register_table_owners(js, module, retained, obj);

  ant_value_t exports = Ant_Object_CreateBare(js);
  js_set_slot_wb(js, obj, SLOT_ENTRIES, exports);

  sf_descriptor_t d;
  for (size_t i = 0; sf_descriptor(module, false, i, &d); i++) {
    ant_value_t value = wasm_export_value(js, obj, instance, module, i, &d);
    if (is_err(value)) return value;
    js_setprop(js, exports, js_mkstr(js, d.name, d.name_len), value);
  }

  *out_instance = obj;
  return Ant_Value_Undefined;
}

ant_value_t js_wasm_instance_ctor(ant_params_t) {
  ant_value_t instance = Ant_Value_Undefined;
  ant_value_t import_obj = (nargs >= 2 && is_object_type(args[1])) ? args[1] : Ant_Value_Undefined;
  ant_value_t err;

  if (vtype(call_new_target) == kTypeUndefined) return js_mkerr_typed(js, JS_ERR_TYPE, "WebAssembly.Instance constructor requires 'new'");
  if (nargs < 1) return js_mkerr_typed(js, JS_ERR_TYPE, "WebAssembly.Instance requires a module");

  err = wasm_instantiate_module(js, args[0], import_obj, &instance);
  if (is_err(err)) return err;
  if (vtype(instance) != kTypeObject) return js_throw(js, wasm_error_value(js, err));
  
  return instance;
}

ant_value_t wasm_instantiate_result(ant_t *js, ant_value_t module, ant_value_t instance) {
  ant_value_t result = Ant_Object_Create(js);
  js_set(js, result, "module", module);
  js_set(js, result, "instance", instance);
  return result;
}

ant_value_t js_wasm_instantiate(ant_params_t) {
  ant_value_t promise = js_mkpromise(js);
  
  ant_value_t module = Ant_Value_Undefined;
  ant_value_t instance = Ant_Value_Undefined;
  
  ant_value_t import_obj = (nargs >= 2 && is_object_type(args[1])) ? args[1] : Ant_Value_Undefined;
  ant_value_t err;

  if (nargs < 1) {
    wasm_reject_with_error(js, promise, js_mkerr_typed(js, JS_ERR_TYPE, "WebAssembly.instantiate requires 1 argument"));
    return promise;
  }

  if (wasm_module_handle(args[0])) {
    err = wasm_instantiate_module(js, args[0], import_obj, &instance);
    if (is_err(err) || vtype(instance) != kTypeObject) {
      wasm_reject_with_error(js, promise, err);
      return promise;
    }
    js_resolve_promise(js, promise, instance);
    return promise;
  }

  err = wasm_module_from_bytes(js, args[0], &module, "WebAssembly.instantiate()");
  if (is_err(err) || vtype(module) != kTypeObject) {
    wasm_reject_with_error(js, promise, err);
    return promise;
  }

  err = wasm_instantiate_module(js, module, import_obj, &instance);
  if (is_err(err) || vtype(instance) != kTypeObject) {
    wasm_reject_with_error(js, promise, err);
    return promise;
  }

  js_resolve_promise(js, promise, wasm_instantiate_result(js, module, instance));
  return promise;
}
