#include "wasm_internal.h"

__attribute__((noinline, cold)) void wasm_detach_moved_views(ant_t *js) {
  for (wasm_extern_handle_t *handle = js->wasm_memory_views, *next; handle; handle = next) {
    next = handle->next;
    if (!wasm_view_moved(handle)) continue;
    ArrayBufferData *cached = buffer_get_arraybuffer_data(handle->memory_buffer);
    if (cached && !cached->is_detached) buffer_detach(js, cached);
    handle->memory_buffer = Ant_Value_Undefined;
    Ant_List_Remove(handle);
  }
}

static bool wasm_parse_memory_descriptor(ant_t *js, ant_value_t descriptor, wasm_limits_t *limits, ant_value_t *err) {
  ant_value_t initial_val, maximum_val, shared_val;
  uint32_t initial_pages, maximum_pages = UINT32_MAX;

  if (!is_object_type(descriptor)) {
    *err = js_mkerr_typed(js, JS_ERR_TYPE, "WebAssembly.Memory requires a descriptor object");
    return false;
  }

  initial_val = js_get(js, descriptor, "initial");
  if (vtype(initial_val) == kTypeUndefined || !wasm_to_page_count(js, initial_val, &initial_pages)) {
    *err = js_mkerr_typed(js, JS_ERR_TYPE, "WebAssembly.Memory descriptor requires a valid initial page count");
    return false;
  }

  maximum_val = js_get(js, descriptor, "maximum");
  if (vtype(maximum_val) != kTypeUndefined) {
    if (!wasm_to_page_count(js, maximum_val, &maximum_pages)) {
      *err = js_mkerr_typed(js, JS_ERR_TYPE, "WebAssembly.Memory descriptor maximum must be a valid page count");
      return false;
    }
    if (maximum_pages < initial_pages) {
      *err = js_mkerr_typed(js, JS_ERR_RANGE, "WebAssembly.Memory maximum must be greater than or equal to initial");
      return false;
    }
  }

  shared_val = js_get(js, descriptor, "shared");
  if (js_truthy(js, shared_val)) {
    *err = js_mkerr_typed(js, JS_ERR_TYPE, "Shared WebAssembly.Memory is not supported");
    return false;
  }

  limits->min = initial_pages;
  limits->max = maximum_pages;
  *err = Ant_Value_Undefined;
  return true;
}

static void wasm_detach_external_arraybuffer(ant_t *js, ant_value_t buffer) {
  ArrayBufferData *data = buffer_get_arraybuffer_data(buffer);
  if (data && !data->is_detached) buffer_detach(js, data);
}

static ant_value_t wasm_make_external_arraybuffer(ant_t *js, uint8_t *data, size_t len, ant_value_t owner) {
  ArrayBufferData *buffer = create_external_array_buffer_data(data, len);
  if (!buffer) return Ant_Error_CreateOutOfMemory(js);

  buffer->undetachable = 1;
  ant_value_t result = create_arraybuffer_obj(js, buffer);

  if (is_object_type(owner) && is_object_type(result))
    js_set_slot_wb(js, result, SLOT_ENTRIES, owner);

  return result;
}

ant_value_t js_wasm_memory_buffer_getter(ant_params_t) {
  wasm_extern_handle_t *handle = wasm_extern_handle(call_this, WASM_EXTERN_MEMORY);
  uint8_t *data; size_t len;

  if (!handle)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Expected a WebAssembly.Memory");

  data = sf_buffer(handle->external, &len);

  ArrayBufferData *cached = buffer_get_arraybuffer_data(handle->memory_buffer);
  if (cached && !cached->is_detached && cached->data == data && cached->length == len)
    return handle->memory_buffer;
  if (cached) wasm_detach_external_arraybuffer(js, handle->memory_buffer);

  ant_value_t buffer = wasm_make_external_arraybuffer(js, data, len, call_this);
  if (is_err(buffer)) return buffer;

  handle->memory_buffer = buffer;
  handle->view_data = data;
  handle->view_size = len;
  Ant_List_Remove(handle);
  Ant_List_Insert(&js->wasm_memory_views, handle);

  js_set_slot_wb(js, call_this, SLOT_AUX, buffer);
  return buffer;
}

ant_value_t js_wasm_memory_grow(ant_params_t) {
  wasm_extern_handle_t *handle = wasm_extern_handle(call_this, WASM_EXTERN_MEMORY);
  uint32_t delta;

  if (!handle)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Expected a WebAssembly.Memory");

  if (!wasm_to_page_count(js, nargs > 0 ? args[0] : Ant_Value_FromNumber(0), &delta))
    return js_mkerr_typed(js, JS_ERR_TYPE, "WebAssembly.Memory.grow requires a valid page count");

  int64_t old_size = sf_memory_grow(handle->external, delta);
  if (old_size < 0)
    return js_mkerr_typed(js, JS_ERR_RANGE, "Failed to grow memory by %u pages", delta);

  wasm_detach_external_arraybuffer(js, handle->memory_buffer);
  handle->memory_buffer = Ant_Value_Undefined;
  Ant_List_Remove(handle);
  js_set_slot_wb(js, call_this, SLOT_AUX, Ant_Value_Undefined);

  return Ant_Value_FromNumber((double)old_size);
}

ant_value_t js_wasm_memory_ctor(ant_params_t) {
  wasm_limits_t limits;
  ant_value_t err;

  if (vtype(call_new_target) == kTypeUndefined)
    return js_mkerr_typed(js, JS_ERR_TYPE, "WebAssembly.Memory constructor requires 'new'");
  if (!wasm_parse_memory_descriptor(js, nargs > 0 ? args[0] : Ant_Value_Undefined, &limits, &err))
    return err;

  sf_extern_t *memory = sf_memory_new(limits.min, limits.max);
  if (!memory) return js_mkerr_typed(js, JS_ERR_RANGE, "Invalid WebAssembly.Memory size");

  return wasm_wrap_extern_object(js, WASM_EXTERN_MEMORY, memory, Ant_Value_Undefined);
}

ant_value_t js_wasm_memory_to_fixed_length_buffer(ant_params_t) {
  return js_wasm_memory_buffer_getter(js, args, nargs, call_new_target, call_this, call_func);
}
