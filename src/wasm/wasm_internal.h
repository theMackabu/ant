#pragma once

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <silverfir.h>

#include "ant.h"
#include "internal.h"

// IWYU pragma: begin_exports
#include "list.h"
#include "cfunc.h"
#include "ptr.h"
#include "errors.h"
#include "descriptors.h"
#include "wasm/wasm.h"
#include "silver/call.h"
#include "gc/roots.h"
#include "gc/modules.h"
#include "modules/buffer.h"
#include "modules/assert.h"
#include "modules/bigint.h"
#include "modules/iterator.h"
// IWYU pragma: end_exports

typedef struct {
  sf_module_t *module;
  const uint8_t *bytes;
  size_t bytes_len;
  uint32_t refs;
} wasm_module_handle_t;

typedef struct {
  uint32_t min;
  uint32_t max;
} wasm_limits_t;

struct wasm_extern_handle_s {
  wasm_extern_handle_t *next;
  wasm_extern_handle_t **pprev;
  wasm_externkind_t kind;
  sf_extern_t *external;
  ant_value_t memory_buffer;
  uint8_t *view_data;
  size_t view_size;
};

typedef struct {
  sf_instance_t *instance;
  sf_module_t *module;
  size_t index;
  sf_function_types_t types;
} wasm_func_handle_t;

static constexpr uint32_t WASM_FUNC_STATE_TAG = Ant_NativeTag("WFST");
static constexpr uint32_t WASM_MODULE_NATIVE_TAG = Ant_NativeTag("WMOD");
static constexpr uint32_t WASM_INSTANCE_NATIVE_TAG = Ant_NativeTag("WINS");
static constexpr uint32_t WASM_EXTERN_NATIVE_TAG = Ant_NativeTag("WEXT");

static constexpr size_t WASM_INLINE_VALUES = 12;
static const char WASM_WASI_MODULE[] = "wasi_snapshot_preview1";

void wasm_detach_moved_views(ant_t *js);
void wasm_clear_pending_import_throw(ant_t *js);
void wasm_extern_finalize(ant_t *js, ant_object_t *obj);
void wasm_set_pending_import_throw(ant_t *js, ant_value_t value);
void wasm_reject_with_error(ant_t *js, ant_value_t promise, ant_value_t error);

bool wasm_to_page_count(ant_t *js, ant_value_t value, uint32_t *out);
bool js_value_to_wasm(ant_t *js, ant_value_t value, wasm_valkind_t kind, wasm_val_t *out);

sf_store_t *wasm_store_create(ant_t *js);
const char *wasm_extern_kind_name(wasm_externkind_t kind);
wasm_valkind_t wasm_valkind_from_string(const char *name, size_t len, bool *ok);
wasm_module_handle_t *wasm_module_handle(ant_value_t value);
wasm_extern_handle_t *wasm_extern_handle_new(wasm_externkind_t kind, sf_extern_t *external);
wasm_extern_handle_t *wasm_extern_handle(ant_value_t value, wasm_externkind_t kind);

ant_value_t wasm_consume_pending_import_throw(ant_t *js);
ant_value_t wasm_error_value(ant_t *js, ant_value_t value);
ant_value_t wasm_make_link_error(ant_t *js, const char *message);
ant_value_t wasm_value_to_js(ant_t *js, const wasm_val_t *value);
ant_value_t wasm_make_compile_error(ant_t *js, const char *message);
ant_value_t wasm_make_runtime_error(ant_t *js, const char *message);
ant_value_t wasm_make_tag(ant_t *js, ant_value_t proto, ant_value_t kinds, bool js_tag);
ant_value_t wasm_instantiate_result(ant_t *js, ant_value_t module, ant_value_t instance);
ant_value_t wasm_sequence_to_list(ant_t *js, ant_value_t value, const char *not_iterable);
ant_value_t wasm_wrap_func(ant_t *js, ant_value_t owner, size_t index);
ant_value_t wasm_wrap_extern_object(ant_t *js, wasm_externkind_t kind, sf_extern_t *external, ant_value_t owner);

