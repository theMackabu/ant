#include "wasm_internal.h"

void wasm_clear_pending_import_throw(ant_t *js) {
  js->wasm_pending_import_throw = false;
  js->mutable_roots.wasm_pending_import_throw = Ant_Value_Undefined;
}

void wasm_set_pending_import_throw(ant_t *js, ant_value_t value) {
  js->wasm_pending_import_throw = true;
  js->mutable_roots.wasm_pending_import_throw = value;
}

ant_value_t wasm_consume_pending_import_throw(ant_t *js) {
  ant_value_t value = js->wasm_pending_import_throw
    ? js->mutable_roots.wasm_pending_import_throw
    : Ant_Value_Undefined;
  wasm_clear_pending_import_throw(js);
  return value;
}

const char *wasm_extern_kind_name(wasm_externkind_t kind) {
switch (kind) {
  case WASM_EXTERN_FUNC: return "function";
  case WASM_EXTERN_GLOBAL: return "global";
  case WASM_EXTERN_TABLE: return "table";
  case WASM_EXTERN_MEMORY: return "memory";
  case WASM_EXTERN_TAG: return "tag";
  default: return "unknown";
}}

wasm_valkind_t wasm_valkind_from_string(const char *name, size_t len, bool *ok) {
  *ok = true;
  if (len == 3 && !memcmp(name, "i32", 3)) return WASM_I32;
  if (len == 3 && !memcmp(name, "i64", 3)) return WASM_I64;
  if (len == 3 && !memcmp(name, "f32", 3)) return WASM_F32;
  if (len == 3 && !memcmp(name, "f64", 3)) return WASM_F64;
  if (len == 9 && !memcmp(name, "externref", 9)) return WASM_EXTERNREF;
  if (len == 7 && !memcmp(name, "funcref", 7)) return WASM_FUNCREF;
  *ok = false;
  return WASM_I32;
}

wasm_module_handle_t *wasm_module_handle(ant_value_t value) {
  if (!js_check_brand(value, BRAND_WASM_MODULE)) return NULL;
  return (wasm_module_handle_t *)js_get_native(value, WASM_MODULE_NATIVE_TAG);
}

wasm_extern_handle_t *wasm_extern_handle(ant_value_t value, wasm_externkind_t kind) {
  if ((kind == WASM_EXTERN_GLOBAL && !js_check_brand(value, BRAND_WASM_GLOBAL))
      || (kind == WASM_EXTERN_MEMORY && !js_check_brand(value, BRAND_WASM_MEMORY))
      || (kind == WASM_EXTERN_TAG && !js_check_brand(value, BRAND_WASM_TAG))
      || (kind == WASM_EXTERN_TABLE && !js_check_brand(value, BRAND_WASM_TABLE))) {
    return NULL;
  }

  wasm_extern_handle_t *handle = (wasm_extern_handle_t *)js_get_native(value, WASM_EXTERN_NATIVE_TAG);
  return handle && handle->kind == kind ? handle : NULL;
}

static ant_value_t wasm_make_error(ant_t *js, ant_value_t proto, const char *message) {
  ant_value_t err = Ant_Object_CreateBare(js);
  if (is_err(err)) return err;

  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, err);
  js_set_proto_init(err, proto);
  defhidden(js, err, "message", 7, js_mkstr(js, message ? message : "", message ? strlen(message) : 0));
  js_set_slot(err, SLOT_ERROR_BRAND, Ant_Value_True);
  js_capture_stack(js, err);

  return err;
}

ant_value_t wasm_make_compile_error(ant_t *js, const char *message) {
  return wasm_make_error(js, js->builtins.wasm_compileerror_proto, message);
}

ant_value_t wasm_make_link_error(ant_t *js, const char *message) {
  return wasm_make_error(js, js->builtins.wasm_linkerror_proto, message);
}

ant_value_t wasm_make_runtime_error(ant_t *js, const char *message) {
  return wasm_make_error(js, js->builtins.wasm_runtimeerror_proto, message);
}

ant_value_t wasm_error_value(ant_t *js, ant_value_t value) {
  if (is_err(value)) return Ant_Exception_Value(js, value);
  return value;
}

void wasm_reject_with_error(ant_t *js, ant_value_t promise, ant_value_t error) {
  js_reject_promise(js, promise, error);
}

static ant_value_t wasm_externref_to_js(ant_t *js, uint64_t bits) {
  if (!bits) return Ant_Value_Null;
  return sf_externref_value(wasm_store(js), bits, Ant_Value_Undefined);
}

static ant_value_t wasm_funcref_to_js(ant_t *js, uint64_t bits) {
  if (!bits) return Ant_Value_Null;

  size_t index;
  const sf_instance_t *instance = sf_resolve(wasm_store(js), bits, &index);
  if (!instance) return Ant_Value_Undefined;

  ant_value_t owner;
  if (!ant_ptr_pair_get(&js->wasm_instance_owners, (uintptr_t)instance, 0, &owner)) return Ant_Value_Undefined;
  if (!is_object_type(owner)) return Ant_Value_Undefined;

  return wasm_wrap_func(js, owner, index);
}

ant_value_t wasm_value_to_js(ant_t *js, const wasm_val_t *value) {
  switch (value->kind) {
    case WASM_I32: return Ant_Value_FromNumber((double)value->of.i32);
    case WASM_I64: return bigint_from_int64(js, value->of.i64);
    case WASM_F32: return Ant_Value_FromNumber((double)value->of.f32);
    case WASM_F64: return Ant_Value_FromNumber(value->of.f64);
    case WASM_EXTERNREF: return wasm_externref_to_js(js, value->of.bits);
    case WASM_FUNCREF: return wasm_funcref_to_js(js, value->of.bits);
    default: return Ant_Value_Undefined;
  }
}

