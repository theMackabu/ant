#include "wasm_internal.h"

static void wasi_push_options(ant_t *js, sf_bindings_t *bindings, ant_value_t values, bool dirs) {
  const char *fallback = dirs ? "." : "";
  size_t len = vtype(values) == kTypeArray ? js_arr_len(js, values) : 0;

  if (len == 0) {
    const char *initial = dirs ? "." : "wasi";
    sf_wasi_option(bindings, dirs, initial, strlen(initial));
    return;
  }

  for (size_t i = 0; i < len; i++) {
    size_t size = 0;
    const char *str = js_getstr(js, js_arr_get(js, values, (ant_offset_t)i), &size);
    if (str) sf_wasi_option(bindings, dirs, str, size);
    else sf_wasi_option(bindings, dirs, fallback, strlen(fallback));
  }
}

static bool wasi_has_imports(sf_module_t *module) {
  sf_descriptor_t d;
  for (size_t i = 0; sf_descriptor(module, true, i, &d); i++) {
    if (wasm_is_wasi_import(&d)) return true;
  }
  return false;
}

static bool wasi_is_entry_point(sf_module_t *module, const sf_descriptor_t *d) {
  if (d->kind != WASM_EXTERN_FUNC) return false;

  bool named =
    wasm_name_equals(d->name, d->name_len, "_start", 6) ||
    wasm_name_equals(d->name, d->name_len, "_initialize", 11);
  if (!named) return false;

  const wasm_valkind_t *params;
  size_t count, results;
  sf_signature(module, d->index, &params, &count, &results);

  return count == 0 && results == 0;
}

static bool wasi_has_entry_point(sf_module_t *module) {
  sf_descriptor_t d;
  for (size_t i = 0; sf_descriptor(module, false, i, &d); i++) {
    if (wasi_is_entry_point(module, &d)) return true;
  }
  return false;
}

ant_value_t wasm_configure_wasi(ant_t *js, sf_module_t *module, ant_value_t imports, sf_bindings_t *bindings, bool *enabled) {
  *enabled = false;
  if (!wasi_has_imports(module) || !wasi_has_entry_point(module)) return Ant_Value_Undefined;

  ant_value_t opts = is_object_type(imports) ? js_get(js, imports, "wasi") : Ant_Value_Undefined;
  if (is_err(opts)) return opts;
  if (is_object_type(imports) && !is_object_type(opts)) return Ant_Value_Undefined;

  ant_value_t args = is_object_type(opts) ? js_get(js, opts, "args") : Ant_Value_Undefined;
  if (is_err(args)) return args;
  wasi_push_options(js, bindings, args, false);

  ant_value_t dirs = is_object_type(opts) ? js_get(js, opts, "preopens") : Ant_Value_Undefined;
  if (is_err(dirs)) return dirs;
  wasi_push_options(js, bindings, dirs, true);

  sf_wasi_enable(bindings);
  *enabled = true;
  return Ant_Value_Undefined;
}
