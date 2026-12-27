#include <compat.h> // IWYU pragma: keep
#include <stdlib.h>
#include <string.h>

#include "esm/loader.h"
#include "esm/builtin_bundle.h"
#include "errors.h"
#include "foreign_call.h"
#include "gc/roots.h"
#include "internal.h"
#include "loader_internal.h"

void Ant_Module_SetLoader(ant_t *js, const ant_module_loader_t *loader) {
  js->modules.loader = loader ? *loader : (ant_module_loader_t){0};
  js->modules.sealed = true;
}

static ant_value_t Hosted_CheckKey(ant_t *js, const char *key) {
  if (!key) return js_mkerr(js, "oom");
  if (!key[0]) return js_mkerr_typed(js, JS_ERR_TYPE, "Module loader resolve returned an empty key");
  if (esm_has_builtin_scheme(key)) return js_mkerr_typed(js, JS_ERR_TYPE, "Module key '%s' is reserved for a built-in module", key);
  return Ant_Value_Undefined;
}

ant_value_t esm_hosted_resolve(ant_t *js, const char *specifier, const char *referrer, char **key_out) {
  const ant_module_loader_t *loader = &js->modules.loader;
  if (!loader->load) return Ant_Value_Undefined;

  char *key = NULL;
  if (!loader->resolve) key = strdup(specifier);
  else {
    ant_value_t resolved = ANT_FOREIGN_CALL(js, ANT_FOREIGN_EMBED,
      loader->resolve(js, specifier, referrer, loader->data));
    if (is_err(resolved) || is_object_type(resolved)) return resolved;
    if (vtype(resolved) == kTypeUndefined || vtype(resolved) == kTypeNull) return Ant_Value_Undefined;
    if (vtype(resolved) != kTypeString) return js_mkerr_typed(js, JS_ERR_TYPE, "Module loader resolve must return a key or a module");

    size_t len = 0;
    const char *str = js_getstr(js, resolved, &len);
    key = strndup(str, len);
  }

  ant_value_t err = Hosted_CheckKey(js, key);
  if (is_err(err)) free(key);
  else *key_out = key;

  return err;
}

static ant_value_t Hosted_AdoptSource(ant_t *js, esm_module_t *mod, ant_value_t source) {
  size_t len = 0;
  const char *str = js_getstr(js, source, &len);
  
  uint8_t *copy = malloc(len + 1);
  if (!copy) return js_mkerr(js, "OOM loading module");
  memcpy(copy, str, len);

  mod->embedded_code = copy;
  mod->embedded_code_len = len;
  mod->owns_embedded = true;
  mod->kind = ESM_MODULE_KIND_CODE;
  
  return Ant_Value_Undefined;
}

static ant_value_t Hosted_AdoptExports(ant_t *js, esm_module_t *mod, ant_value_t exports) {
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, exports);

  ant_value_t ns = exports;
  ant_value_t default_value = js_get_slot(exports, SLOT_DEFAULT);
  
  if (!js_is_namespace_object(exports)) {
    if (!js_try_get_own_data_prop(js, exports, "default", 7, &default_value)) default_value = exports;
    GC_ROOT_PIN(js, default_value);
    ns = esm_value_namespace(js, exports, default_value);
    js_set_slot(ns, SLOT_MODULE_LOADING, Ant_Value_Undefined);
  }

  mod->namespace_obj = ns;
  mod->default_export = vtype(default_value) != kTypeUndefined ? default_value : ns;
  mod->status = ESM_MODULE_LOADED;
  
  return ns;
}

ant_value_t esm_hosted_load(ant_t *js, esm_module_t *mod) {
  const ant_module_loader_t *loader = &js->modules.loader;
  
  ant_value_t loaded = loader->load
    ? ANT_FOREIGN_CALL(js, ANT_FOREIGN_EMBED, loader->load(js, mod->resolved_path, loader->data))
    : js_mkerr(js, "Cannot find module '%s'", mod->resolved_path);

  if (vtype(loaded) == kTypeString) loaded = Hosted_AdoptSource(js, mod, loaded);
  else if (is_object_type(loaded)) loaded = Hosted_AdoptExports(js, mod, loaded);
  else if (!is_err(loaded)) loaded = js_mkerr_typed(js, JS_ERR_TYPE, "Module loader load must return source text or an exports object");

  if (is_err(loaded)) mod->status = ESM_MODULE_UNLOADED;
  return loaded;
}
