#include "wasm_internal.h"
#include "hash.h"

uint64_t wasm_cache_digest(const uint8_t *data, size_t len) {
  return Ant_Hash_Stable((const char *)data, len);
}

static void wasm_module_finalize(ant_t *js, ant_object_t *obj) {
  ant_value_t value = js_obj_from_ptr(obj);
  wasm_module_handle_t *handle = js_get_native(value, WASM_MODULE_NATIVE_TAG);
  if (!handle) return;

  js_clear_native(value, WASM_MODULE_NATIVE_TAG);
  if (--handle->refs > 0) return;
  
  sf_module_free(handle->module);
  free(handle);
}

static ant_value_t wasm_module_object(ant_t *js, wasm_module_handle_t *handle) {
  ant_value_t obj = Ant_Object_CreateBare(js);
  
  js_set_proto_init(obj, js->builtins.wasm_module_proto);
  js_set_slot(obj, SLOT_BRAND, Ant_Value_FromNumber(BRAND_WASM_MODULE));
  js_set_native(obj, handle, WASM_MODULE_NATIVE_TAG);
  js_set_finalizer(obj, wasm_module_finalize);
  
  handle->refs++;
  return obj;
}

static ant_value_t wasm_module_compile(ant_t *js, const uint8_t *bytes, size_t len, const char *api, ant_value_t *out_module) {
  if (js->codegen_blocked & ANT_CODEGEN_NO_WASM)
    return wasm_make_compile_error(js, "Wasm code generation disallowed by embedder");

  sf_error_t error = {0};
  sf_module_t *module = sf_compile(bytes, len, &error);
  
  if (!module) {
    char message[320];
    snprintf(message, sizeof(message), "%s: %s", api, error.message);
    return wasm_make_compile_error(js, message);
  }

  wasm_module_handle_t *handle = malloc(sizeof(*handle));
  if (!handle) {
    sf_module_free(module);
    return Ant_Error_CreateOutOfMemory(js);
  }

  *handle = (wasm_module_handle_t){ .module = module, .bytes = sf_bytes(module), .bytes_len = len };
  *out_module = wasm_module_object(js, handle);
  return Ant_Value_Undefined;
}

const uint8_t *Ant_Wasm_ModuleBytes(ant_value_t module, size_t *len) {
  wasm_module_handle_t *handle = wasm_module_handle(module);
  *len = handle->bytes_len;
  return handle->bytes;
}

ant_value_t Ant_Wasm_CloneModule(ant_t *js, ant_value_t module) {
  return wasm_module_object(js, wasm_module_handle(module));
}

ant_value_t Ant_Wasm_CreateModule(ant_t *js, const uint8_t *bytes, size_t len) {
  ant_value_t module = Ant_Value_Undefined;
  ant_value_t err = wasm_module_compile(js, bytes, len, "WebAssembly.Module()", &module);
  return is_undefined(err) ? module : js_throw(js, err);
}

ant_value_t wasm_module_from_bytes(ant_t *js, ant_value_t value, ant_value_t *out_module, const char *api) {
  *out_module = Ant_Value_Undefined;
  const uint8_t *bytes;
  size_t len;
  
  if (!buffer_source_get_bytes(js, value, &bytes, &len))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Expected a BufferSource");

  return wasm_module_compile(js, bytes, len, api, out_module);
}

ant_value_t js_wasm_module_ctor(ant_params_t) {
  ant_value_t module = Ant_Value_Undefined;
  ant_value_t err;

  if (vtype(call_new_target) == kTypeUndefined)
    return js_mkerr_typed(js, JS_ERR_TYPE, "WebAssembly.Module constructor requires 'new'");
  if (nargs < 1)
    return js_mkerr_typed(js, JS_ERR_TYPE, "WebAssembly.Module requires a BufferSource");

  err = wasm_module_from_bytes(js, args[0], &module, "WebAssembly.Module()");
  if (is_err(err)) return err;
  if (vtype(module) != kTypeObject) return js_throw(js, wasm_error_value(js, err));
  return module;
}

static ant_value_t wasm_module_type_descriptors(ant_t *js, ant_value_t module_obj, bool imports) {
  wasm_module_handle_t *handle = wasm_module_handle(module_obj);
  if (!handle) return js_mkerr_typed(js, JS_ERR_TYPE, "Expected a WebAssembly.Module");

  ant_value_t arr = Ant_Array_Create(js);
  sf_descriptor_t entry;
  for (size_t i = 0; sf_descriptor(handle->module, imports, i, &entry); i++) {
    ant_value_t item = Ant_Object_Create(js);
    if (imports) js_set(js, item, "module", js_mkstr(js, entry.module, entry.module_len));
    js_set(js, item, "name", js_mkstr(js, entry.name, entry.name_len));
    const char *kind = wasm_extern_kind_name(entry.kind);
    js_set(js, item, "kind", js_mkstr(js, kind, strlen(kind)));
    js_arr_push(js, arr, item);
  }
  return arr;
}