static bool js_value_to_i64(ant_t *js, ant_value_t value, int64_t *out) {
  if (vtype(value) == kTypeBigInt) return bigint_to_int64_wrapping(js, value, out);
  double d = js_to_number(js, value);
  if (!isfinite(d) || d < -0x1p63 || d >= 0x1p63) return false;
  *out = (int64_t)d;
  return true;
}

bool js_value_to_wasm(ant_t *js, ant_value_t value, wasm_valkind_t kind, wasm_val_t *out) {
  memset(out, 0, sizeof(*out));
  out->kind = kind;

  switch (kind) {
    case WASM_I32:
      out->of.i32 = js_to_int32(js_to_number(js, value));
      return true;
    case WASM_I64:
      return js_value_to_i64(js, value, &out->of.i64);
    case WASM_F32:
      out->of.f32 = (float)js_to_number(js, value);
      return true;
    case WASM_F64:
      out->of.f64 = js_to_number(js, value);
      return true;
    case WASM_EXTERNREF:
      if (vtype(value) == kTypeNull) return true;
      out->of.bits = sf_externref(wasm_store(js), value);
      return out->of.bits != 0;
    case WASM_FUNCREF: {
      if (vtype(value) == kTypeNull || vtype(value) == kTypeUndefined) return true;
      if (!is_callable(value)) return false;

      ant_value_t state = js_get_slot(value, SLOT_DATA);
      if (!is_object_type(state)) return false;

      wasm_func_handle_t *handle = js_get_native(state, WASM_FUNC_STATE_TAG);
      if (!handle || !handle->instance) return false;

      out->of.bits = sf_reference(handle->instance, handle->index);
      return out->of.bits != 0;
    }
    default: return false;
  }
}

static ant_value_t wasm_extern_proto(ant_t *js, wasm_externkind_t kind, int *brand) {
switch (kind) {
  case WASM_EXTERN_MEMORY: *brand = BRAND_WASM_MEMORY; return js->builtins.wasm_memory_proto;
  case WASM_EXTERN_TABLE: *brand = BRAND_WASM_TABLE; return js->builtins.wasm_table_proto;
  case WASM_EXTERN_TAG: *brand = BRAND_WASM_TAG; return js->builtins.wasm_tag_proto;
  default: *brand = BRAND_WASM_GLOBAL; return js->builtins.wasm_global_proto;
}}

static void wasm_tag_record_params(ant_t *js, ant_value_t tag, sf_extern_t *external) {
  ant_value_t kinds = Ant_Array_Create(js);
  js_set_slot_wb(js, tag, SLOT_DATA, kinds);

  wasm_valkind_t param;
  for (size_t i = 0; sf_tag_param(external, i, &param); i++)
    js_arr_push(js, kinds, Ant_Value_FromNumber(param));
}

wasm_extern_handle_t *wasm_extern_handle_new(wasm_externkind_t kind, sf_extern_t *external) {
  wasm_extern_handle_t *handle = calloc(1, sizeof(*handle));
  if (!handle) {
    sf_extern_free(external);
    return NULL;
  }

  handle->kind = kind;
  handle->external = external;
  handle->memory_buffer = Ant_Value_Undefined;

  return handle;
}

ant_value_t wasm_wrap_extern_object(ant_t *js, wasm_externkind_t kind, sf_extern_t *external, ant_value_t owner) {
  if (!external) return js_mkerr(js, "Missing WebAssembly export");

  wasm_extern_handle_t *handle = wasm_extern_handle_new(kind, external);
  if (!handle) return Ant_Error_CreateOutOfMemory(js);

  int brand;
  ant_value_t proto = wasm_extern_proto(js, kind, &brand);

  ant_value_t obj = Ant_Object_CreateBare(js);
  js_set_proto_init(obj, proto);
  js_set_slot(obj, SLOT_BRAND, Ant_Value_FromNumber(brand));
  js_set_native(obj, handle, WASM_EXTERN_NATIVE_TAG);
  js_set_finalizer(obj, wasm_extern_finalize);

  if (kind == WASM_EXTERN_TAG) wasm_tag_record_params(js, obj, external);
  if (is_object_type(owner)) js_set_slot_wb(js, obj, SLOT_ENTRIES, owner);

  return obj;
}

void wasm_extern_finalize(ant_t *js, ant_object_t *obj) {
  ant_value_t value = js_obj_from_ptr(obj);
  wasm_extern_handle_t *handle = (wasm_extern_handle_t *)js_get_native(value, WASM_EXTERN_NATIVE_TAG);
  if (!handle) return;
  Ant_List_Remove(handle);

  sf_extern_free(handle->external);
  free(handle);
  js_clear_native(value, WASM_EXTERN_NATIVE_TAG);
}

bool wasm_to_page_count(ant_t *js, ant_value_t value, uint32_t *out) {
  double number = js_to_number(js, value);
  if (!isfinite(number) || number < 0 || floor(number) != number || number > UINT32_MAX)
    return false;
  *out = (uint32_t)number;
  return true;
}

ant_value_t wasm_sequence_to_list(ant_t *js, ant_value_t value, const char *not_iterable) {
  if (!is_object_type(value)) return js_mkerr_typed(js, JS_ERR_TYPE, "%s", not_iterable);
  return Ant_Iterator_ToList(js, value, not_iterable);
}