ant_value_t js_wasm_compile(ant_params_t);
ant_value_t js_wasm_tag_ctor(ant_params_t);
ant_value_t js_wasm_validate(ant_params_t);
ant_value_t js_wasm_table_get(ant_params_t);
ant_value_t js_wasm_table_set(ant_params_t);
ant_value_t js_wasm_table_ctor(ant_params_t);
ant_value_t js_wasm_table_grow(ant_params_t);
ant_value_t js_wasm_global_ctor(ant_params_t);
ant_value_t js_wasm_instantiate(ant_params_t);
ant_value_t js_wasm_memory_ctor(ant_params_t);
ant_value_t js_wasm_memory_grow(ant_params_t);
ant_value_t js_wasm_module_ctor(ant_params_t);
ant_value_t js_wasm_exception_is(ant_params_t);
ant_value_t js_wasm_instance_ctor(ant_params_t);
ant_value_t js_wasm_exception_ctor(ant_params_t);
ant_value_t js_wasm_module_exports(ant_params_t);
ant_value_t js_wasm_module_imports(ant_params_t);
ant_value_t js_wasm_global_value_of(ant_params_t);
ant_value_t js_wasm_compile_streaming(ant_params_t);
ant_value_t js_wasm_exception_get_arg(ant_params_t);
ant_value_t js_wasm_global_value_getter(ant_params_t);
ant_value_t js_wasm_global_value_setter(ant_params_t);
ant_value_t js_wasm_table_length_getter(ant_params_t);
ant_value_t js_wasm_memory_buffer_getter(ant_params_t);
ant_value_t js_wasm_instantiate_streaming(ant_params_t);
ant_value_t js_wasm_exception_stack_getter(ant_params_t);
ant_value_t js_wasm_module_custom_sections(ant_params_t);
ant_value_t js_wasm_instance_exports_getter(ant_params_t);
ant_value_t js_wasm_memory_to_fixed_length_buffer(ant_params_t);

uint64_t wasm_cache_digest(const uint8_t *data, size_t len);
ant_value_t wasm_module_from_bytes(ant_t *js, ant_value_t value, ant_value_t *out_module, const char *api);
ant_value_t wasm_instantiate_module(ant_t *js, ant_value_t module_obj, ant_value_t import_obj, ant_value_t *out_instance);
ant_value_t wasm_configure_wasi(ant_t *js, sf_module_t *module, ant_value_t imports, sf_bindings_t *bindings, bool *enabled);

static inline bool wasm_name_equals(const char *name, size_t len, const char *expected, size_t expected_len) {
  return len == expected_len && memcmp(name, expected, len) == 0;
}

static inline bool wasm_is_wasi_import(const sf_descriptor_t *d) {
  return wasm_name_equals(d->module, d->module_len, WASM_WASI_MODULE, sizeof(WASM_WASI_MODULE) - 1);
}

static inline ant_value_t wasm_slot_to_js(ant_t *js, wasm_valkind_t kind, uint64_t bits) {
  if (kind == WASM_I32) return Ant_Value_FromNumber((int32_t)(uint32_t)bits);
  return wasm_value_to_js(js, &(wasm_val_t){ .kind = kind, .of.bits = bits });
}

static inline bool js_value_to_wasm_slot(ant_t *js, ant_value_t value, wasm_valkind_t kind, uint64_t *out) {
  if (kind == WASM_I32 && vtype(value) == kTypeNumber) {
    double number = Ant_Value_AsNumberUnchecked(value);
    bool in_range = number >= INT32_MIN && number <= INT32_MAX;
    *out = (uint32_t)(in_range ? (int32_t)number : js_to_int32(number));
    return true;
  }

  wasm_val_t converted;
  if (!js_value_to_wasm(js, value, kind, &converted)) return false;
  *out = converted.of.bits;
  return true;
}

static inline sf_store_t *wasm_store(ant_t *js) {
  return js->wasm_store ? js->wasm_store : wasm_store_create(js);
}

static inline bool wasm_view_moved(const wasm_extern_handle_t *handle) {
  size_t len;
  return sf_buffer(handle->external, &len) != handle->view_data || len != handle->view_size;
}

static inline void wasm_sync_memory_views(ant_t *js) {
  size_t epoch = sf_view_epoch();
  if (epoch == js->wasm_view_epoch) return;
  js->wasm_view_epoch = epoch;

  wasm_extern_handle_t *handle = js->wasm_memory_views;
  while (handle && !wasm_view_moved(handle)) handle = handle->next;
  if (handle) wasm_detach_moved_views(js);
}