ant_value_t js_wasm_module_imports(ant_params_t) {
  if (nargs < 1) return js_mkerr_typed(js, JS_ERR_TYPE, "WebAssembly.Module.imports requires 1 argument");
  return wasm_module_type_descriptors(js, args[0], true);
}

ant_value_t js_wasm_module_exports(ant_params_t) {
  if (nargs < 1) return js_mkerr_typed(js, JS_ERR_TYPE, "WebAssembly.Module.exports requires 1 argument");
  return wasm_module_type_descriptors(js, args[0], false);
}

static bool wasm_read_leb_u32(const uint8_t *bytes, size_t len, size_t *offset, uint32_t *out) {
  uint32_t result = 0;
  uint32_t shift = 0;

  while (*offset < len && shift < 35) {
    uint8_t byte = bytes[(*offset)++];
    result |= (uint32_t)(byte & 0x7f) << shift;
    if ((byte & 0x80) == 0) {
      *out = result;
      return true;
    }
    shift += 7;
  }

  return false;
}

typedef struct {
  const uint8_t *name, *data;
  size_t name_len, data_len;
} wasm_custom_section_t;

static bool wasm_next_custom_section(const wasm_module_handle_t *handle, size_t *offset, wasm_custom_section_t *out) {
  const uint8_t *bytes = handle->bytes;

  while (*offset < handle->bytes_len) {
    uint8_t id = bytes[(*offset)++];
    uint32_t size, name_len;
    if (!wasm_read_leb_u32(bytes, handle->bytes_len, offset, &size)) return false;
    if (size > handle->bytes_len - *offset) return false;

    size_t start = *offset, end = start + size;
    *offset = end;
    if (id != 0) continue;
    if (!wasm_read_leb_u32(bytes, end, &start, &name_len)) return false;
    if (name_len > end - start) continue;

    size_t data = start + name_len;
    *out = (wasm_custom_section_t){ .name = bytes + start, .name_len = name_len, .data = bytes + data, .data_len = end - data };
    return true;
  }
  return false;
}

ant_value_t js_wasm_module_custom_sections(ant_params_t) {
  if (nargs < 2)
    return js_mkerr_typed(js, JS_ERR_TYPE, "WebAssembly.Module.customSections requires 2 arguments");

  wasm_module_handle_t *handle = wasm_module_handle(args[0]);
  if (!handle)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Expected a WebAssembly.Module");

  ant_value_t name = js_tostring_val(js, args[1]);
  if (is_err(name)) return name;

  GC_ROOT_SCOPE(mark, js);
  GC_ROOT_PIN(js, name);
  ant_value_t result = Ant_Array_Create(js);
  GC_ROOT_PIN(js, result);

  size_t name_len = 0, offset = 8;
  const char *wanted = js_getstr(js, name, &name_len);

  wasm_custom_section_t section;
  while (wasm_next_custom_section(handle, &offset, &section)) {
    if (section.name_len != name_len || memcmp(section.name, wanted, name_len) != 0) continue;
    ant_value_t copy = create_arraybuffer_copy(js, section.data, section.data_len);
    if (is_err(copy)) return copy;
    js_arr_push(js, result, copy);
  }

  return result;
}

ant_value_t js_wasm_validate(ant_params_t) {
  const uint8_t *bytes;
  size_t len;
  if (nargs < 1 || !buffer_source_get_bytes(js, args[0], &bytes, &len)) return Ant_Value_False;

  sf_error_t error = {0};
  sf_module_t *module = sf_compile(bytes, len, &error);
  if (!module) return Ant_Value_False;

  sf_module_free(module);
  return Ant_Value_True;
}

ant_value_t js_wasm_compile(ant_params_t) {
  ant_value_t promise = js_mkpromise(js);
  ant_value_t module = Ant_Value_Undefined;
  ant_value_t err;

  if (nargs < 1) {
    wasm_reject_with_error(js, promise, js_mkerr_typed(js, JS_ERR_TYPE, "WebAssembly.compile requires 1 argument"));
    return promise;
  }

  err = wasm_module_from_bytes(js, args[0], &module, "WebAssembly.compile()");
  if (is_err(err) || vtype(module) != kTypeObject) {
    wasm_reject_with_error(js, promise, err);
    return promise;
  }

  js_resolve_promise(js, promise, module);
  return promise;
}
