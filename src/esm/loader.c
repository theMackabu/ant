#include <compat.h> // IWYU pragma: keep

#include "esm/loader.h"
#include "esm/commonjs.h"
#include "esm/exports.h"
#include "esm/library.h"
#include "esm/remote.h"
#include "esm/builtin_bundle.h"
#include "loader_cache.h"
#include "loader_internal.h"
#include "tsconfig.h"
#include "registry.h"

#include "modules/async_context.h"
#include "modules/json.h"
#include "modules/napi.h"
#include "modules/uri.h"
#include "modules/url.h"

#include "silver/ast.h"
#include "silver/compiler.h"

#include "arrays.h"
#include "cfunc.h"
#include "errors.h"
#include "gc/modules.h"
#include "internal.h"
#include "reactor.h"
#include "runtime.h"
#include "vfs_bundle.h"
#include "gc/roots.h"
#include "utils.h"
#include "utf8.h"
#include "watch.h"

#include <ctype.h>
#include <stddefer.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifndef _WIN32
#include <libgen.h>
#include <unistd.h>
#endif
#include "uthash_keyed.h"
#include <yyjson.h>

typedef struct {
  sv_ast_t *program;
  code_arena_mark_t mark;
  bool has_mark;
  bool is_esm;
  bool fallback_cjs;
} esm_module_record_t;

typedef enum {
  ESM_PACKAGE_TYPE_NONE = 0,
  ESM_PACKAGE_TYPE_MODULE,
  ESM_PACKAGE_TYPE_COMMONJS,
} esm_package_type_t;

static ant_value_t esm_load_module(ant_t *js, esm_module_t *mod, ant_value_t require_module);

static bool esm_is_path_sep(char ch) {
  return ch == '/' || ch == '\\';
}

static bool esm_has_windows_drive_letter(const char *path) {
  return
    path &&
    isalpha((unsigned char)path[0]) &&
    path[1] == ':';
}

static bool esm_path_is_absolute(const char *path) {
  if (!path || !path[0]) return false;
#ifdef _WIN32
  if (esm_is_path_sep(path[0])) return true;
  return esm_has_windows_drive_letter(path) && esm_is_path_sep(path[2]);
#else
  return path[0] == '/';
#endif
}

static bool esm_path_is_root(const char *path) {
  if (!path || !path[0]) return false;
  if (strcmp(path, "/") == 0 || strcmp(path, "\\") == 0) return true;
#ifdef _WIN32
  return
    esm_has_windows_drive_letter(path) &&
    (path[2] == '\0' || (esm_is_path_sep(path[2]) && path[3] == '\0'));
#else
  return false;
#endif
}

static char *esm_path_last_sep(char *path) {
  char *slash = strrchr(path, '/');
  char *backslash = strrchr(path, '\\');
  if (!slash) return backslash;
  if (!backslash) return slash;
  return backslash > slash ? backslash : slash;
}

static const char *esm_path_last_sep_const(const char *path) {
  const char *slash = strrchr(path, '/');
  const char *backslash = strrchr(path, '\\');
  if (!slash) return backslash;
  if (!backslash) return slash;
  return backslash > slash ? backslash : slash;
}

static bool esm_path_ascend(char *path) {
  if (esm_path_is_root(path)) return false;

  char *slash = esm_path_last_sep(path);
  if (!slash) return false;

  if (slash == path) path[1] = '\0';
  else if (esm_has_windows_drive_letter(path) && slash == path + 2) slash[1] = '\0';
  else *slash = '\0';
  return true;
}

char *esm_path_dirname(const char *path) {
  char *directory = strdup(path);
  if (!directory) return NULL;
  if (!esm_path_is_root(directory) && !esm_path_ascend(directory)) {
    free(directory);
    return strdup(".");
  }
  return directory;
}

ant_value_t esm_node_module_paths(ant_t *js, const char *directory) {
  static const char suffix[] = "node_modules";
  char *current = esm_make_absolute_path(directory);
  if (!current) return js_mkerr(js, "Cannot resolve module search directory");
  size_t capacity = strlen(current) + sizeof(suffix) + 1;
  char *candidate = malloc(capacity);
  if (!candidate) {
    free(current);
    return js_mkerr(js, "Cannot allocate module search path");
  }

  GC_ROOT_SAVE(mark, js);
  ant_value_t paths = Ant_Array_Create(js);
  GC_ROOT_PIN(js, paths);
  do {
    const char *base = esm_path_last_sep_const(current);
    base = base ? base + 1 : current;
    if (strcmp(base, suffix) == 0) continue;
    size_t length = strlen(current);
    const char *separator = esm_is_path_sep(current[length - 1]) ? "" : "/";
    snprintf(candidate, capacity, "%s%s%s", current, separator, suffix);
    js_arr_push(js, paths, js_mkstr(js, candidate, strlen(candidate)));
  } while (esm_path_ascend(current));
  GC_ROOT_RESTORE(js, mark);
  free(candidate);
  free(current);
  return paths;
}

static bool esm_has_encoded_separator(const char *path, size_t len) {
  for (size_t i = 0; i + 2 < len; i++) {
    if (path[i] != '%') continue;
    if (path[i + 1] == '2' && (path[i + 2] == 'F' || path[i + 2] == 'f')) return true;
#ifdef _WIN32
    if (path[i + 1] == '5' && (path[i + 2] == 'C' || path[i + 2] == 'c')) return true;
#endif
  }
  return false;
}

char *esm_file_url_to_path(ant_t *js, const char *specifier) {
  if (!specifier || strncmp(specifier, "file:", 5) != 0) return NULL;

  const char *p = specifier + 5;
  if (strncmp(p, "///", 3) == 0) p += 2;
  else if (strncmp(p, "//localhost/", 12) == 0) p += 11;
#ifdef _WIN32
  else if (strncmp(p, "//", 2) == 0 && esm_has_windows_drive_letter(p + 2)) p += 2;
#endif
  size_t p_len = strcspn(p, "?#");
  if (p_len == 0) return NULL;

  if (esm_has_encoded_separator(p, p_len)) return NULL;
  ant_value_t encoded = js_mkstr(js, p, p_len);
  ant_value_t decoded = js_decodeURIComponent(js, &encoded, 1, Ant_Value_Undefined, Ant_Value_Undefined, Ant_Value_Undefined);

  size_t len = 0;
  char *str = js_getstr(js, decoded, &len);
  char *path = str ? strndup(str, len) : NULL;

#ifdef _WIN32
  if (path) {
    if (path[0] == '/' && esm_has_windows_drive_letter(path + 1)) memmove(path, path + 1, strlen(path));
    for (char *ch = path; *ch; ch++) if (*ch == '/') *ch = '\\';
  }
#endif

  return path;
}

char *esm_path_to_file_url(const char *path) {
  if (!path) return NULL;
  const char *scheme = "file://";

#ifdef _WIN32
  if (esm_has_windows_drive_letter(path)) scheme = "file:///";
  else if (esm_is_path_sep(path[0]) && esm_is_path_sep(path[1])) scheme = "file:";
#endif

  size_t prefix = strlen(scheme);
  char *out = malloc(prefix + strlen(path) * 3 + 1);
  if (!out) return NULL;

  memcpy(out, scheme, prefix);
  char *dst = out + prefix;
  
  for (const char *p = path; *p; p++) {
    unsigned char c = (unsigned char)*p;
#ifdef _WIN32
    if (c == '\\') c = '/';
#endif
    if (url_path_needs_escape(c)) dst += snprintf(dst, 4, "%%%02X", c);
    else *dst++ = (char)c;
  }

  *dst = '\0';
  return out;
}

static char *esm_canonicalize_path(const char *path) {
  if (!path) return NULL;

  size_t len = strlen(path);
  char *canonical = malloc(len + 1);
  if (!canonical) return NULL;

  const char *src = path;
  char *dst = canonical;
  char *root_end = canonical;

#ifdef _WIN32
  if (esm_has_windows_drive_letter(src)) {
    *dst++ = src[0];
    *dst++ = ':';
    src += 2;
  }
#endif

  if (esm_is_path_sep(*src)) {
    *dst++ = '/';
    while (esm_is_path_sep(*src)) src++;
  }
  root_end = dst;

  while (*src) {
    while (esm_is_path_sep(*src)) src++;
    if (!*src) break;

    const char *component = src;
    while (*src && !esm_is_path_sep(*src)) src++;
    size_t component_len = (size_t)(src - component);

    if (component_len == 1 && component[0] == '.') continue;
    if (component_len == 2 && component[0] == '.' && component[1] == '.') {
      if (dst > root_end) {
        if (dst > canonical && *(dst - 1) == '/') dst--;
        while (dst > root_end && *(dst - 1) != '/') dst--;
        if (dst > root_end && *(dst - 1) == '/') dst--;
      } else if (root_end == canonical) {
        if (dst > canonical && *(dst - 1) != '/') *dst++ = '/';
        memcpy(dst, "..", 2);
        dst += 2;
      }
      continue;
    }

    if (dst > canonical && *(dst - 1) != '/') *dst++ = '/';
    memcpy(dst, component, component_len);
    dst += component_len;
  }

  if (dst == canonical) *dst++ = '.';
  else if (dst > root_end && *(dst - 1) == '/') dst--;
  *dst = '\0';

  return canonical;
}

char *esm_make_absolute_path(const char *path) {
  if (!path || !path[0]) return NULL;
  if (esm_path_is_absolute(path)) return esm_canonicalize_path(path);

  char cwd[PATH_MAX];
  if (!getcwd(cwd, sizeof(cwd))) return NULL;

  size_t cwd_len = strlen(cwd);
  size_t path_len = strlen(path);
  char *joined = malloc(cwd_len + 1u + path_len + 1u);
  if (!joined) return NULL;

  memcpy(joined, cwd, cwd_len);
  joined[cwd_len] = '/';
  memcpy(joined + cwd_len + 1u, path, path_len + 1u);

  char *canonical = esm_canonicalize_path(joined);
  free(joined);
  return canonical;
}

static bool esm_lstat_path(const char *path, struct stat *st) {
#ifdef _WIN32
  return stat(path, st) == 0;
#else
  return lstat(path, st) == 0;
#endif
}

static char *esm_resolve_existing_regular_path(const char *path) {
  struct stat st;
  if (!esm_lstat_path(path, &st)) return NULL;

#ifndef _WIN32
  if (S_ISLNK(st.st_mode)) {
    char *resolved = realpath(path, NULL);
    if (!resolved) return NULL;
    if (stat(resolved, &st) == 0 && S_ISREG(st.st_mode)) return resolved;
    free(resolved);
    return NULL;
  }
#endif

  return S_ISREG(st.st_mode) ? esm_make_absolute_path(path) : NULL;
}

static char *esm_resolve_existing_directory_path(const char *path) {
  struct stat st;
  if (!esm_lstat_path(path, &st)) return NULL;

#ifndef _WIN32
  if (S_ISLNK(st.st_mode)) {
    char *resolved = realpath(path, NULL);
    if (!resolved) return NULL;
    if (stat(resolved, &st) == 0 && S_ISDIR(st.st_mode)) return resolved;
    free(resolved);
    return NULL;
  }
#endif

  return S_ISDIR(st.st_mode) ? esm_make_absolute_path(path) : NULL;
}

static bool esm_path_has_dot_component(const char *path) {
  for (const char *dot = strchr(path, '.'); dot; dot = strchr(dot + 1, '.')) {
    if (dot != path && !esm_is_path_sep(dot[-1])) continue;
    const char *end = dot + (dot[1] == '.' ? 2 : 1);
    if (!*end || esm_is_path_sep(*end)) return true;
  }
  return false;
}

static char *esm_resolve_lexical_path(const char *path) {
  if (!esm_path_has_dot_component(path)) return esm_resolve_existing_regular_path(path);
  
  const char *slash = esm_path_last_sep_const(path), *name = slash ? slash + 1 : path;
  if (!name[0] || strcmp(name, ".") == 0 || strcmp(name, "..") == 0) return NULL;

  char *lexical = esm_make_absolute_path(path);
  char *resolved = lexical ? esm_resolve_existing_regular_path(lexical) : NULL;
  
  free(lexical);
  return resolved;
}

static bool esm_path_is_canonical(const char *path) {
  if (path[0] != '/') return false;
  
  for (const char *p = path; *p;) {
    const char *component = ++p;
    while (*p && *p != '/' && *p != '\\') p++;
    
    size_t len = (size_t)(p - component);
    if (*p == '\\') return false;
    if (len == 0) return component == path + 1 && !*p;
    if (component[0] == '.' && (len == 1 || (len == 2 && component[1] == '.'))) return false;
  }
  
  return true;
}

static bool esm_is_file_url(const char *key) { 
  return strncmp(key, "file:", 5) == 0; 
}

static bool esm_cache_key_is_canonical(const char *module_key) {
  if (module_key[0] == '/') return esm_path_is_canonical(module_key);
  return esm_has_builtin_scheme(module_key) || esm_is_data_url(module_key) || esm_is_url(module_key) || esm_is_file_url(module_key);
}

static char *esm_make_cache_key(const char *module_key) {
  if (!module_key) return NULL;
  if (esm_cache_key_is_canonical(module_key)) return strdup(module_key);
  return esm_make_absolute_path(module_key);
}

static const char *esm_borrow_cache_key(const char *module_key, char **owned) {
  *owned = NULL;
  if (!module_key) return NULL;
  if (esm_cache_key_is_canonical(module_key)) return module_key;
  return *owned = esm_make_absolute_path(module_key);
}

static char *esm_get_extension(const char *path) {
  const char *dot = strrchr(path, '.');
  const char *slash = esm_path_last_sep_const(path);
  if (dot && (!slash || dot > slash)) return strdup(dot);
  return strdup(".js");
}

static bool esm_is_relative_specifier(const char *specifier) {
  return 
    strcmp(specifier, ".") == 0 ||
    strcmp(specifier, "..") == 0 ||
    strncmp(specifier, "./", 2) == 0 ||
    strncmp(specifier, "../", 3) == 0 ||
    strncmp(specifier, ".\\", 2) == 0 ||
    strncmp(specifier, "..\\", 3) == 0;
}

static char *esm_follow_linked_folder(ant_t *js, char *path) {
#ifndef _WIN32
  char *slash = path ? strrchr(path, '/') : NULL;
  if (!slash || slash == path) return path;

  *slash = '\0';
  char *folder = esm_get_base_dir(js, path);
  bool linked = folder && strcmp(folder, path) != 0;
  *slash = '/';
  defer free(folder);
  if (!linked) return path;

  size_t size = strlen(folder) + strlen(slash) + 1;
  char *real = malloc(size);
  if (real) snprintf(real, size, "%s%s", folder, slash);
  
  free(path);
  return real;
#else
  return path;
#endif
}

static char *esm_try_resolve(ant_t *js, const char *dir, const char *spec, const char *suffix) {
  char path[PATH_MAX];
  if (!dir || !dir[0]) snprintf(path, PATH_MAX, "%s%s", spec, suffix);
  else snprintf(path, PATH_MAX, "%s/%s%s", dir, spec, suffix);

  char *cached = NULL;
  if (esm_path_resolve_cache_get(js, path, &cached)) return cached;

  char *resolved = esm_follow_linked_folder(js, esm_resolve_lexical_path(path));
  if (resolved) {
    esm_path_resolve_cache_put(js, path, resolved);
    return resolved;
  } esm_path_resolve_cache_put(js, path, NULL);
  
  return NULL;
}

static bool esm_has_extension(const char *spec) {
  const char *slash = esm_path_last_sep_const(spec);
  const char *dot = strrchr(slash ? slash : spec, '.');
  
  if (!dot) return false;
  for (
    const char *const *ext = module_resolve_extensions; 
    *ext; ext++
  ) if (strcmp(dot, *ext) == 0) return true;
  
  return false;
}

static const char *const esm_node_extensions[] = { ".js", ".json", ".node", NULL };

static char *esm_try_resolve_with_exts(
  ant_t *js, const char *dir, const char *spec, const char *const *exts
) {
  char *result = esm_try_resolve(js, dir, spec, "");
  if (exts != esm_node_extensions && esm_has_extension(spec)) return result;
  for (; *exts && !result; exts++) result = esm_try_resolve(js, dir, spec, *exts);
  return result;
}

static char *esm_try_resolve_index(
  ant_t *js, const char *dir, const char *spec, const char *const *exts
) {
  char idx[PATH_MAX], *result = NULL;
  snprintf(idx, sizeof(idx), "%s/index", spec);
  for (const char *const *ext = exts; *ext && !result; ext++) result = esm_try_resolve(js, dir, idx, *ext);
  return result || exts == esm_node_extensions ? result : esm_try_resolve(js, dir, idx, "");
}

static char *esm_try_resolve_relative_typescript_source_fallback(
  ant_t *js, const char *dir, const char *spec, const char *base_path
) {
  if (!is_typescript_file(base_path)) return NULL;

  char *ts_spec = resolve_typescript_source_fallback(spec);
  if (!ts_spec) return NULL;

  char *resolved = esm_try_resolve(js, dir, ts_spec, "");
  free(ts_spec);
  return resolved;
}

static ant_value_t esm_default_export_or_namespace(ant_t *js, ant_value_t ns) {
  ant_value_t default_val = js_get_slot(ns, SLOT_DEFAULT);
  return vtype(default_val) != kTypeUndefined ? default_val : ns;
}

__attribute__((noinline)) bool js_is_namespace_object(ant_value_t obj) {
  return js_check_brand(obj, BRAND_MODULE_NAMESPACE);
}

static ant_value_t esm_make_namespace_object(ant_t *js) {
  ant_value_t ns = Ant_Object_CreateBare(js);
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, ns);

  ant_value_t tag = js_mkstr(js, "Module", 6);
  GC_ROOT_PIN(js, tag);
  
  ant_value_t tag_sym = js->sym.toStringTag_sym;
  mkprop_exact_attrs(js, ns, tag_sym, tag, 0);

  js_set_slot(ns, SLOT_BRAND, Ant_Value_FromNumber(BRAND_MODULE_NAMESPACE));
  js_set_slot(ns, SLOT_MODULE_LOADING, Ant_Value_True);
  
  return ns;
}

static ant_value_t esm_require_export_getter(ant_params_t) {
  ant_value_t data = js_func_data(call_func);
  return js_get(js, js_arr_get(js, data, 0), js_getstr(js, js_arr_get(js, data, 1), NULL));
}

static ant_value_t esm_require_esm_exports(ant_t *js, ant_value_t ns) {
  ant_value_t special;
  if (js_try_get_own_data_prop(js, ns, "module.exports", 14, &special)) return special;
  
  ant_value_t def;
  if (
    !js_try_get_own_data_prop(js, ns, "default", 7, &def) || 
    js_try_get_own_data_prop(js, ns, "__esModule", 10, &special)
  ) return ns;
  
  GC_ROOT_SCOPE(mark, js);
  GC_ROOT_PIN(js, ns);
  ant_value_t wrapper = esm_make_namespace_object(js);
  
  GC_ROOT_PIN(js, wrapper);
  js_set_proto_init(wrapper, Ant_Value_Null);
  ant_value_t keys = js_own_property_keys(js, ns, false, true);
  
  GC_ROOT_PIN(js, keys);
  ant_value_t data = Ant_Value_Undefined;
  
  GC_ROOT_PIN(js, data);
  for (ant_offset_t i = 0; i < js_arr_len(js, keys); i++) {
    ant_value_t key = js_arr_get(js, keys, i);
    if (vtype(key) != kTypeString) continue;
    
    data = Ant_Array_Create(js);
    js_arr_push(js, data, ns);
    js_arr_push(js, data, key);
    
    size_t len;
    const char *name = js_getstr(js, key, &len);
    js_set_getter_desc(js, wrapper, name, len, js_heavy_mkfun(js, esm_require_export_getter, data), JS_DESC_E);
  }
  
  js_set(js, wrapper, "__esModule", Ant_Value_True);
  js_set_slot(wrapper, SLOT_MODULE_LOADING, Ant_Value_Undefined);
  
  return wrapper;
}

static void esm_sort_namespace_exports(ant_t *js, ant_object_t *ptr) {
  uint32_t count = ant_shape_count(ptr->shape);
  if (count < 2 || ptr->prop_count != count) return;

  const char *previous = NULL;
  uint32_t strings = 0;
  bool sorted = true;
  for (uint32_t slot = 0; slot < count; slot++) {
    const ant_shape_prop_t *prop = ant_shape_prop_at(ptr->shape, slot);
    if (!prop) return;
    if (prop->type != ANT_SHAPE_KEY_STRING) continue;
    if (previous && strcmp(previous, prop->key.interned) > 0) sorted = false;
    previous = prop->key.interned;
    strings++;
  }
  if (sorted) return;

  uint32_t *order = malloc((size_t)count * (sizeof(*order) * 2 + sizeof(ant_value_t)));
  if (!order) return;
  uint32_t *string_slots = order + count;
  ant_value_t *values = (ant_value_t *)(order + count * 2);

  uint32_t found = 0;
  for (uint32_t slot = 0; slot < count; slot++) {
    values[slot] = ant_object_prop_get_unchecked(ptr, slot);
    if (ant_shape_prop_at(ptr->shape, slot)->type == ANT_SHAPE_KEY_STRING) string_slots[found++] = slot;
  }

  for (uint32_t i = 1; i < strings; i++) {
    uint32_t slot = string_slots[i];
    const char *name = ant_shape_prop_at(ptr->shape, slot)->key.interned;
    uint32_t at = i;
    for (; at > 0 && strcmp(ant_shape_prop_at(ptr->shape, string_slots[at - 1])->key.interned, name) > 0; at--)
      string_slots[at] = string_slots[at - 1];
    string_slots[at] = slot;
  }

  found = 0;
  for (uint32_t slot = 0; slot < count; slot++)
    order[slot] = ant_shape_prop_at(ptr->shape, slot)->type == ANT_SHAPE_KEY_STRING ? string_slots[found++] : slot;

  if (ant_shape_permute(js, ptr->shape, order))
    for (uint32_t slot = 0; slot < count; slot++) {
      ant_object_prop_set_unchecked(ptr, slot, values[order[slot]]);
      gc_write_barrier(js, ptr, values[order[slot]]);
    }
  free(order);
}

bool esm_export_star_skips(ant_t *js, const char *name, size_t len) {
  if (len == 7 && memcmp(name, "default", 7) == 0) return true;
  ant_value_t target = js_module_eval_active_ns(js);
  ant_value_t declared;
  return is_object_type(target) && js_try_get_own_data_prop(js, target, name, len, &declared);
}

void esm_export_star_finish(ant_t *js) {
  ant_value_t target = js_module_eval_active_ns(js);
  ant_object_t *ptr = is_object_type(target) ? js_obj_ptr(js_as_obj(target)) : NULL;
  if (!ptr || !ptr->shape || !js_check_brand(target, BRAND_MODULE_NAMESPACE)) return;
  if (js_obj_ensure_unique_shape(ptr)) esm_sort_namespace_exports(js, ptr);
}

static void esm_seal_namespace(ant_t *js, ant_value_t ns) {
  ant_object_t *ptr = is_object_type(ns) ? js_obj_ptr(js_as_obj(ns)) : NULL;
  if (!ptr || !ptr->shape || !js_check_brand(ns, BRAND_MODULE_NAMESPACE)) return;
  if (!js_obj_ensure_unique_shape(ptr)) return;
  if (!ant_shape_clear_attrs_all(js, ptr->shape, ANT_PROP_ATTR_CONFIGURABLE | ANT_PROP_ATTR_WRITABLE)) return;
  ptr->flags.extensible = 0;
  esm_sort_namespace_exports(js, ptr);
}

ant_value_t esm_value_namespace(ant_t *js, ant_value_t value, ant_value_t default_value) {
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, value);
  GC_ROOT_PIN(js, default_value);

  ant_value_t ns = esm_make_namespace_object(js);
  GC_ROOT_PIN(js, ns);

  if (is_object_type(value)) {
    ant_value_t keys = js_own_property_keys(js, value, false, true);
    GC_ROOT_PIN(js, keys);

    ant_value_t key = Ant_Value_Undefined;
    GC_ROOT_PIN(js, key);

    ant_offset_t len = js_arr_len(js, keys);
    for (ant_offset_t i = 0; i < len; i++) {
      key = js_arr_get(js, keys, i);
      if (vtype(key) != kTypeString) continue;
      const char *key_str = js_getstr(js, key, NULL);
      js_setprop(js, ns, key, js_get(js, value, key_str));
    }
  }

  js_set(js, ns, "default", default_value);
  js_set_slot(ns, SLOT_DEFAULT, default_value);
  esm_seal_namespace(js, ns);
  
  return ns;
}

static ant_value_t esm_cache_json_require(ant_t *js, esm_module_t *mod, ant_value_t value) {
  ant_value_t entry = esm_require_cache_lookup(js, mod->resolved_path, strlen(mod->resolved_path));
  if (vtype(entry) != kTypeUndefined) return entry;

  entry = esm_create_cjs_module(js, mod->resolved_path, js->modules.cjs.parent);
  if (is_err(entry)) return entry;

  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, entry);
  js_set(js, entry, "exports", value);
  js_set(js, entry, "loaded", Ant_Value_True);

  ant_value_t stored = esm_require_cache_store(js, mod->resolved_path, entry);
  if (is_err(stored)) esm_cjs_update_children(js, js->modules.cjs.parent, entry, true);

  return is_err(stored) ? stored : entry;
}

static ant_value_t esm_complete_value_module(ant_t *js, esm_module_t *mod, ant_value_t value, ant_value_t require_module) {
  if (is_err(value)) {
    mod->status = ESM_MODULE_UNLOADED;
    return value;
  }

  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, value);

  ant_value_t ns = esm_value_namespace(js, value, value);
  GC_ROOT_PIN(js, ns);

  bool json_require = mod->kind == ESM_MODULE_KIND_JSON && !is_object_type(require_module);
  ant_value_t entry = json_require ? esm_cache_json_require(js, mod, value) : Ant_Value_Undefined;
  
  if (is_err(entry)) {
    mod->status = ESM_MODULE_UNLOADED;
    return entry;
  }

  mod->namespace_obj = ns;
  mod->default_export = value;
  mod->status = ESM_MODULE_LOADED;
  
  js_set_slot(ns, SLOT_MODULE_LOADING, Ant_Value_Undefined);
  
  return ns;
}

static void esm_builtin_default_exports(ant_t *js, const esm_module_t *mod, ant_value_t ns) {
  if (!mod->builtin || vtype(js_get_slot(ns, SLOT_DEFAULT)) != kTypeUndefined) return;

  GC_ROOT_SCOPE(root_mark, js);
  ant_value_t exports = Ant_Object_Create(js);
  GC_ROOT_PIN(js, exports);
  ant_value_t keys = js_own_property_keys(js, ns, false, true);
  GC_ROOT_PIN(js, keys);

  ant_offset_t len = is_err(keys) ? 0 : js_arr_len(js, keys);
  for (ant_offset_t i = 0; i < len; i++) {
    ant_value_t key = js_arr_get(js, keys, i);
    if (vtype(key) != kTypeString) continue;
    js_setprop(js, exports, key, js_get(js, ns, js_getstr(js, key, NULL)));
  }

  setprop_cstr_attrs(js, ns, "default", 7, exports, ANT_PROP_ATTR_ENUMERABLE);
  js_set_slot_wb(js, ns, SLOT_DEFAULT, exports);
}

static ant_value_t esm_complete_namespace_module(ant_t *js, esm_module_t *mod, ant_value_t ns) {
  mod->namespace_obj = ns;
  esm_builtin_default_exports(js, mod, ns);
  mod->default_export = esm_default_export_or_namespace(js, ns);
  mod->status = ESM_MODULE_LOADED;
  js_set_slot(ns, SLOT_MODULE_LOADING, Ant_Value_Undefined);
  esm_seal_namespace(js, ns);
  return ns;
}

static bool esm_is_main_path(ant_t *js, const char *resolved_path) {
  const char *main_path = js->modules.main_path;
  return main_path && strcmp(resolved_path, main_path) == 0;
}

static ant_value_t esm_prepare_eval_ctx(
  ant_t *js, const char *resolved_path, ant_value_t ns, ant_module_format_t format,
  bool is_main, const char *fallback_parent_path, ant_module_t *out_ctx
) {
  ant_value_t module_ctx = js_create_module_context(js, resolved_path, is_main);
  
  if (is_err(module_ctx)) return module_ctx;
  js_module_ctx_link_namespace(js, module_ctx, ns);
  if (is_main) js->modules.entry = ns;

  *out_ctx = (ant_module_t){
    .module_ns = ns,
    .module_ctx = module_ctx,
    .prev_import_meta_prop = Ant_Value_Undefined,
    .format = format,
    .prev = NULL,
  };
  
  return Ant_Value_Undefined;
}

static char *esm_try_resolve_from_extension_list(
  ant_t *js,
  const char *dir,
  const char *spec,
  const char *first_ext,
  const char *skip_ext
) {
  char *result = NULL;
  if (first_ext && first_ext[0]) {
    if ((result = esm_try_resolve(js, dir, spec, first_ext))) return result;
  }

  const char *const *exts = module_resolve_extensions;
  for (int i = 0; exts[i]; i++) {
    if (skip_ext && strcmp(skip_ext, exts[i]) == 0) continue;
    if ((result = esm_try_resolve(js, dir, spec, exts[i]))) return result;
  }
  return NULL;
}

char *esm_get_base_dir(ant_t *js, const char *base_path) {
  bool can_cache = base_path && base_path[0];
  if (can_cache) {
    char *cached = NULL;
    if (esm_base_dir_cache_get(js, base_path, &cached)) return cached;
  }

  if (!base_path || !base_path[0]) {
    char cwd[PATH_MAX];
    if (!getcwd(cwd, sizeof(cwd))) return NULL;
    return strdup(cwd);
  }

  char candidate[PATH_MAX];
  if (esm_path_is_absolute(base_path)) {
    snprintf(candidate, sizeof(candidate), "%s", base_path);
  } else {
    char cwd[PATH_MAX];
    if (!getcwd(cwd, sizeof(cwd))) return NULL;
    snprintf(candidate, sizeof(candidate), "%s/%s", cwd, base_path);
  }

  char *out = realpath(candidate, NULL);
  struct stat st;
  
  if (!out) {
    char *dir = dirname(candidate);
    out = realpath(dir, NULL);
    if (!out) out = strdup(dir);
  } else if (stat(out, &st) != 0 || !S_ISDIR(st.st_mode)) esm_path_ascend(out);

  if (can_cache && out) esm_base_dir_cache_put(js, base_path, out);
  return out;
}

static bool esm_split_package_specifier(
  const char *specifier,
  char *package_name,
  size_t package_name_size,
  const char **subpath_out
) {
  if (!specifier || !specifier[0]) return false;
  if (specifier[0] == '.' || specifier[0] == '/' || specifier[0] == '#') return false;

  const char *slash = NULL;
  if (specifier[0] == '@') {
    const char *first = strchr(specifier, '/');
    if (!first || first == specifier + 1) return false;
    slash = strchr(first + 1, '/');
    if (first[1] == '\0') return false;
    if (!slash) {
      if (strlen(specifier) >= package_name_size) return false;
      strcpy(package_name, specifier);
      *subpath_out = NULL;
      return true;
    }
  } else slash = strchr(specifier, '/');

  size_t name_len = slash ? (size_t)(slash - specifier) : strlen(specifier);
  if (name_len == 0 || name_len >= package_name_size) return false;
  memcpy(package_name, specifier, name_len);
  package_name[name_len] = '\0';

  *subpath_out = slash ? slash + 1 : NULL;
  return true;
}

static char *esm_find_node_module_dir(ant_t *js, const char *start_dir, const char *package_name) {
  if (!start_dir || !package_name) return NULL;

  char *cached_initial = NULL;
  if (esm_package_dir_cache_get(js, start_dir, package_name, &cached_initial)) return cached_initial;

  char current[PATH_MAX];
  snprintf(current, sizeof(current), "%s", start_dir);

  while (true) {
    char *cached_dir = NULL;
    if (esm_package_dir_cache_get(js, current, package_name, &cached_dir)) {
      esm_package_dir_cache_put(js, start_dir, package_name, cached_dir);
      return cached_dir;
    }

    char candidate[PATH_MAX];
    snprintf(candidate, sizeof(candidate), "%s/node_modules/%s", current, package_name);

    char *package_dir = esm_resolve_existing_directory_path(candidate);
    if (package_dir) {
      esm_package_dir_cache_put(js, current, package_name, package_dir);
      esm_package_dir_cache_put(js, start_dir, package_name, package_dir);
      return package_dir;
    }

    if (!esm_path_ascend(current)) break;
  }

  esm_package_dir_cache_put(js, start_dir, package_name, NULL);
  return NULL;
}

static bool esm_matches_pattern_key(const char *key, const char *request, const char **capture, size_t *capture_len) {
  const char *star = strchr(key, '*');
  if (!star) return false;

  size_t key_len = strlen(key);
  size_t req_len = strlen(request);
  size_t prefix_len = (size_t)(star - key);
  size_t suffix_len = key_len - prefix_len - 1;
  
  if (req_len <= prefix_len + suffix_len) return false;
  if (strncmp(request, key, prefix_len) != 0) return false;
  if (suffix_len > 0 && strcmp(request + req_len - suffix_len, star + 1) != 0) return false;

  *capture = request + prefix_len;
  *capture_len = req_len - prefix_len - suffix_len;
  
  return true;
}

static char *esm_replace_star(const char *pattern, const char *capture, size_t capture_len) {
  const char *star = strchr(pattern, '*');
  if (!star) return strdup(pattern);

  size_t prefix_len = (size_t)(star - pattern);
  size_t suffix_len = strlen(star + 1);
  size_t out_len = prefix_len + capture_len + suffix_len;
  char *out = (char *)malloc(out_len + 1);
  if (!out) return NULL;

  memcpy(out, pattern, prefix_len);
  memcpy(out + prefix_len, capture, capture_len);
  memcpy(out + prefix_len + capture_len, star + 1, suffix_len);
  out[out_len] = '\0';
  
  return out;
}

const char *esm_platform_condition(ant_t *js) {
  return js && (js->runtime.flags & ANT_RUNTIME_WEB_COMPAT) ? "browser" : "node";
}

static bool esm_condition_active(ant_t *js, const char *key, bool prefer_require) {
  if (!key) return false;
  if (strcmp(key, "default") == 0) return true;

  ant_esm_state_t *st = js ? js->modules.state : NULL;
  if (st && st->active_conditions) {
    for (int i = 0; i < st->active_condition_count; i++)
      if (strcmp(st->active_conditions[i], key) == 0) return true;
    return false;
  }

  return strcmp(key, prefer_require ? "require" : "import") == 0 || strcmp(key, esm_platform_condition(js)) == 0;
}

static const char *esm_builtin_name(esm_builtin_t builtin) {
  if (builtin.alias) return builtin.alias->source_name;
  return ant_library_name(builtin.host ? &builtin.host->entry : builtin.library);
}

typedef enum {
  ESM_MAPPING_UNMATCHED,
  ESM_MAPPING_REFUSED,
  ESM_MAPPING_INVALID,
  ESM_MAPPING_CHOSEN,
} esm_mapping_t;

typedef struct {
  ant_t *js;
  const char *package_dir;
  const char *importer;
  const char *key;
  const char *capture;
  size_t capture_len;
  bool imports;
  bool prefer_require;
} esm_mapping_request_t;

static bool esm_path_leaves_package(const char *path, size_t len) {
  char *decoded = memchr(path, '%', len) ? esm_percent_decode(path, len, &len) : NULL;
  defer free(decoded);
  
  const char *part = decoded ? decoded : path;
  for (const char *end = part + len; part <= end;) {
    size_t part_len = 0;
    while (part + part_len < end && !esm_is_path_sep(part[part_len])) part_len++;
    
    bool dots = part_len > 0 && part_len <= 2 && part[0] == '.' && part[part_len - 1] == '.';
    if (dots || (part_len == 12 && strncasecmp(part, "node_modules", part_len) == 0)) return true;
    part += part_len + 1;
  }
  
  return false;
}

static esm_mapping_t esm_refuse_target(const esm_mapping_request_t *req, yyjson_val *target) {
  char *written = yyjson_is_str(target) ? NULL : yyjson_val_write(target, 0, NULL);
  const char *name = written ? written : yyjson_get_str(target);
  
  const char *from = req->importer ? " imported from " : "", *importer = req->importer ? req->importer : "";
  const char *hint = req->imports || !name || !name[0] || strncmp(name, "./", 2) == 0 ? "" : "; targets must start with \"./\"";
  
  if (strcmp(req->key, ".") == 0) esm_fail(
    req->js, JS_ERR_GENERIC, "ERR_INVALID_PACKAGE_TARGET",
    "Invalid \"exports\" main target \"%s\" defined in the package config %s/package.json%s%s%s",
    name ? name : "", req->package_dir, from, importer, hint
  );
  else esm_fail(
    req->js, JS_ERR_GENERIC, "ERR_INVALID_PACKAGE_TARGET",
    "Invalid \"%s\" target \"%s\" defined for '%s' in the package config %s/package.json%s%s%s",
    req->imports ? "imports" : "exports", name ? name : "", req->key, req->package_dir, from, importer, hint
  );
  
  free(written);
  return ESM_MAPPING_INVALID;
}

static esm_mapping_t esm_refuse_capture(const esm_mapping_request_t *req) {
  int prefix_len = (int)strcspn(req->key, "*");
  esm_fail(
    req->js, JS_ERR_TYPE, "ERR_INVALID_MODULE_SPECIFIER",
    "Invalid module \"%.*s%.*s%s\" request is not a valid match in pattern \"%s\" for the \"%s\" resolution of %s/package.json%s%s",
    prefix_len, req->key, (int)req->capture_len, req->capture, req->key + prefix_len + 1, req->key,
    req->imports ? "imports" : "exports", req->package_dir,
    req->importer ? " imported from " : "", req->importer ? req->importer : ""
  );
  return ESM_MAPPING_INVALID;
}

static esm_mapping_t esm_map_path(const esm_mapping_request_t *req, yyjson_val *target, char **resolved) {
  const char *name = yyjson_get_str(target);
  bool relative = name[0] == '.' && name[1] == '/';
  bool outside = !name[0] || name[0] == '/' || strncmp(name, "../", 3) == 0;
  
  if (!relative && (!req->imports || outside)) return esm_refuse_target(req, target);
  if (relative && esm_path_leaves_package(name + 2, strlen(name + 2))) return esm_refuse_target(req, target);
  if (esm_path_leaves_package(req->capture, req->capture_len)) return esm_refuse_capture(req);

  esm_forget_failure(req->js);
  char *mapped = esm_replace_star(relative ? name + 2 : name, req->capture, req->capture_len);
  if (!mapped) return ESM_MAPPING_CHOSEN;
  defer free(mapped);

  if (relative) {
    *resolved = esm_try_resolve_with_exts(req->js, req->package_dir, mapped, module_resolve_extensions);
    if (!*resolved) *resolved = esm_try_resolve_index(req->js, req->package_dir, mapped, module_resolve_extensions);
    if (!*resolved) esm_fail_missing(req->js, req->package_dir, mapped);
    return ESM_MAPPING_CHOSEN;
  }

  char base[PATH_MAX];
  snprintf(base, sizeof(base), "%s/package.json", req->package_dir);
  
  esm_builtin_t builtin = esm_find_builtin(req->js, mapped, strlen(mapped));
  *resolved = builtin.kind != ANT_BUILTIN_NAME_NONE
    ? strdup(esm_builtin_name(builtin)) 
    : esm_resolve_node_module_cond(req->js, mapped, base, req->prefer_require);
  
  return ESM_MAPPING_CHOSEN;
}

static esm_mapping_t esm_refuse_numeric_keys(const esm_mapping_request_t *req) {
  esm_fail(
    req->js, JS_ERR_GENERIC, "ERR_INVALID_PACKAGE_CONFIG",
    "Invalid package config %s/package.json. \"%s\" cannot contain numeric property keys.",
    req->package_dir, req->imports ? "imports" : "exports"
  );
  return ESM_MAPPING_INVALID;
}

static esm_mapping_t esm_map_target(const esm_mapping_request_t *req, yyjson_val *target, char **resolved) {
  size_t idx, max;
  yyjson_val *key, *value;
  
  if (yyjson_is_str(target)) return esm_map_path(req, target, resolved);
  if (yyjson_is_null(target)) {
    esm_forget_failure(req->js);
    return ESM_MAPPING_REFUSED;
  }
  
  if (yyjson_is_arr(target)) {
    esm_mapping_t last = yyjson_arr_size(target) ? ESM_MAPPING_UNMATCHED : ESM_MAPPING_REFUSED;
    yyjson_arr_foreach(target, idx, max, value) {
      esm_mapping_t mapping = esm_map_target(req, value, resolved);
      if (mapping == ESM_MAPPING_CHOSEN) return mapping;
      if (mapping != ESM_MAPPING_UNMATCHED) last = mapping;
    }
    return last;
  }

  if (!yyjson_is_obj(target)) return esm_refuse_target(req, target);
  yyjson_obj_foreach(target, idx, max, key, value)
    if (is_array_index(yyjson_get_str(key), yyjson_get_len(key))) return esm_refuse_numeric_keys(req);
  
  yyjson_obj_foreach(target, idx, max, key, value) {
    if (!esm_condition_active(req->js, yyjson_get_str(key), req->prefer_require)) continue;
    esm_mapping_t mapping = esm_map_target(req, value, resolved);
    if (mapping != ESM_MAPPING_UNMATCHED) return mapping;
  }

  return ESM_MAPPING_UNMATCHED;
}

static esm_mapping_t esm_map_package_path(esm_mapping_request_t *req, yyjson_val *map, const char *path, char **resolved) {
  bool exact = !strchr(path, '*') && path[strlen(path) - 1] != '/';
  yyjson_val *target = exact ? yyjson_obj_get(map, path) : NULL;
  size_t best_prefix_len = 0, best_len = 0;
  req->key = path;

  size_t idx, max;
  yyjson_val *k, *v;
  
  if (!target) yyjson_obj_foreach(map, idx, max, k, v) {
    const char *key = yyjson_get_str(k);
    const char *capture = NULL;
    size_t capture_len = 0;
    if (!esm_matches_pattern_key(key, path, &capture, &capture_len)) continue;

    size_t prefix_len = strcspn(key, "*"), key_len = yyjson_get_len(k);
    if (target && (prefix_len < best_prefix_len || (prefix_len == best_prefix_len && key_len < best_len))) continue;

    target = v;
    req->key = key;
    req->capture = capture;
    req->capture_len = capture_len;
    best_prefix_len = prefix_len;
    best_len = key_len;
  }

  return target ? esm_map_target(req, target, resolved) : ESM_MAPPING_UNMATCHED;
}

static yyjson_val *esm_package_exports(yyjson_val *root) {
  yyjson_val *exports = yyjson_obj_get(root, "exports");
  return yyjson_is_ctn(exports) || yyjson_is_str(exports) ? exports : NULL;
}

static char *esm_resolve_package_main_entry(ant_t *js, yyjson_val *root, const char *package_dir, const char *const *exts) {
  if (!root || !yyjson_is_obj(root)) return NULL;

  yyjson_val *browser = js && (js->runtime.flags & ANT_RUNTIME_WEB_COMPAT) ? yyjson_obj_get(root, "browser") : NULL;
  yyjson_val *main = browser && yyjson_is_str(browser) ? browser : yyjson_obj_get(root, "main");
  if (!main || !yyjson_is_str(main)) return NULL;

  const char *main_str = yyjson_get_str(main);
  if (!main_str || !main_str[0]) return NULL;

  char *resolved = esm_try_resolve_with_exts(js, package_dir, main_str, exts);
  return resolved ? resolved : esm_try_resolve_index(js, package_dir, main_str, exts);
}

static char *esm_try_resolve_folder_main(ant_t *js, const char *dir, const char *spec, const char *const *exts) {
  char folder[PATH_MAX], pkg_json_path[PATH_MAX];
  if (!dir[0]) snprintf(folder, sizeof(folder), "%s", spec);
  
  else snprintf(folder, sizeof(folder), "%s/%s", dir, spec);
  if (snprintf(pkg_json_path, sizeof(pkg_json_path), "%s/package.json", folder) >= PATH_MAX) return NULL;

  char *lexical = esm_path_has_dot_component(pkg_json_path) ? esm_make_absolute_path(pkg_json_path) : NULL;
  defer free(lexical);

  bool doc_owned = false;
  yyjson_doc *doc = esm_package_json_cache_read(js, lexical ? lexical : pkg_json_path, &doc_owned);
  
  char *resolved = esm_resolve_package_main_entry(js, doc ? yyjson_doc_get_root(doc) : NULL, folder, exts);
  if (doc_owned && doc) yyjson_doc_free(doc);
  
  return resolved;
}

static char *esm_try_resolve_path(ant_t *js, const char *dir, const char *spec, const char *const *exts) {
  char *resolved = esm_try_resolve_with_exts(js, dir, spec, exts);
  if (!resolved) resolved = esm_try_resolve_folder_main(js, dir, spec, exts);
  if (!resolved) resolved = esm_try_resolve_index(js, dir, spec, exts);
  return resolved;
}

static char *esm_try_resolve_path_cond(ant_t *js, const char *dir, const char *spec, bool prefer_require) {
  char *resolved = prefer_require ? esm_try_resolve_path(js, dir, spec, esm_node_extensions) : NULL;
  return resolved ? resolved : esm_try_resolve_path(js, dir, spec, module_resolve_extensions);
}

static char *esm_resolve_package_exports(
  ant_t *js, yyjson_val *exports, const char *package_dir,
  const char *subpath, const char *base_path, bool prefer_require
) {
  const char *importer = prefer_require || !base_path ? NULL : base_path;
  const char *from = importer ? " imported from " : "";
  
  char path[PATH_MAX];
  snprintf(path, sizeof(path), ".%s%s", subpath ? "/" : "", subpath ? subpath : "");

  size_t paths = 0, idx, max;
  yyjson_val *key, *value;
  yyjson_obj_foreach(exports, idx, max, key, value) if (yyjson_get_str(key)[0] == '.') paths++;

  if (paths && paths != yyjson_obj_size(exports)) {
    esm_fail(
      js, JS_ERR_GENERIC, "ERR_INVALID_PACKAGE_CONFIG",
      "Invalid package config %s/package.json. \"exports\" cannot contain some keys starting with '.' and some not. "
      "The exports object must either be an object of package subpath keys or an object of main entry condition name keys only.",
      package_dir
    );
    return NULL;
  }

  esm_mapping_request_t req = {
    .js = js, .package_dir = package_dir, .importer = importer,
    .key = ".", .capture = "", .prefer_require = prefer_require,
  };

  char *resolved = NULL;
  esm_mapping_t mapping = ESM_MAPPING_UNMATCHED;
  if (paths) mapping = esm_map_package_path(&req, exports, path, &resolved);
  else if (!subpath) mapping = esm_map_target(&req, exports, &resolved);
  if (mapping == ESM_MAPPING_CHOSEN || mapping == ESM_MAPPING_INVALID) return resolved;

  if (subpath) esm_fail(
    js, JS_ERR_GENERIC, "ERR_PACKAGE_PATH_NOT_EXPORTED",
    "Package subpath '%s' is not defined by \"exports\" in %s/package.json%s%s", path, package_dir, from, importer ? importer : ""
  );
  else esm_fail(
    js, JS_ERR_GENERIC, "ERR_PACKAGE_PATH_NOT_EXPORTED",
    "No \"exports\" main defined in %s/package.json%s%s", package_dir, from, importer ? importer : ""
  );
  
  return NULL;
}

static char *esm_resolve_package_entrypoint(ant_t *js, const char *package_dir, const char *subpath, const char *base_path, bool prefer_require) {
  char pkg_json_path[PATH_MAX];
  snprintf(pkg_json_path, sizeof(pkg_json_path), "%s/package.json", package_dir);

  bool doc_owned = false;
  yyjson_doc *doc = esm_package_json_cache_read(js, pkg_json_path, &doc_owned);
  if (esm_failure(js)->code) return NULL;
  
  yyjson_val *root = doc ? yyjson_doc_get_root(doc) : NULL;
  yyjson_val *exports = esm_package_exports(root);
  char *resolved = NULL;

  if (exports) resolved = esm_resolve_package_exports(js, exports, package_dir, subpath, base_path, prefer_require);
  else if (!subpath || !subpath[0]) {
    resolved = esm_resolve_package_main_entry(js, root, package_dir, esm_node_extensions);
    if (!resolved) resolved = esm_try_resolve_index(js, package_dir, ".", esm_node_extensions);
    if (!resolved) resolved = esm_resolve_package_main_entry(js, root, package_dir, module_resolve_extensions);
    if (!resolved) resolved = esm_try_resolve_index(js, package_dir, ".", module_resolve_extensions);
  } else {
    resolved = esm_try_resolve_path_cond(js, package_dir, subpath, prefer_require);
    if (!resolved && !prefer_require) esm_fail_missing(js, package_dir, subpath);
  }

  if (doc_owned && doc) yyjson_doc_free(doc);
  return resolved;
}

yyjson_doc *esm_find_nearest_package_json(ant_t *js, const char *start_dir, char *scope_dir, size_t scope_dir_size, bool stop_at_node_modules, bool *out_owned) {
  esm_forget_failure(js);
  *out_owned = false;
  if (!start_dir || !start_dir[0]) return NULL;

  char current[PATH_MAX];
  snprintf(current, sizeof(current), "%s", start_dir);

  while (true) {
    if (stop_at_node_modules) {
      char *sep = esm_path_last_sep(current);
      const char *base = sep ? sep + 1 : current;
      if (strcmp(base, "node_modules") == 0) return NULL;
    }

    char pkg_json_path[PATH_MAX];
    snprintf(pkg_json_path, sizeof(pkg_json_path), "%s/package.json", current);

    yyjson_doc *doc = esm_package_json_cache_read(js, pkg_json_path, out_owned);
    if (doc) {
      if (scope_dir && scope_dir_size) snprintf(scope_dir, scope_dir_size, "%s", current);
      return doc;
    }

    if (esm_failure(js)->code || !esm_path_ascend(current)) break;
  }

  *out_owned = false;
  return NULL;
}

static const char esm_browser_empty_module[] = "ant:internal/empty";
static bool esm_web_compat(ant_t *js) { return js && (js->runtime.flags & ANT_RUNTIME_WEB_COMPAT); }
static bool esm_is_browser_empty(const char *path) { return path && strcmp(path, esm_browser_empty_module) == 0; }

static yyjson_val *esm_browser_map_find(yyjson_val *map, const char *key, size_t key_len) {
  size_t idx, max;
  yyjson_val *k, *v;
  yyjson_obj_foreach(map, idx, max, k, v) {
    const char *name = yyjson_get_str(k);
    if (name && yyjson_get_len(k) == key_len && memcmp(name, key, key_len) == 0) return v;
  }
  return NULL;
}

static char *esm_browser_map_apply(ant_t *js, yyjson_val *target, const char *scope_dir) {
  if (yyjson_is_false(target)) return strdup(esm_browser_empty_module);
  if (!yyjson_is_str(target)) return NULL;

  const char *value = yyjson_get_str(target);
  if (!esm_is_relative_specifier(value)) return strdup(value);

  const char *spec = strncmp(value, "./", 2) == 0 ? value + 2 : value;
  return esm_try_resolve_path(js, scope_dir, spec, module_resolve_extensions);
}

typedef struct {
  yyjson_doc *doc;
  yyjson_val *map;
  bool owned;
  char scope_dir[PATH_MAX];
} esm_browser_scope_t;

static bool esm_browser_scope_open(ant_t *js, const char *start_dir, esm_browser_scope_t *scope) {
  scope->doc = esm_find_nearest_package_json(js, start_dir, scope->scope_dir, sizeof(scope->scope_dir), false, &scope->owned);
  yyjson_val *root = scope->doc ? yyjson_doc_get_root(scope->doc) : NULL;
  yyjson_val *map = root && yyjson_is_obj(root) ? yyjson_obj_get(root, "browser") : NULL;
  scope->map = map && yyjson_is_obj(map) ? map : NULL;
  if (!scope->map && scope->owned) yyjson_doc_free(scope->doc);
  return scope->map != NULL;
}

static void esm_browser_scope_close(esm_browser_scope_t *scope) {
  if (scope->owned && scope->doc) yyjson_doc_free(scope->doc);
}

static char *esm_browser_remap_specifier(ant_t *js, char *specifier, const char *base_path) {
  if (!esm_web_compat(js) || !specifier || !specifier[0]) return specifier;
  if (esm_is_relative_specifier(specifier) || esm_path_is_absolute(specifier) || specifier[0] == '#' || esm_is_url(specifier)) return specifier;

  char *start_dir = esm_get_base_dir(js, base_path);
  if (!start_dir) return specifier;

  esm_browser_scope_t scope;
  bool has_map = esm_browser_scope_open(js, start_dir, &scope);
  free(start_dir);
  if (!has_map) return specifier;

  yyjson_val *target = esm_browser_map_find(scope.map, specifier, strlen(specifier));
  char *mapped = target ? esm_browser_map_apply(js, target, scope.scope_dir) : NULL;
  esm_browser_scope_close(&scope);

  if (!mapped) return specifier;
  free(specifier);
  return mapped;
}

static char *esm_browser_remap_file(ant_t *js, char *resolved, bool prefer_require) {
  if (!resolved || esm_has_builtin_scheme(resolved)) return resolved;

  char *start_dir = strdup(resolved);
  if (!start_dir) return resolved;
  char *sep = esm_path_last_sep(start_dir);
  if (sep) *sep = '\0';

  esm_browser_scope_t scope;
  bool has_map = esm_browser_scope_open(js, start_dir, &scope);
  free(start_dir);
  if (!has_map) return resolved;

  size_t scope_len = strlen(scope.scope_dir);
  const char *rel = strncmp(resolved, scope.scope_dir, scope_len) == 0 && resolved[scope_len] == '/'
    ? resolved + scope_len + 1 : NULL;

  yyjson_val *target = NULL;
  if (rel) {
    const char *ext = strrchr(rel, '.');
    const char *slash = strrchr(rel, '/');
    size_t full = strlen(rel);
    size_t stem = ext && (!slash || ext > slash) ? (size_t)(ext - rel) : full;
    char key[PATH_MAX];

    for (int variant = 0; variant < 4 && !target; variant++) {
      bool dotted = variant % 2 == 0;
      size_t len = variant < 2 ? full : stem;
      if (variant >= 2 && stem == full) break;
      int n = snprintf(key, sizeof(key), "%s%.*s", dotted ? "./" : "", (int)len, rel);
      if (n > 0 && (size_t)n < sizeof(key)) target = esm_browser_map_find(scope.map, key, (size_t)n);
    }
  }

  char *mapped = target ? esm_browser_map_apply(js, target, scope.scope_dir) : NULL;
  if (mapped && !esm_is_browser_empty(mapped) && !esm_path_is_absolute(mapped)) {
    char base[PATH_MAX];
    snprintf(base, sizeof(base), "%s/package.json", scope.scope_dir);
    char *bare = esm_resolve_node_module_cond(js, mapped, base, prefer_require);
    free(mapped);
    mapped = bare;
  }

  esm_browser_scope_close(&scope);
  if (!mapped) return resolved;
  free(resolved);
  return mapped;
}

static char *esm_resolve_package_imports(ant_t *js, const char *specifier, const char *base_path, bool prefer_require) {
  char *start_dir = esm_get_base_dir(js, base_path);
  if (!start_dir) return NULL;

  char scope_dir[PATH_MAX];
  bool doc_owned = false;
  yyjson_doc *doc = esm_find_nearest_package_json(js, start_dir, scope_dir, sizeof(scope_dir), false, &doc_owned);
  defer if (doc_owned) yyjson_doc_free(doc);
  
  free(start_dir);
  if (esm_failure(js)->code) return NULL;

  yyjson_val *imports = doc ? yyjson_obj_get(yyjson_doc_get_root(doc), "imports") : NULL;
  if (!imports && prefer_require) return NULL;

  const char *importer = base_path ? base_path : "";
  if (!specifier[1] || specifier[strlen(specifier) - 1] == '/') {
    esm_fail(
      js, JS_ERR_TYPE, "ERR_INVALID_MODULE_SPECIFIER",
      "Invalid module \"%s\" is not a valid internal imports specifier name imported from %s", specifier, importer
    );
    return NULL;
  }

  esm_mapping_request_t req = {
    .js = js, .package_dir = scope_dir, .importer = importer,
    .capture = "", .imports = true, .prefer_require = prefer_require,
  };

  char *resolved = NULL;
  esm_mapping_t mapping = esm_map_package_path(&req, imports, specifier, &resolved);
  if (mapping == ESM_MAPPING_CHOSEN || mapping == ESM_MAPPING_INVALID) return resolved;

  esm_fail(
    js, JS_ERR_TYPE, "ERR_PACKAGE_IMPORT_NOT_DEFINED",
    "Package import specifier \"%s\" is not defined%s%s%s imported from %s", specifier,
    doc ? " in package " : "", doc ? scope_dir : "", doc ? "/package.json" : "", importer
  );
  return NULL;
}

static char *esm_resolve_package_self_reference(
  ant_t *js,
  const char *start_dir,
  const char *package_name,
  const char *subpath,
  const char *base_path,
  bool prefer_require,
  bool *matched
) {
  *matched = false;

  char scope_dir[PATH_MAX];
  bool doc_owned = false;
  yyjson_doc *doc = esm_find_nearest_package_json(js, start_dir, scope_dir, sizeof(scope_dir), true, &doc_owned);
  if (!doc) return NULL;

  yyjson_val *root = yyjson_doc_get_root(doc);
  yyjson_val *name = (root && yyjson_is_obj(root)) ? yyjson_obj_get(root, "name") : NULL;
  const char *name_str = (name && yyjson_is_str(name)) ? yyjson_get_str(name) : NULL;

  bool is_self = name_str && strcmp(name_str, package_name) == 0 && esm_package_exports(root);

  if (doc_owned) yyjson_doc_free(doc);
  if (!is_self) return NULL;

  *matched = true;
  return esm_resolve_package_entrypoint(js, scope_dir, subpath, base_path, prefer_require);
}

static bool esm_package_ends_lookup(ant_t *js, const char *package_dir, bool *exports) {
  *exports = false;
  char pkg_json_path[PATH_MAX];
  if (snprintf(pkg_json_path, sizeof(pkg_json_path), "%s/package.json", package_dir) >= PATH_MAX) return false;

  bool doc_owned = false;
  yyjson_doc *doc = esm_package_json_cache_read(js, pkg_json_path, &doc_owned);
  if (!doc) {
    struct stat st;
    return esm_lstat_path(pkg_json_path, &st);
  }

  yyjson_val *root = yyjson_doc_get_root(doc);
  *exports = esm_package_exports(root) != NULL;
  bool names_entry = *exports || yyjson_get_len(yyjson_obj_get(root, "main")) > 0;
  
  if (doc_owned) yyjson_doc_free(doc);
  return names_entry;
}

static char *esm_find_required_module(
  ant_t *js, const char *start_dir, const char *specifier,
  const char *package_name, const char *subpath, const char *base_path, bool has_folder
) {
  char current[PATH_MAX], modules[PATH_MAX], candidate[PATH_MAX];
  snprintf(current, sizeof(current), "%s", start_dir);

  do {
    if (snprintf(modules, sizeof(modules), "%s/node_modules", current) >= PATH_MAX) return NULL;
    if (has_folder && snprintf(candidate, sizeof(candidate), "%s/%s", modules, package_name) >= PATH_MAX) return NULL;
    
    char *package_dir = has_folder ? esm_resolve_existing_directory_path(candidate) : NULL;
    defer free(package_dir);
    
    bool exports = false;
    bool ends = package_dir && esm_package_ends_lookup(js, package_dir, &exports);
    
    char *resolved = exports ? NULL : esm_try_resolve_with_exts(js, modules, specifier, esm_node_extensions);
    if (!resolved && package_dir) resolved = esm_resolve_package_entrypoint(js, package_dir, subpath, base_path, true);
    if (resolved || ends) return resolved;
  } while (esm_path_ascend(current));
  
  return NULL;
}

char *esm_resolve_node_module_cond(ant_t *js, const char *specifier, const char *base_path, bool prefer_require) {
  char package_name[PATH_MAX];
  const char *subpath = NULL;
  bool named = esm_split_package_specifier(specifier, package_name, sizeof(package_name), &subpath);
  if (!named || (!prefer_require && strchr(package_name, '\\'))) {
    if (!prefer_require && specifier[0] != '#') esm_fail(
      js, JS_ERR_TYPE, "ERR_INVALID_MODULE_SPECIFIER",
      "Invalid module \"%s\" is not a valid package name imported from %s", specifier, base_path ? base_path : ""
    );
    return NULL;
  }

  char *start_dir = esm_get_base_dir(js, base_path);
  if (!start_dir) return NULL;

  bool self_matched = false;
  char *resolved = esm_resolve_package_self_reference(js, start_dir, package_name, subpath, base_path, prefer_require, &self_matched);

  const esm_failure_t *failure = esm_failure(js);
  if (!resolved && !self_matched && !failure->code) {
    char *package_dir = esm_find_node_module_dir(js, start_dir, package_name);
    if (package_dir) resolved = esm_resolve_package_entrypoint(js, package_dir, subpath, base_path, prefer_require);
    
    if (!resolved && prefer_require && !failure->code && !failure->missing_path) resolved = esm_find_required_module(
      js, start_dir, specifier, package_name, 
      subpath, base_path, package_dir != NULL
    );
    
    free(package_dir);
  }

  free(start_dir);
  return resolved;
}

static char *esm_resolve_relative_path(ant_t *js, const char *specifier, const char *base_path, bool prefer_require) {
  char *base_copy = strdup(base_path);
  if (!base_copy) return NULL;
  defer free(base_copy);
  
  char *dir = dirname(base_copy);
  char *result = NULL;

  const char *spec = specifier;
  if (strncmp(specifier, "./", 2) == 0) spec = specifier + 2;
  
  if (prefer_require && !is_typescript_file(base_path)) result = esm_try_resolve_path(js, dir, spec, esm_node_extensions);
  if (result || (result = esm_try_resolve(js, dir, spec, ""))) return result;
  if (esm_has_extension(spec)) {
    result = esm_try_resolve_relative_typescript_source_fallback(js, dir, spec, base_path);
    if (result || !prefer_require) return result;
  }

  char *base_ext = esm_get_extension(base_path);
  if (!base_ext) return result;
  defer free(base_ext);

  if ((result = esm_try_resolve_from_extension_list(js, dir, spec, base_ext, base_ext))) return result;
  if ((result = esm_try_resolve_folder_main(js, dir, spec, module_resolve_extensions))) return result;

  char idx[PATH_MAX];
  snprintf(idx, sizeof(idx), "%s/index%s", spec, base_ext);
  if ((result = esm_try_resolve(js, dir, idx, ""))) return result;

  snprintf(idx, sizeof(idx), "%s/index", spec);
  result = esm_try_resolve_from_extension_list(js, dir, idx, base_ext, base_ext);
  
  return result;
}

static char *esm_probe_tsconfig_target(ant_t *js, const char *candidate, void *ctx) {
  char *resolved = esm_try_resolve_path(js, "", candidate, module_resolve_extensions);
  if (resolved || !esm_has_extension(candidate)) return resolved;

  const char *base_path = ctx;
  if (!base_path || !is_typescript_file(base_path)) return NULL;

  char *ts_candidate = resolve_typescript_source_fallback(candidate);
  if (!ts_candidate) return NULL;

  resolved = esm_try_resolve(js, "", ts_candidate, "");
  free(ts_candidate);
  return resolved;
}

static char *esm_resolve_tsconfig_paths(ant_t *js, const char *specifier, const char *base_path) {
  char *start_dir = esm_get_base_dir(js, base_path);
  if (!start_dir) return NULL;

  char *resolved = esm_tsconfig_resolve(js, specifier, start_dir, esm_probe_tsconfig_target, (void *)base_path);
  free(start_dir);
  return resolved;
}

static char *esm_resolve_path_cond_unmapped(ant_t *js, const char *specifier, const char *base_path, bool prefer_require) {
  if (!specifier || !specifier[0]) return NULL;

  const ant_bundle_t *vfs = js && js->modules.state ? js->modules.state->bundle : NULL;
  if (vfs) {
    const char *hit = ant_bundle_resolve(vfs, base_path, specifier, prefer_require);
    if (hit) return strdup(hit);
    if (esm_path_is_absolute(specifier) && ant_bundle_has_key(vfs, specifier)) return strdup(specifier);
    if (base_path && ant_bundle_has_key(vfs, base_path)) return NULL;
  }

  if (esm_registry_specifier(specifier)) return esm_registry_resolve(js, specifier, base_path, prefer_require);
  if (esm_path_is_absolute(specifier)) return esm_try_resolve_path_cond(js, "", specifier, prefer_require);
  if (esm_is_relative_specifier(specifier)) return esm_resolve_relative_path(js, specifier, base_path, prefer_require);
  if (specifier[0] == '#') return esm_resolve_package_imports(js, specifier, base_path, prefer_require);

  char *mapped = esm_resolve_tsconfig_paths(js, specifier, base_path);
  if (mapped) return mapped;

  return esm_resolve_node_module_cond(js, specifier, base_path, prefer_require);
}

static char *esm_resolve_path_cond_uncached(ant_t *js, const char *specifier, const char *base_path, bool prefer_require) {
  char *resolved = esm_resolve_path_cond_unmapped(js, specifier, base_path, prefer_require);
  if (esm_web_compat(js)) resolved = esm_browser_remap_file(js, resolved, prefer_require);
  if (!esm_failure(js)->code) return resolved;
  
  free(resolved);
  return NULL;
}

static char *esm_resolve_path_cond(ant_t *js, const char *specifier, const char *base_path, bool prefer_require) {
  ant_esm_state_t *st = js ? js->modules.state : NULL;
  if (st && st->active_conditions)
    return esm_resolve_path_cond_uncached(js, specifier, base_path, prefer_require);

  char *owned_base = NULL;
  const char *base_key = esm_borrow_cache_key((base_path && base_path[0]) ? base_path : ".", &owned_base);
  if (!base_key || !specifier) return esm_resolve_path_cond_uncached(js, specifier, base_path, prefer_require);

  char *resolved = esm_resolve_cache_get(js, specifier, base_key, prefer_require);
  if (!resolved) {
    resolved = esm_resolve_path_cond_uncached(js, specifier, base_path, prefer_require);
    if (resolved) esm_resolve_cache_put(js, specifier, base_key, prefer_require, resolved);
  }

  free(owned_base);
  return resolved;
}

char *esm_resolve_path(ant_t *js, const char *specifier, const char *base_path) {
  return esm_resolve_path_cond(js, specifier, base_path, false);
}

char *esm_resolve_path_require(ant_t *js, const char *specifier, const char *base_path) {
  return esm_resolve_path_cond(js, specifier, base_path, true);
}

static bool esm_has_suffix(const char *path, const char *ext) {
  size_t len = strlen(path);
  size_t elen = strlen(ext);
  return len > elen && strcmp(path + len - elen, ext) == 0;
}

bool esm_is_json(const char *path) {
  return esm_has_suffix(path, ".json");
}

static inline bool esm_is_text(const char *path) {
  return 
    esm_has_suffix(path, ".txt") ||
    esm_has_suffix(path, ".md") ||
    esm_has_suffix(path, ".html") ||
    esm_has_suffix(path, ".css");
}

static inline bool esm_is_image(const char *path) {
  return
    esm_has_suffix(path, ".png") ||
    esm_has_suffix(path, ".jpg") ||
    esm_has_suffix(path, ".jpeg") ||
    esm_has_suffix(path, ".gif") ||
    esm_has_suffix(path, ".svg") ||
    esm_has_suffix(path, ".webp");
}

static inline bool esm_is_native(const char *path) {
  return esm_has_suffix(path, ".node");
}

static inline bool esm_is_cjs_extension(const char *path) {
  return
    esm_has_suffix(path, ".cjs") ||
    esm_has_suffix(path, ".cts");
}

static inline bool esm_is_esm_extension(const char *path) {
  return
    esm_has_suffix(path, ".mjs") ||
    esm_has_suffix(path, ".mts");
}

static bool esm_is_extensionless(const char *path) {
  if (!path || !path[0]) return false;
  const char *basename = esm_path_last_sep_const(path);
  basename = basename ? basename + 1 : path;
  return basename[0] != '\0' && strchr(basename, '.') == NULL;
}

static bool esm_lookup_package_type(ant_t *js, const char *resolved_path, esm_package_type_t *out_type) {
  if (out_type) *out_type = ESM_PACKAGE_TYPE_NONE;
  if (!resolved_path || !resolved_path[0]) return false;

  char path_copy[PATH_MAX];
  snprintf(path_copy, sizeof(path_copy), "%s", resolved_path);
  char *dir = dirname(path_copy);
  if (!dir || !dir[0]) return false;

  bool doc_owned = false;
  yyjson_doc *doc = esm_find_nearest_package_json(js, dir, NULL, 0, false, &doc_owned);
  if (!doc) return false;

  yyjson_val *root = yyjson_doc_get_root(doc);
  yyjson_val *type = (root && yyjson_is_obj(root)) ? yyjson_obj_get(root, "type") : NULL;
  const char *type_str = (type && yyjson_is_str(type)) ? yyjson_get_str(type) : NULL;

  if (type_str && strcmp(type_str, "module") == 0) {
    if (out_type) *out_type = ESM_PACKAGE_TYPE_MODULE;
  } else if (type_str && strcmp(type_str, "commonjs") == 0) {
    if (out_type) *out_type = ESM_PACKAGE_TYPE_COMMONJS;
  }

  if (doc_owned) yyjson_doc_free(doc);
  return true;
}

ant_module_format_t esm_decide_module_format(ant_t *js, const char *resolved_path) {
  esm_forget_failure(js);
  if (!resolved_path || !resolved_path[0] || esm_is_data_url(resolved_path)) return MODULE_EVAL_FORMAT_ESM;
  if (esm_is_cjs_extension(resolved_path)) return MODULE_EVAL_FORMAT_CJS;
  if (esm_is_esm_extension(resolved_path)) return MODULE_EVAL_FORMAT_ESM;

  if (esm_has_suffix(resolved_path, ".js") || esm_is_extensionless(resolved_path)) {
    esm_package_type_t pkg_type = ESM_PACKAGE_TYPE_NONE;
    if (!js->modules.sealed) (void)esm_lookup_package_type(js, resolved_path, &pkg_type);
    if (pkg_type == ESM_PACKAGE_TYPE_MODULE) return MODULE_EVAL_FORMAT_ESM;
    if (pkg_type == ESM_PACKAGE_TYPE_COMMONJS) return MODULE_EVAL_FORMAT_CJS;
    return MODULE_EVAL_FORMAT_UNKNOWN;
  }

  return MODULE_EVAL_FORMAT_ESM;
}

static bool esm_compile_module_only(
  ant_t *js, const char *code, size_t len, ant_module_format_t *format
) {
  GC_ROOT_SAVE(exception_mark, js);
  ant_value_t saved_exception = Ant_Exception_Peek(js);
  GC_ROOT_PIN(js, saved_exception);

  code_arena_mark_t parse_mark = parse_arena_mark(js);
  bool detect = *format == MODULE_EVAL_FORMAT_UNKNOWN;
  sv_ast_t *program = sv_parse(js, code, (ant_offset_t)len, detect ? SV_PARSE_DETECT : SV_PARSE_MODULE, false);
  GC_ROOT_RESTORE(js, exception_mark);

  if (detect && (!program || !(program->flags & FN_MODULE_SYNTAX))) {
    parse_arena_rewind(js, parse_mark);
    Ant_Exception_Set(js, saved_exception);
    *format = MODULE_EVAL_FORMAT_CJS;
    return false;
  }

  *format = MODULE_EVAL_FORMAT_ESM;
  sv_func_t *func = program
    ? js_compile_parsed_bytecode(js, program, code, len, SV_COMPILE_MODULE, 0, Ant_Value_Undefined)
    : NULL;

  parse_arena_rewind(js, parse_mark);
  if (func) sv_code_unit_unpin(func->unit);
  return func != NULL;
}

ant_value_t js_esm_compile_only(ant_t *js, const char *source, size_t len, const char *filename) {
  char *code = malloc(len + 1);
  if (!code) return js_mkerr(js, "OOM compiling source");
  memcpy(code, source, len);
  code[len] = '\0';

  size_t js_len = len;
  const char *strip_detail = NULL;
  int strip_result = strip_typescript_inplace(&code, len, filename, &js_len, &strip_detail);

  if (strip_result < 0) {
    free(code);
    return js_mkerr(js, "TypeScript error: strip failed (%d): %s", strip_result, strip_detail);
  }

  ant_module_format_t format = esm_decide_module_format(js, filename);
  bool compiled = format != MODULE_EVAL_FORMAT_CJS && esm_compile_module_only(js, code, js_len, &format);
  if (format == MODULE_EVAL_FORMAT_CJS) compiled = esm_compile_commonjs_only(js, code, js_len);
  free(code);

  if (compiled) return Ant_Value_Undefined;
  if (Ant_Exception_Pending(js)) return Ant_Exception_Current(js);
  return js_mkerr_typed(js, JS_ERR_INTERNAL | JS_ERR_NO_STACK, "Unexpected compile error");
}

static ant_value_t esm_eval_ambiguous_js_source(
  ant_t *js,
  const char *resolved_path, const char *js_code,
  size_t js_len, ant_value_t ns, ant_module_format_t *format, ant_value_t require_module
) {
  GC_ROOT_SAVE(exception_mark, js);
  ant_value_t saved_exception = Ant_Exception_Peek(js);

  GC_ROOT_PIN(js, saved_exception);
  code_arena_mark_t parse_mark = parse_arena_mark(js);

  sv_ast_t *program = sv_parse(js, js_code, (ant_offset_t)js_len, SV_PARSE_DETECT, false);
  GC_ROOT_RESTORE(js, exception_mark);

  if (!program) {
    parse_arena_rewind(js, parse_mark);
    Ant_Exception_Set(js, saved_exception);
    *format = MODULE_EVAL_FORMAT_CJS;
    if (js->modules.module_stack) js->modules.module_stack->format = *format;
    return esm_load_commonjs_module(js, resolved_path, js_code, js_len, ns, require_module);
  }

  if (program->flags & FN_MODULE_SYNTAX) {
    *format = MODULE_EVAL_FORMAT_ESM;
    if (js->modules.module_stack) js->modules.module_stack->format = *format;
    
    sv_func_t *func = js_compile_parsed_bytecode(
      js, program, js_code, 
      js_len, SV_COMPILE_MODULE, 0, Ant_Value_Undefined
    ); 
    
    parse_arena_rewind(js, parse_mark);
    
    if (!func) {
      if (Ant_Exception_Pending(js)) return Ant_Exception_Current(js);
      return js_mkerr_typed(js, JS_ERR_INTERNAL | JS_ERR_NO_STACK, "Unexpected compile error");
    }

    return js_execute_compiled_module(js, func);
  }

  parse_arena_rewind(js, parse_mark);
  *format = MODULE_EVAL_FORMAT_CJS;
  if (js->modules.module_stack) js->modules.module_stack->format = *format;
  return esm_load_commonjs_module(js, resolved_path, js_code, js_len, ns, require_module);
}

static ant_value_t esm_eval_module_with_format(
  ant_t *js,
  const char *resolved_path, const char *js_code,
  size_t js_len, ant_value_t ns, ant_module_format_t *format, ant_value_t require_module
) {
  if (*format == MODULE_EVAL_FORMAT_UNKNOWN) return esm_eval_ambiguous_js_source(
    js, resolved_path, js_code, 
    js_len, ns, format, require_module
  );
  if (*format == MODULE_EVAL_FORMAT_CJS) 
    return esm_load_commonjs_module(js, resolved_path, js_code, js_len, ns, require_module);
  return js_eval_bytecode_module(js, js_code, js_len);
}

ant_value_t esm_failure_error(ant_t *js) {
  const esm_failure_t *failure = esm_failure(js);
  if (!failure->code) return Ant_Value_Undefined;
  return js_mkerr_code(js, failure->type, failure->code, failure->message ? failure->message : failure->code);
}

static ant_value_t esm_module_format_checked(ant_t *js, const char *resolved_path, ant_module_format_t *format) {
  *format = esm_decide_module_format(js, resolved_path);
  return esm_failure_error(js);
}

ant_value_t js_esm_eval_module_source(
  ant_t *js, const char *resolved_path, const char *js_code, size_t js_len, ant_value_t ns
) {
  if (js->modules.sealed && esm_has_builtin_scheme(resolved_path))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Module key '%s' is reserved for a built-in module", resolved_path);

  ant_module_format_t format;
  ant_module_t eval_ctx;
  
  ant_value_t prep_res = esm_module_format_checked(js, resolved_path, &format);
  if (!is_err(prep_res)) prep_res = esm_prepare_eval_ctx(
    js, resolved_path, ns, format, 
    js->modules.module_stack == NULL, NULL, &eval_ctx
  );
  
  if (is_err(prep_res)) return prep_res;
  js_module_eval_ctx_push(js, &eval_ctx);
  
  ant_value_t result = esm_eval_module_with_format(
    js, resolved_path, js_code, 
    js_len, ns, &format, Ant_Value_Undefined
  );

  js_module_eval_ctx_pop(js, &eval_ctx);
  if (vtype(result) == kTypePromise && vtype(js_get_slot(ns, SLOT_MODULE_EVALUATION)) != kTypePromise)
    js_set_slot_wb(js, ns, SLOT_MODULE_EVALUATION, result);
  return result;
}

static esm_module_kind_t esm_classify_module_kind(const char *resolved_path) {
  if (esm_is_data_url(resolved_path)) return ESM_MODULE_KIND_URL;
  if (esm_is_url(resolved_path)) return ESM_MODULE_KIND_URL;
  if (esm_is_json(resolved_path)) return ESM_MODULE_KIND_JSON;
  if (esm_is_text(resolved_path)) return ESM_MODULE_KIND_TEXT;
  if (esm_is_image(resolved_path)) return ESM_MODULE_KIND_IMAGE;
  if (esm_is_native(resolved_path)) return ESM_MODULE_KIND_NATIVE;
  return ESM_MODULE_KIND_CODE;
}

esm_module_kind_t esm_classify_kind_for_path(const char *resolved_path) {
  return esm_classify_module_kind(resolved_path);
}

esm_module_t *esm_find_module(ant_t *js, const char *module_key) {
  ant_esm_state_t *st = js->modules.state;
  if (!st) return NULL;

  char *owned_key = NULL;
  const char *cache_key = esm_borrow_cache_key(module_key, &owned_key);
  if (!cache_key) return NULL;

  esm_module_t *mod = NULL;
  HASH_FIND_STR(st->modules, cache_key, mod);

  free(owned_key);
  return mod;
}

static esm_module_t *esm_create_module(
  ant_t *js,
  const char *path,
  const char *resolved_path,
  const char *module_key,
  ant_module_format_t format,
  const uint8_t *embedded_code,
  size_t embedded_code_len,
  bool copy_embedded,
  esm_module_kind_t kind_hint
) {
  ant_esm_state_t *st = esm_state(js);
  if (!st) return NULL;

  char *cache_key = esm_make_cache_key(module_key);
  if (!cache_key) return NULL;

  esm_module_t *existing_mod = NULL;
  HASH_FIND_STR(st->modules, cache_key, existing_mod);
  if (existing_mod) {
    free(cache_key);
    return existing_mod;
  }

  esm_module_t *mod = (esm_module_t *)malloc(sizeof(esm_module_t));
  if (!mod) {
    free(cache_key);
    return NULL;
  }

  bool owns_embedded = false;
  if (embedded_code && copy_embedded) {
    uint8_t *copy = (uint8_t *)malloc(embedded_code_len);
    if (!copy) {
      free(cache_key);
      free(mod);
      return NULL;
    }
    memcpy(copy, embedded_code, embedded_code_len);
    embedded_code = copy;
    owns_embedded = true;
  }

  *mod = (esm_module_t){
    .path = strdup(path),
    .cache_key = cache_key,
    .resolved_path = strdup(resolved_path),
    .namespace_obj = Ant_Value_Undefined,
    .default_export = Ant_Value_Undefined,
    .require_entry = Ant_Value_Undefined,
    .status = ESM_MODULE_UNLOADED,
    .kind = kind_hint != ESM_MODULE_KIND_NONE ? kind_hint : esm_classify_module_kind(resolved_path),
    .format = format,
    .url_content = NULL,
    .url_content_len = 0,
    .embedded_code = embedded_code,
    .embedded_code_len = embedded_code_len,
    .owns_embedded = owns_embedded,
  };

  if (!mod->path || !mod->resolved_path) {
    if (owns_embedded) free((void *)mod->embedded_code);
    free(mod->path);
    free(mod->cache_key);
    free(mod->resolved_path);
    free(mod);
    return NULL;
  }

  HASH_ADD_STR(st->modules, cache_key, mod);
  st->module_count++;

  return mod;
}

static void esm_forget_required_module(esm_module_t *mod) {
  if (vtype(mod->require_entry) == kTypeUndefined || mod->status != ESM_MODULE_LOADED) return;
  if (mod->format != MODULE_EVAL_FORMAT_CJS && mod->kind != ESM_MODULE_KIND_JSON) return;

  mod->namespace_obj = Ant_Value_Undefined;
  mod->default_export = Ant_Value_Undefined;
  mod->status = ESM_MODULE_UNLOADED;
  if (!mod->embedded_code) mod->format = MODULE_EVAL_FORMAT_UNKNOWN;
}

ant_value_t esm_import_required_module(ant_t *js, esm_module_t *mod) {
  if (vtype(mod->require_entry) == kTypeUndefined) return Ant_Value_Undefined;

  ant_value_t entry = esm_require_cache_lookup(js, mod->resolved_path, strlen(mod->resolved_path));
  if (is_err(entry)) return entry;

  if (entry != mod->require_entry) esm_forget_required_module(mod);
  mod->require_entry = Ant_Value_Undefined;
  return Ant_Value_Undefined;
}

static void esm_remove_module(ant_esm_state_t *state, esm_module_t *module) {
  HASH_DEL(state->modules, module);
  state->module_count--;
  free(module->path);
  free(module->cache_key);
  free(module->resolved_path);
  free(module->url_content);
  if (module->owns_embedded) free((void *)module->embedded_code);
  free(module);
}

void js_esm_cleanup_module_cache(ant_t *js) {
  ant_esm_state_t *st = js ? js->modules.state : NULL;
  if (st) {
    esm_module_t *current, *tmp;
    HASH_ITER(hh, st->modules, current, tmp) esm_remove_module(st, current);
    st->module_count = 0;
  }

  esm_loader_cache_cleanup(js);
}

static bool esm_module_reloadable(const esm_module_t *mod) {
  if (mod->embedded_code || strstr(mod->resolved_path, "/node_modules/")) return false;
  return mod->kind == ESM_MODULE_KIND_CODE
    || mod->kind == ESM_MODULE_KIND_JSON
    || mod->kind == ESM_MODULE_KIND_TEXT
    || mod->kind == ESM_MODULE_KIND_IMAGE;
}

void js_esm_invalidate_files(ant_t *js) {
  ant_esm_state_t *st = js->modules.state;
  if (!st) return;

  ant_value_t cache = esm_require_cache(js);
  esm_module_t *mod, *tmp;

  HASH_ITER(hh, st->modules, mod, tmp) {
    if (!esm_module_reloadable(mod)) continue;
    if (is_object_type(cache)) js_delete_prop(js, cache, mod->resolved_path, strlen(mod->resolved_path));
    esm_remove_module(st, mod);
  }

  if (Ant_Exception_Pending(js)) js_take_thrown(js, Ant_Value_Undefined);
  esm_loader_cache_cleanup(js);
}

ant_value_t esm_read_file(ant_t *js, const char *path, const char *kind, esm_file_data_t *out) {
  if (js->watch) ant_watch_track(js, path);
  
  FILE *fp = fopen(path, "rb");
  if (!fp) return js_mkerr(js, "Cannot open %s: %s", kind, path);

  if (fseek(fp, 0, SEEK_END) != 0) {
    fclose(fp);
    return js_mkerr(js, "Cannot seek %s: %s", kind, path);
  }
  long fsize = ftell(fp);
  if (fsize < 0 || (uintmax_t)fsize >= SIZE_MAX || fseek(fp, 0, SEEK_SET) != 0) {
    fclose(fp);
    return js_mkerr(js, "Cannot determine size of %s: %s", kind, path);
  }

  char *buf = (char *)malloc((size_t)fsize + 1);
  if (!buf) {
    fclose(fp);
    return js_mkerr(js, "OOM loading %s", kind);
  }

  size_t read = fread(buf, 1, (size_t)fsize, fp);
  bool failed = read != (size_t)fsize || ferror(fp);
  fclose(fp);
  if (failed) {
    free(buf);
    return js_mkerr(js, "Cannot read %s: %s", kind, path);
  }
  buf[fsize] = '\0';

  out->data = buf;
  out->size = (size_t)fsize;
  return Ant_Value_Undefined;
}

static ant_value_t esm_load_json(ant_t *js, const char *path) {
  esm_file_data_t file;
  ant_value_t err = esm_read_file(js, path, "JSON file", &file);
  if (is_err(err)) return err;

  ant_value_t json_str = js_mkstr_utf8(js, file.data, file.size);
  free(file.data);
  return json_parse_value(js, json_str);
}

static ant_value_t esm_load_text(ant_t *js, const char *path) {
  esm_file_data_t file;
  ant_value_t err = esm_read_file(js, path, "text file", &file);
  if (is_err(err)) return err;

  ant_value_t result = js_mkstr_utf8(js, file.data, file.size);
  free(file.data);
  return result;
}

static ant_value_t esm_image_value(ant_t *js, const unsigned char *content, size_t size, const char *path) {
  ant_value_t obj = Ant_Object_CreateBare(js);
  ant_value_t data_arr = Ant_Array_Create(js);

  for (size_t i = 0; i < size; i++) {
    js_arr_push(js, data_arr, Ant_Value_FromNumber((double)content[i]));
  }

  js_setprop(js, obj, js_mkstr(js, "data", 4), data_arr);
  js_setprop(js, obj, js_mkstr(js, "path", 4), js_mkstr(js, path, strlen(path)));
  js_setprop(js, obj, js_mkstr(js, "size", 4), Ant_Value_FromNumber((double)size));

  return obj;
}

static ant_value_t esm_load_image(ant_t *js, const char *path) {
  esm_file_data_t file;
  ant_value_t err = esm_read_file(js, path, "image file", &file);
  if (is_err(err)) return err;

  ant_value_t obj = esm_image_value(js, (const unsigned char *)file.data, file.size, path);
  free(file.data);
  return obj;
}

static ant_value_t esm_load_value_module(ant_t *js, esm_module_t *mod, ant_value_t require_module) {
  if (mod->kind == ESM_MODULE_KIND_JSON && !is_object_type(require_module) && !esm_is_file_url(mod->cache_key)) {
    ant_value_t entry = esm_require_cache_lookup(js, mod->resolved_path, strlen(mod->resolved_path));
    if (vtype(entry) != kTypeUndefined) return esm_require_cached_exports(js, entry);
  }
  if (!mod->embedded_code) {
    switch (mod->kind) {
      case ESM_MODULE_KIND_JSON: return esm_load_json(js, mod->resolved_path);
      case ESM_MODULE_KIND_TEXT: return esm_load_text(js, mod->resolved_path);
      default: return esm_load_image(js, mod->resolved_path);
    }
  }

  const char *src = (const char *)mod->embedded_code;
  size_t len = mod->embedded_code_len;

  switch (mod->kind) {
    case ESM_MODULE_KIND_JSON: return json_parse_value(js, js_mkstr(js, src, len));
    case ESM_MODULE_KIND_TEXT: return js_mkstr(js, src, len);
    default: return esm_image_value(js, (const unsigned char *)src, len, mod->resolved_path);
  }
}

static void esm_module_record_cleanup(ant_t *js, esm_module_record_t *record) {
  if (!record || !record->has_mark) return;
  parse_arena_rewind(js, record->mark);
  record->has_mark = false;
  record->program = NULL;
}

static sv_func_t *esm_compile_parsed_record(
  ant_t *js, esm_module_record_t *record, ant_module_t *eval_ctx, const char *filename,
  const char *source, size_t source_len
) {
  const char *prev_filename = js->filename;
  js_set_filename(js, filename);
  js_module_eval_ctx_push(js, eval_ctx);
  
  sv_func_t *func = js_compile_parsed_bytecode(
    js, record->program, source,
    source_len, SV_COMPILE_MODULE, 0, Ant_Value_Undefined
  );
  
  js_module_eval_ctx_pop(js, eval_ctx);
  esm_module_record_cleanup(js, record);
  js_set_filename(js, prev_filename);
  
  return func;
}

static ant_value_t esm_import_not_found_error(ant_t *js, const char *specifier, const char *base_path);
static ant_value_t esm_module_not_found_error(ant_t *js, const char *specifier);
static ant_value_t esm_require_async_module_error(ant_t *js);

static ant_value_t esm_compile_error(ant_t *js) {
  if (Ant_Exception_Pending(js)) return Ant_Exception_Current(js);
  return js_mkerr_typed(js, JS_ERR_INTERNAL | JS_ERR_NO_STACK, "Unexpected compile error");
}

static ant_value_t esm_evaluation_promise(ant_value_t ns) {
  if (!is_object_type(ns)) return Ant_Value_Undefined;
  ant_value_t promise = js_get_slot(ns, SLOT_MODULE_EVALUATION);
  return vtype(promise) == kTypePromise ? promise : Ant_Value_Undefined;
}

static js_promise_settlement_t esm_evaluation_settlement(ant_t *js, ant_value_t ns, ant_value_t *value) {
  ant_value_t promise = esm_evaluation_promise(ns);
  if (vtype(promise) != kTypePromise) return JS_PROMISE_FULFILLED;
  return js_promise_get_settlement(js, promise, value);
}

static bool esm_evaluation_pending(ant_t *js, ant_value_t ns) {
  ant_value_t value;
  return esm_evaluation_settlement(js, ns, &value) == JS_PROMISE_PENDING;
}

bool js_esm_entry_pending(ant_t *js) {
  return esm_evaluation_pending(js, js->modules.entry);
}

static void esm_set_evaluation_promise(ant_t *js, ant_value_t ns, ant_value_t promise) {
  ant_esm_state_t *state = esm_state(js);
  if (state) state->evaluation_count++;
  js_set_slot_wb(js, ns, SLOT_MODULE_EVALUATION, promise);
  js_mark_promise_handled(js, promise);
}

static ant_value_t esm_record_evaluation_failure(ant_t *js, ant_value_t ns, ant_value_t error) {
  GC_ROOT_SCOPE(mark, js);
  ant_value_t reason = js_take_thrown(js, error);
  GC_ROOT_PIN(js, reason);
  
  ant_value_t promise = js_mkpromise(js);
  GC_ROOT_PIN(js, promise);
  esm_set_evaluation_promise(js, ns, promise);
  js_reject_promise(js, promise, reason);
  
  return js_throw(js, reason);
}

static ant_value_t esm_handle_module_promise(ant_t *js, ant_value_t ns, ant_value_t result) {
  if (vtype(result) != kTypePromise) return result;

  ant_esm_state_t *state = js->modules.state;
  if (state && state->dynamic_import_depth > 0) esm_set_evaluation_promise(js, ns, result);
  else {
    js_set_slot_wb(js, ns, SLOT_MODULE_EVALUATION, result);
    js_run_event_loop(js);
  }
  
  return result;
}

static ant_value_t esm_execute_module_function(ant_t *js, ant_module_t *eval_ctx, sv_func_t *func) {
  const char *prev_filename = js->filename;
  js_set_filename(js, js_module_ctx_filename(eval_ctx->module_ctx));
  js_module_eval_ctx_push(js, eval_ctx);

  ant_async_scope_t async_scope;
  Ant_AsyncContext_Enter(js, &async_scope, Ant_Value_Undefined);

  ant_value_t result = js_execute_compiled_module(js, func);
  Ant_AsyncContext_Leave(js, &async_scope);
  result = esm_handle_module_promise(js, eval_ctx->module_ns, result);

  js_module_eval_ctx_pop(js, eval_ctx);
  js_set_filename(js, prev_filename);
  
  return result;
}

static ant_value_t esm_parse_module_record(
  ant_t *js,
  const char *resolved_path,
  const char *js_code,
  size_t js_len,
  ant_module_format_t *format,
  esm_module_record_t *out
) {
  *out = (esm_module_record_t){0};

  if (*format == MODULE_EVAL_FORMAT_CJS) {
    out->fallback_cjs = true;
    return Ant_Value_Undefined;
  }

  out->mark = parse_arena_mark(js);
  out->has_mark = true;

  GC_ROOT_SAVE(exception_mark, js);
  ant_value_t saved_exception = Ant_Exception_Peek(js);
  GC_ROOT_PIN(js, saved_exception);

  sv_parse_goal_t goal = *format == MODULE_EVAL_FORMAT_ESM ? SV_PARSE_MODULE : SV_PARSE_DETECT;
  sv_ast_t *program = sv_parse(js, js_code, (ant_offset_t)js_len, goal, false);
  GC_ROOT_RESTORE(js, exception_mark);

  if (!program) {
    if (*format == MODULE_EVAL_FORMAT_UNKNOWN) {
      Ant_Exception_Set(js, saved_exception);
      *format = MODULE_EVAL_FORMAT_CJS;
      out->fallback_cjs = true;
      esm_module_record_cleanup(js, out);
      return Ant_Value_Undefined;
    }

    ant_value_t err = Ant_Exception_Pending(js)
      ? Ant_Exception_Current(js) : js_mkerr_typed(
      js, JS_ERR_INTERNAL | JS_ERR_NO_STACK,
      "Unexpected parse error in module: %s",
      resolved_path
    );

    esm_module_record_cleanup(js, out);
    return err;
  }

  if (*format == MODULE_EVAL_FORMAT_UNKNOWN) {
    if (program->flags & FN_MODULE_SYNTAX) *format = MODULE_EVAL_FORMAT_ESM;
    else {
      *format = MODULE_EVAL_FORMAT_CJS;
      out->fallback_cjs = true;
      esm_module_record_cleanup(js, out);
      return Ant_Value_Undefined;
    }
  }

  out->program = program;
  out->is_esm = *format == MODULE_EVAL_FORMAT_ESM;
  return Ant_Value_Undefined;
}

static bool esm_static_dependency_specifier(sv_ast_t *stmt, sv_ast_t **out_spec) {
  if (out_spec) *out_spec = NULL;
  if (!stmt) return false;

  if (stmt->type == N_IMPORT_DECL) {
    if (out_spec) *out_spec = ast_right(stmt);
    return true;
  }

  if (stmt->type == N_EXPORT && (stmt->flags & EX_FROM)) {
    if (out_spec) *out_spec = ast_right(stmt);
    return true;
  }

  return false;
}

esm_builtin_t esm_find_builtin(ant_t *js, const char *specifier, size_t spec_len) {
  bool path_like = spec_len > 0 && (specifier[0] == '.' || specifier[0] == '/');

  const ant_builtin_bundle_alias_t *alias = path_like ? NULL : esm_lookup_builtin_alias(specifier, spec_len);
  if (alias) return (esm_builtin_t){ .alias = alias, .kind = alias->kind };

  ant_builtin_name_kind_t kind;
  const ant_library_entry_t *library = path_like ? NULL : ant_library_find(specifier, spec_len, &kind);
  if (library) return (esm_builtin_t){ .library = library, .kind = kind };

  const ant_host_module_t *host = js ? ant_host_module_find(js, specifier, spec_len) : NULL;
  if (!host) return (esm_builtin_t){ .kind = ANT_BUILTIN_NAME_NONE };
  if (host->source) return (esm_builtin_t){ .host = host, .kind = ANT_BUILTIN_NAME_ANT };

  return (esm_builtin_t){ .library = &host->entry, .kind = ANT_BUILTIN_NAME_ANT };
}

static bool esm_builtin_is_node(esm_builtin_t builtin) {
  return builtin.kind == ANT_BUILTIN_NAME_NODE || builtin.kind == ANT_BUILTIN_NAME_BARE;
}

static ant_value_t esm_load_builtin(ant_t *js, const char *specifier, esm_builtin_t builtin) {
  if (builtin.library) return ant_library_namespace(js, builtin.library);

  if (builtin.host) return esm_get_or_load_ex(
    js, specifier,
    builtin.host->entry.name,
    builtin.host->entry.name,
    MODULE_EVAL_FORMAT_ESM,
    builtin.host->source,
    builtin.host->source_len,
    false, ESM_MODULE_KIND_NONE
  );

  const ant_builtin_bundle_module_t *module = esm_lookup_builtin_module(builtin.alias->module_id);
  if (!module) return js_mkerr(js, "Invalid builtin module id");

  const char *key = builtin.alias->source_name;
  esm_module_t *mod = esm_find_module(js, key);

  if (!mod) {
    mod = esm_create_module(
      js, specifier, key, key, module->format,
      module->code, module->code_len, false, ESM_MODULE_KIND_NONE
    );
    if (!mod) return js_mkerr(js, "Cannot create module");
    mod->builtin = true;
  }

  return esm_load_module(js, mod, Ant_Value_Undefined);
}

bool esm_module_is_builtin(ant_t *js, const char *module_key) {
  esm_module_t *mod = module_key ? esm_find_module(js, module_key) : NULL;
  return mod && mod->builtin;
}

bool esm_require_builtin_cacheable(ant_t *js) {
  return !js->modules.sealed && !esm_hooks_present(js) && !esm_web_compat(js);
}

typedef enum {
  ESM_TARGET_MISSING,
  ESM_TARGET_BUILTIN,
  ESM_TARGET_MODULE,
  ESM_TARGET_NAMESPACE,
} esm_target_kind_t;

typedef struct {
  esm_target_kind_t kind;
  esm_builtin_t builtin;
  ant_value_t ns;
  char *specifier;
  char *path;
  char *url;
} esm_target_t;

static void esm_target_free(esm_target_t *target) {
  free(target->specifier);
  free(target->path);
  free(target->url);
  *target = (esm_target_t){0};
}

static void esm_target_set_builtin(esm_target_t *target, esm_builtin_t builtin) {
  target->builtin = builtin;
  target->kind = builtin.kind != ANT_BUILTIN_NAME_NONE ? ESM_TARGET_BUILTIN : ESM_TARGET_MISSING;
}

static bool esm_builtin_is_host(esm_builtin_t builtin) {
  return builtin.host || (builtin.library && builtin.library->host);
}

static const char *esm_referrer_path(ant_t *js, const char *base_path) {
  if (base_path && base_path[0]) return base_path;
  const char *active = js->modules.sealed ? js_module_ctx_filename(js_module_eval_active_ctx(js)) : NULL;
  return active ? active : esm_default_base_path(js);
}

static int esm_referrer_trust(ant_t *js, const char *base_path) {
  if (!js->modules.sealed) return 0;
  return esm_module_is_builtin(js, esm_referrer_path(js, base_path)) ? ESM_LOCATE_TRUSTED : 0;
}

static void esm_locate_specifier(ant_t *js, esm_target_t *target, const char *base_path) {
  char *file_url_path = esm_file_url_to_path(js, target->specifier);
  if (file_url_path) {
    target->url = target->specifier;
    target->specifier = file_url_path;
  }
  target->specifier = esm_browser_remap_specifier(js, target->specifier, base_path);
}

static const char *esm_materialized_path(ant_t *js, const char *path) {
  const ant_bundle_t *vfs = js->modules.state ? js->modules.state->bundle : NULL;
  const char *materialized = vfs ? ant_bundle_materialized_path(vfs, path) : NULL;
  return materialized ? materialized : path;
}

char *esm_module_url(ant_t *js, const char *path, const char *suffix) {
  if (suffix[0] == '?' && (!suffix[1] || suffix[1] == '#')) suffix++;
  if (suffix[0] == '#' && !suffix[1]) suffix++;
  if (!suffix[0] || esm_is_url(path)) return NULL;

  char *base = esm_path_to_file_url(esm_materialized_path(js, path));
  if (!base) return NULL;

  size_t length = strlen(base);
  char *url = realloc(base, length + strlen(suffix) * 3 + 1);
  if (!url) {
    free(base);
    return NULL;
  }

  char *end = url + length;
  for (; *suffix && (suffix[0] != '#' || suffix[1]); suffix++) {
    unsigned char ch = (unsigned char)*suffix;
    if (ch <= 0x20 || ch >= 0x7F || strchr("\"<>", ch)) end += snprintf(end, 4, "%%%02X", ch);
    else *end++ = (char)ch;
  }
  
  *end = '\0';
  return url;
}

static char *esm_decode_specifier(const char *name, const char *base_path) {
  size_t length = strcspn(name, "?#"), decoded_length = 0;
  if (!name[length] && !memchr(name, '%', length)) return NULL;
  if (name[0] == '#' || esm_is_url(name) || esm_is_data_url(name) || esm_is_url(base_path)) return NULL;
  if (esm_has_encoded_separator(name, length)) return NULL;

  char *decoded = esm_percent_decode(name, length, &decoded_length);
  if (decoded && decoded_length && strlen(decoded) == decoded_length) return decoded;
  free(decoded);
  return NULL;
}

char *esm_resolve_import(ant_t *js, const char *specifier, const char *base_path, char **url) {
  char *decoded = esm_decode_specifier(specifier, base_path);
  defer free(decoded);
  
  char *path = decoded ? esm_resolve(js, decoded, base_path, esm_resolve_path) : NULL;
  if (path && url) *url = esm_module_url(js, path, specifier + strcspn(specifier, "?#"));
  
  if (!path) path = esm_resolve(js, specifier, base_path, esm_resolve_path);
  return path || !decoded ? path : esm_resolve(js, decoded, base_path, esm_resolve_path);
}

static char *esm_missing_target_path(ant_t *js, const char *specifier, const char *base_path) {
  bool absolute = esm_path_is_absolute(specifier);
  const char *slash = absolute ? NULL : esm_path_last_sep_const(base_path);
  size_t len = slash ? (size_t)(slash - base_path) : 0;
  
  char cwd[PATH_MAX];
  if (!absolute && !js->modules.sealed && !esm_path_is_absolute(base_path)) {
    base_path = getcwd(cwd, sizeof(cwd));
    if (!base_path) return NULL;
    len = base_path[1] ? strlen(base_path) : 0;
  }
  
  char *path = malloc(len + strlen(specifier) + 2);
  if (!path) return NULL;
  
  bool folder = false;
  memcpy(path, base_path, len);
  
  for (const char *part = specifier; *part;) {
    const char *end = strchr(part, '/');
    size_t part_len = end ? (size_t)(end - part) : strlen(part);
    folder = end || (part_len <= 2 && part[0] == '.' && part[part_len - 1] == '.');
    
    if (part_len == 2 && part[0] == '.' && part[1] == '.') {
      while (len > 0 && !esm_is_path_sep(path[len - 1])) len--;
      if (len > 0) len--;
    } else if (part_len > 0 && !(part_len == 1 && part[0] == '.')) {
      if (!absolute || part != specifier) path[len++] = '/';
      memcpy(path + len, part, part_len);
      len += part_len;
    }
    part = end ? end + 1 : part + part_len;
  }
  
  if (folder) path[len++] = '/';
  path[len] = '\0';
  return path;
}

static char *esm_missing_path(ant_t *js, const char *specifier, const char *base_path) {
  const char *known = esm_failure(js)->missing_path;
  if (known) return strdup(known);
  return esm_path_is_absolute(specifier) || esm_is_relative_specifier(specifier)
    ? esm_missing_target_path(js, specifier, base_path) : NULL;
}

static char *esm_locate_import(ant_t *js, esm_target_t *target, const char *base_path) {
  char *name = target->specifier, *file_url = target->url;
  target->url = NULL;
  
  if (file_url) {
    char *path = esm_resolve(js, name, base_path, esm_resolve_path);
    target->url = path ? esm_module_url(js, path, file_url + strcspn(file_url, "?#")) : file_url;
    if (path) free(file_url);
    return path;
  }

  char *path = esm_resolve_import(js, name, base_path, &target->url);
  char *decoded = path ? NULL : esm_decode_specifier(name, base_path);
  if (!decoded) return path;
  
  char *missing = esm_failure(js)->code ? NULL : esm_missing_path(js, decoded, base_path);
  if (missing) target->url = esm_module_url(js, missing, name + strcspn(name, "?#"));
  
  free(missing);
  free(name);
  target->specifier = decoded;
  return NULL;
}

static void esm_locate_file(ant_t *js, esm_target_t *target, const char *base_path, int flags) {
  char *path = (flags & ESM_LOCATE_REQUIRE)
    ? esm_resolve(js, target->specifier, base_path, esm_resolve_path_require)
    : esm_locate_import(js, target, base_path);

  if (!path || !esm_has_builtin_scheme(path)) {
    target->path = path;
    target->kind = path ? ESM_TARGET_MODULE : ESM_TARGET_MISSING;
    return;
  }

  free(target->specifier);
  target->specifier = path;
  esm_target_set_builtin(target, esm_find_builtin(js, path, strlen(path)));
}

static ant_value_t esm_locate(
  ant_t *js, const char *specifier, size_t spec_len,
  const char *base_path, int flags, esm_target_t *target
) {
  *target = (esm_target_t){ .specifier = strndup(specifier, spec_len) };
  if (!target->specifier) return js_mkerr(js, "oom");

  bool sealed = js->modules.sealed;
  if (!sealed) esm_locate_specifier(js, target, base_path);

  if (!(flags & ESM_LOCATE_NOT_BUILTIN)) {
    esm_builtin_t builtin = esm_find_builtin(js, target->specifier, strlen(target->specifier));
    if (!sealed || (flags & ESM_LOCATE_TRUSTED) || esm_builtin_is_host(builtin)) esm_target_set_builtin(target, builtin);
    if (target->kind == ESM_TARGET_BUILTIN) return Ant_Value_Undefined;
  }

  base_path = esm_referrer_path(js, base_path);
  if (!sealed) {
    esm_locate_file(js, target, base_path, flags);
    return Ant_Value_Undefined;
  }

  esm_forget_failure(js);
  ant_value_t hosted = esm_hosted_resolve(js, target->specifier, base_path, &target->path);
  if (is_err(hosted)) {
    esm_target_free(target);
    return hosted;
  }

  if (target->path) target->kind = ESM_TARGET_MODULE;
  else if (is_object_type(hosted)) {
    target->kind = ESM_TARGET_NAMESPACE;
    target->ns = hosted;
  }

  return Ant_Value_Undefined;
}

static ant_value_t esm_load_target(ant_t *js, const esm_target_t *target) {
  if (target->kind == ESM_TARGET_NAMESPACE) return target->ns;
  if (target->kind == ESM_TARGET_BUILTIN) return esm_load_builtin(js, target->specifier, target->builtin);
  
  return esm_get_or_load_ex(
    js, target->specifier, target->path, target->url ? target->url : target->path,
    MODULE_EVAL_FORMAT_UNKNOWN, NULL, 0, false, ESM_MODULE_KIND_NONE
  );
}

ant_value_t esm_require_load_builtin(ant_t *js, const char *specifier, esm_builtin_t builtin) {
  return esm_load_builtin(js, specifier, builtin);
}

bool js_esm_is_node_builtin(const char *specifier, size_t spec_len) {
  return esm_builtin_is_node(esm_find_builtin(NULL, specifier, spec_len));
}

ant_value_t js_esm_load_node_builtin(ant_t *js, const char *specifier, size_t spec_len, bool *found) {
  esm_builtin_t builtin = esm_find_builtin(js, specifier, spec_len);
  
  *found = esm_builtin_is_node(builtin);
  if (!*found) return Ant_Value_Undefined;
  
  return builtin.library
    ? ant_library_load(js, builtin.library)
    : esm_load_builtin(js, specifier, builtin);
}

static ant_value_t esm_load_static_dependency(ant_t *js, esm_module_t *parent, sv_ast_t *spec) {
  if (!spec || spec->type != N_STRING || !ast_str(spec)) return Ant_Value_Undefined;

  if (esm_hooks_present(js)) {
    bool handled = false;
    ant_value_t ns = esm_import_via_hooks(js, ast_str(spec), ast_len(spec), parent->resolved_path, Ant_Value_Undefined, false, &handled);
    if (handled) return ns;
  }

  esm_target_t target;
  ant_value_t result = esm_locate(
    js, ast_str(spec), ast_len(spec), parent->resolved_path,
    parent->builtin ? ESM_LOCATE_TRUSTED : 0, &target
  );
  if (is_err(result)) return result;

  result = target.kind == ESM_TARGET_MISSING
    ? esm_import_not_found_error(js, target.specifier, parent->resolved_path)
    : esm_load_target(js, &target);

  esm_target_free(&target);
  return result;
}

typedef struct {
  ant_value_t *promises;
  ant_value_t settled;
  int count;
  int cap;
} esm_pending_evaluations_t;

static bool esm_pending_evaluations_add(esm_pending_evaluations_t *pending, ant_value_t promise) {
  for (int i = 0; i < pending->count; i++)
    if (pending->promises[i] == promise) return true;
  
  if (pending->count >= pending->cap) {
    int cap = pending->cap ? pending->cap * 2 : 4;
    ant_value_t *grown = realloc(pending->promises, (size_t)cap * sizeof(*grown));
    if (!grown) return false;
    pending->promises = grown;
    pending->cap = cap;
  }
  
  pending->promises[pending->count++] = promise;
  return true;
}

__attribute__((noinline, cold)) 
static void esm_prepare_registry_dependencies(ant_t *js, esm_module_t *mod, sv_ast_t *program, int first) {
  if (esm_hooks_present(js)) return;

  const char **specifiers = NULL;
  size_t count = 0;

  for (int i = first; i < ast_argc(program); i++) {
    sv_ast_t *spec = NULL;
    if (!esm_static_dependency_specifier(ast_arg(program, i), &spec)) continue;
    if (!spec || spec->type != N_STRING || !esm_registry_specifier(ast_str(spec))) continue;

    if (!specifiers) specifiers = calloc((size_t)ast_argc(program), sizeof(*specifiers));
    if (!specifiers) return;
    specifiers[count++] = ast_str(spec);
  }

  if (count > 1) esm_registry_prepare(js, specifiers, count, mod->resolved_path);
  free(specifiers);
}

static ant_value_t esm_instantiate_static_dependencies(
  ant_t *js, esm_module_t *mod, sv_ast_t *program, ant_value_t ns, esm_pending_evaluations_t *pending
) {
  if (!program || program->type != N_PROGRAM) return Ant_Value_Undefined;

  esm_predeclare_exports(js, program, ns);
  bool prepared = false;

  for (int i = 0; i < ast_argc(program); i++) {
    sv_ast_t *spec = NULL;
    if (!esm_static_dependency_specifier(ast_arg(program, i), &spec)) continue;

    if (!prepared && spec && spec->type == N_STRING && esm_registry_specifier(ast_str(spec))) {
      esm_prepare_registry_dependencies(js, mod, program, i);
      prepared = true;
    }

    ant_value_t dep = esm_load_static_dependency(js, mod, spec);
    if (is_err(dep)) return dep;
    
    ant_value_t evaluation = esm_evaluation_promise(dep);
    if (vtype(evaluation) != kTypePromise) continue;
    if (!esm_evaluation_pending(js, dep)) pending->settled = evaluation;
    else if (!esm_pending_evaluations_add(pending, evaluation)) return js_mkerr(js, "oom");
  }

  return Ant_Value_Undefined;
}

enum {
  ESM_DEFERRED_PROMISE,
  ESM_DEFERRED_CODE,
  ESM_DEFERRED_CONTEXT,
  ESM_DEFERRED_NAMESPACE,
  ESM_DEFERRED_KEY,
  ESM_DEFERRED_FIELD_COUNT,
};

static esm_module_t *esm_deferred_module(ant_t *js, ant_value_t fields) {
  ant_esm_state_t *state = js->modules.state;
  if (!state) return NULL;
  
  size_t key_len = 0;
  const char *key = js_getstr(js, js_arr_get(js, fields, ESM_DEFERRED_KEY), &key_len);
  esm_module_t *mod = NULL;
  if (key) HASH_FIND(hh, state->modules, key, key_len, mod);
  
  return mod && mod->namespace_obj == js_arr_get(js, fields, ESM_DEFERRED_NAMESPACE) ? mod : NULL;
}

static bool esm_deferred_claim(ant_value_t job, bool all_dependencies) {
  ant_value_t waits = js_get_slot(job, SLOT_AUX);
  if (vtype(waits) != kTypeNumber) return false;
  
  int remaining = (int)Ant_Value_AsNumberUnchecked(waits) - 1;
  bool claimed = !all_dependencies || remaining == 0;
  js_set_slot(job, SLOT_AUX, claimed ? Ant_Value_Undefined : Ant_Value_FromNumber(remaining));
  
  return claimed;
}

static void esm_deferred_settle(ant_t *js, ant_value_t fields, ant_value_t result) {
  ant_value_t promise = js_arr_get(js, fields, ESM_DEFERRED_PROMISE);
  esm_module_t *mod = esm_deferred_module(js, fields);
  
  if (is_err(result)) {
    if (mod) mod->status = ESM_MODULE_UNLOADED;
    js_reject_promise(js, promise, js_take_thrown(js, result));
    return;
  }
  
  if (mod) esm_complete_namespace_module(js, mod, mod->namespace_obj);
  js_resolve_promise(js, promise, vtype(result) == kTypePromise ? result : Ant_Value_Undefined);
}

static ant_value_t esm_deferred_dependency_ready(ant_params_t) {
  ant_value_t job = js_get_slot(call_func, SLOT_DATA);
  if (!esm_deferred_claim(job, true)) return Ant_Value_Undefined;
  
  ant_value_t fields = js_get_slot(job, SLOT_DATA);
  ant_value_t ns = js_arr_get(js, fields, ESM_DEFERRED_NAMESPACE);
  
  ant_module_t eval_ctx = {
    .module_ns = ns,
    .module_ctx = js_arr_get(js, fields, ESM_DEFERRED_CONTEXT),
    .prev_import_meta_prop = Ant_Value_Undefined,
    .format = MODULE_EVAL_FORMAT_ESM,
    .prev = NULL,
  };
  
  ant_esm_state_t *state = js->modules.state;
  sv_func_t *func = (sv_func_t *)vptr(js_arr_get(js, fields, ESM_DEFERRED_CODE));
  
  state->dynamic_import_depth++;
  ant_value_t result = esm_execute_module_function(js, &eval_ctx, func);
  state->dynamic_import_depth--;
  
  esm_deferred_settle(js, fields, result);
  return Ant_Value_Undefined;
}

static ant_value_t esm_deferred_dependency_failed(ant_params_t) {
  ant_value_t job = js_get_slot(call_func, SLOT_DATA);
  if (!esm_deferred_claim(job, false)) return Ant_Value_Undefined;
  
  esm_deferred_settle(js, js_get_slot(job, SLOT_DATA), js_throw(js, nargs > 0 ? args[0] : Ant_Value_Undefined));
  return Ant_Value_Undefined;
}

static ant_value_t esm_defer_evaluation(
  ant_t *js, esm_module_t *mod, sv_func_t *func, ant_value_t module_ctx,
  const esm_pending_evaluations_t *pending
) {
  GC_ROOT_SCOPE(mark, js);
  
  ant_value_t promise = js_mkpromise(js);
  GC_ROOT_PIN(js, promise);
  ant_value_t key = js_mkstr(js, mod->cache_key, strlen(mod->cache_key));
  GC_ROOT_PIN(js, key);
  
  ant_value_t values[ESM_DEFERRED_FIELD_COUNT] = {
    [ESM_DEFERRED_PROMISE] = promise,
    [ESM_DEFERRED_CODE] = mkref(kTypeFunctionInfo, func),
    [ESM_DEFERRED_CONTEXT] = module_ctx,
    [ESM_DEFERRED_NAMESPACE] = mod->namespace_obj,
    [ESM_DEFERRED_KEY] = key,
  };
  
  ant_value_t fields = js_mkarr_dense_literal(js, values, ESM_DEFERRED_FIELD_COUNT);
  GC_ROOT_PIN(js, fields);
  ant_value_t job = Ant_Object_CreateBare(js);
  GC_ROOT_PIN(js, job);
  
  js_set_slot_wb(js, job, SLOT_DATA, fields);
  js_set_slot(job, SLOT_AUX, Ant_Value_FromNumber(pending->count));
  esm_set_evaluation_promise(js, mod->namespace_obj, promise);
  
  ant_value_t ready = js_make_data_cfunc(js, job, esm_deferred_dependency_ready);
  GC_ROOT_PIN(js, ready);
  ant_value_t failed = js_make_data_cfunc(js, job, esm_deferred_dependency_failed);
  GC_ROOT_PIN(js, failed);
  
  for (int i = 0; i < pending->count; i++)
    Ant_Promise_Observe(js, pending->promises[i], ready, failed);
  
  return mod->namespace_obj;
}

static ant_value_t esm_evaluate_esm_record(
  ant_t *js, esm_module_t *mod, esm_module_record_t *record,
  ant_module_t *eval_ctx, char *source, size_t source_len, bool *deferred
) {
  esm_pending_evaluations_t pending = {0};
  ant_value_t loaded = esm_instantiate_static_dependencies(js, mod, record->program, eval_ctx->module_ns, &pending);
  
  if (is_err(loaded)) {
    esm_module_record_cleanup(js, record);
    free(pending.promises);
    free(source);
    return loaded;
  }
  
  sv_func_t *func = esm_compile_parsed_record(js, record, eval_ctx, mod->resolved_path, source, source_len);
  free(source);
  
  ant_value_t result = Ant_Value_Undefined;
  *deferred = func && pending.count > 0;
  
  ant_esm_state_t *state = js->modules.state;
  bool required = state && state->require_depth > 0;
  bool async_graph = func && (func->is_tla || pending.count > 0 || vtype(pending.settled) == kTypePromise);
  
  if (!func) result = esm_compile_error(js);
  else if (required && async_graph) {
    *deferred = false;
    state->require_async = true;
    result = esm_require_async_module_error(js);
  } else if (*deferred) result = esm_defer_evaluation(js, mod, func, eval_ctx->module_ctx, &pending);
  else {
    result = esm_execute_module_function(js, eval_ctx, func);
    bool inherits = !is_err(result) && vtype(result) != kTypePromise && vtype(pending.settled) == kTypePromise;
    if (inherits && vtype(esm_evaluation_promise(mod->namespace_obj)) != kTypePromise)
      js_set_slot_wb(js, mod->namespace_obj, SLOT_MODULE_EVALUATION, pending.settled);
  }
  
  free(pending.promises);
  return result;
}

static ant_value_t esm_load_module(ant_t *js, esm_module_t *mod, ant_value_t require_module) {
  ant_value_t failure = Ant_Value_Undefined;
  if (esm_evaluation_settlement(js, mod->namespace_obj, &failure) == JS_PROMISE_REJECTED) return js_throw(js, failure);
  if (mod->status != ESM_MODULE_UNLOADED) return mod->namespace_obj;

  mod->status = ESM_MODULE_LOADING;

  if (js->modules.sealed && !mod->embedded_code) {
    ant_value_t hosted = esm_hosted_load(js, mod);
    if (vtype(hosted) != kTypeUndefined) return hosted;
  }

  switch (mod->kind) {
    case ESM_MODULE_KIND_JSON:
    case ESM_MODULE_KIND_TEXT:
    case ESM_MODULE_KIND_IMAGE:
      return esm_complete_value_module(js, mod, esm_load_value_module(js, mod, require_module), require_module);
    case ESM_MODULE_KIND_NATIVE: {
      ant_value_t ns = esm_make_namespace_object(js);
      mod->namespace_obj = ns;
      
      ant_value_t module_ctx = js_create_module_context(js, mod->resolved_path, false);
      if (is_err(module_ctx)) {
        mod->status = ESM_MODULE_UNLOADED;
        return module_ctx;
      }
      
      js_module_ctx_link_namespace(js, module_ctx, ns);
      ant_value_t native_exports = napi_load_native_module(js, mod->resolved_path, ns, require_module);
      
      if (is_err(native_exports)) {
        mod->status = ESM_MODULE_UNLOADED;
        return native_exports;
      }
      
      return esm_complete_namespace_module(js, mod, ns);
    }
    case ESM_MODULE_KIND_ASSET:
      mod->status = ESM_MODULE_UNLOADED;
      return js_mkerr(js, "Bundle asset is not a module: %s", mod->resolved_path);
    case ESM_MODULE_KIND_NONE:
    case ESM_MODULE_KIND_CODE:
    case ESM_MODULE_KIND_URL: break;
  }

  char *content = NULL;
  size_t size = 0;

  if (mod->embedded_code) {
    content = (char *)malloc(mod->embedded_code_len + 1);
    if (!content) {
      mod->status = ESM_MODULE_UNLOADED;
      return js_mkerr(js, "OOM loading bundled module");
    }
    memcpy(content, mod->embedded_code, mod->embedded_code_len);
    size = mod->embedded_code_len;
  } else if (mod->kind == ESM_MODULE_KIND_URL && esm_is_data_url(mod->resolved_path)) {
    content = esm_parse_data_url(mod->resolved_path, &size);
    if (!content) {
      mod->status = ESM_MODULE_UNLOADED;
      return js_mkerr(js, "Cannot parse data URL module");
    }
  } else if (mod->kind == ESM_MODULE_KIND_URL) {
    if (mod->url_content) {
      content = strdup(mod->url_content);
      size = mod->url_content_len;
    } else {
      char *error = NULL;
      content = esm_fetch_url(js, mod->resolved_path, &size, &error);
      if (!content) {
        mod->status = ESM_MODULE_UNLOADED;
        ant_value_t err = js_mkerr(js, "Cannot fetch module %s: %s", mod->resolved_path, error ? error : "unknown error");
        if (error) free(error);
        return err;
      }
      mod->url_content = strdup(content);
      mod->url_content_len = size;
    }
  } else {
    esm_file_data_t file;
    ant_value_t err = esm_read_file(js, mod->resolved_path, "module", &file);
    if (is_err(err)) {
      mod->status = ESM_MODULE_UNLOADED;
      return err;
    }
    content = file.data;
    size = file.size;
  }
  content[size] = '\0';

  size_t valid = utf8_valid_prefix(content, size, NULL);
  if (valid < size) {
    size_t clean_len = 0;
    char *clean = utf8_replace_invalid(content, size, valid, &clean_len);
    
    if (!clean) {
      free(content);
      mod->status = ESM_MODULE_UNLOADED;
      return js_mkerr(js, "OOM loading module");
    }
    
    free(content);
    content = clean;
    size = clean_len;
  }

  size_t js_len = size;
  const char *strip_detail = NULL;

  if (!mod->embedded_code || mod->owns_embedded) {
  int strip_result = strip_typescript_inplace(
    &content, size, mod->resolved_path, 
    &js_len, &strip_detail
  );

  if (strip_result < 0) {
    ant_value_t err = js_mkerr(
      js, "TypeScript error: strip failed (%d): %s",
      strip_result, strip_detail
    );
    
    free(content);
    mod->status = ESM_MODULE_UNLOADED;
    
    return err;
  }}
  
  char *js_code = content;
  ant_value_t parse_res = mod->format == MODULE_EVAL_FORMAT_UNKNOWN
    ? esm_module_format_checked(js, mod->resolved_path, &mod->format) : Ant_Value_Undefined;

  esm_module_record_t record;
  if (!is_err(parse_res)) parse_res = esm_parse_module_record(
    js, mod->resolved_path, js_code, js_len,
    &mod->format, &record
  );
  if (is_err(parse_res)) {
    free(content);
    mod->status = ESM_MODULE_UNLOADED;
    return parse_res;
  }

  ant_value_t ns = esm_make_namespace_object(js);
  mod->namespace_obj = ns;

  const char *prev_filename = js->filename;
  ant_module_t eval_ctx;
  
  ant_value_t prep_res = esm_prepare_eval_ctx(
    js, mod->resolved_path, ns, mod->format,
    !esm_is_file_url(mod->cache_key) && esm_is_main_path(js, mod->resolved_path), 
    prev_filename, &eval_ctx
  );
  
  if (is_err(prep_res)) {
    esm_module_record_cleanup(js, &record);
    free(content);
    mod->status = ESM_MODULE_UNLOADED;
    return prep_res;
  }

  if (esm_is_file_url(mod->cache_key)) js_module_ctx_set_url(js, eval_ctx.module_ctx, mod->cache_key);
  bool deferred = false;
  bool is_esm = record.is_esm;
  ant_value_t result = Ant_Value_Undefined;
  
  if (is_esm) result = esm_evaluate_esm_record(js, mod, &record, &eval_ctx, content, js_len, &deferred);
  else {
    esm_module_record_cleanup(js, &record);
    js_set_filename(js, mod->resolved_path);
    js_module_eval_ctx_push(js, &eval_ctx);

    result = esm_eval_module_with_format(
      js, mod->resolved_path, js_code,
      js_len, ns, &mod->format, require_module
    );

    free(content);
    result = esm_handle_module_promise(js, ns, result);
    js_module_eval_ctx_pop(js, &eval_ctx);
    js_set_filename(js, prev_filename);
  }

  if (is_err(result)) {
    mod->status = ESM_MODULE_UNLOADED;
    ant_esm_state_t *state = js->modules.state;
    if (state && state->require_async) return result;
    bool remembered = is_esm || vtype(require_module) == kTypeUndefined;
    return remembered ? esm_record_evaluation_failure(js, ns, result) : result;
  }
  
  return deferred ? ns : esm_complete_namespace_module(js, mod, ns);
}

ant_value_t esm_get_or_load_ex(
  ant_t *js,
  const char *specifier,
  const char *resolved_path,
  const char *module_key,
  ant_module_format_t format,
  const uint8_t *embedded_code,
  size_t embedded_code_len,
  bool copy_embedded,
  esm_module_kind_t kind_hint
) {
  esm_module_t *mod = esm_find_module(js, module_key);
  esm_module_t *bundled = !mod && !embedded_code && esm_is_file_url(module_key) ? esm_find_module(js, resolved_path) : NULL;
  
  if (bundled && bundled->embedded_code && !bundled->owns_embedded) mod = esm_create_module(
    js, specifier, bundled->resolved_path, module_key, bundled->format,
    bundled->embedded_code, bundled->embedded_code_len, false, bundled->kind
  );
  
  if (!mod) {
    mod = esm_create_module(
      js,
      specifier,
      resolved_path,
      module_key,
      format,
      embedded_code,
      embedded_code_len,
      copy_embedded,
      kind_hint
    );
    if (!mod) return js_mkerr(js, "Cannot create module");
  }

  ant_value_t claimed = esm_import_required_module(js, mod);
  return is_err(claimed) ? claimed : esm_load_module(js, mod, Ant_Value_Undefined);
}

bool js_esm_bundle_active(ant_t *js) {
  return js && js->modules.state && js->modules.state->bundle;
}

const struct ant_bundle *js_esm_bundle(ant_t *js) {
  return js && js->modules.state ? js->modules.state->bundle : NULL;
}

bool js_esm_bundle_activate(ant_t *js, const struct ant_bundle *bundle) {
  ant_esm_state_t *st = esm_state(js);
  if (!st) return false;

  for (uint32_t i = 0; i < bundle->module_count; i++) {
    const ant_bundle_module_t *m = &bundle->modules[i];
    if ((esm_module_kind_t)m->kind == ESM_MODULE_KIND_ASSET) continue;
    const char *resolved_path = m->materialized_path ? m->materialized_path : m->key;
    esm_module_t *mod = esm_create_module(
      js, m->key, resolved_path, m->key,
      (ant_module_format_t)m->format,
      m->data, (size_t)m->data_len,
      false, (esm_module_kind_t)m->kind
    );
    if (!mod) return false;
  }

  st->bundle = bundle;
  return true;
}

const char *esm_default_base_path(ant_t *js) {
  const char *active = js_module_eval_active_filename(js);
  return (active && active[0]) ? active : ".";
}

static ant_value_t esm_import_type_check(ant_t *js, ant_value_t attrs, const char *display, bool is_json) {
  if (!is_object_type(attrs)) return Ant_Value_Undefined;
  ant_value_t type = js_get(js, attrs, "type");
  if (is_err(type) || vtype(type) != kTypeString) return is_err(type) ? type : Ant_Value_Undefined;

  size_t type_len = 0;
  const char *type_str = js_getstr(js, type, &type_len);
  if (!type_str) return Ant_Value_Undefined;
  
  if (type_len != 4 || memcmp(type_str, "json", 4) != 0) return js_mkerr_typed(
    js, JS_ERR_TYPE, 
    "Import attribute \"type\" with value \"%.*s\" is not supported", 
    (int)type_len, type_str
  );

  if (!display || is_json) return Ant_Value_Undefined;
  return js_mkerr_typed(js, JS_ERR_TYPE, "Module \"%s\" is not of type \"json\"", display);
}

static ant_value_t esm_import_target(ant_t *js, const esm_target_t *target, const char *base_path, ant_value_t attrs) {
  ant_value_t checked = Ant_Value_Undefined;

  switch (target->kind) {
    case ESM_TARGET_MISSING:
      return esm_import_not_found_error(js, target->specifier, esm_referrer_path(js, base_path));

    case ESM_TARGET_BUILTIN:
      checked = esm_import_type_check(js, attrs, target->specifier, false);
      if (is_err(checked)) return checked;
      break;

    case ESM_TARGET_MODULE:
      checked = esm_import_type_check(js, attrs, target->path, esm_classify_module_kind(target->path) == ESM_MODULE_KIND_JSON);
      if (is_err(checked)) return checked;
      break;

    case ESM_TARGET_NAMESPACE: break;
  }

  return esm_load_target(js, target);
}

static ant_value_t esm_import_cstr_attrs(
  ant_t *js, const char *specifier, size_t spec_len, 
  const char *base_path, ant_value_t attrs, int flags
) {
  ant_value_t type_err = esm_import_type_check(js, attrs, NULL, true);
  if (is_err(type_err)) return type_err;

  if (esm_hooks_present(js)) {
    bool handled = false;
    ant_value_t ns = esm_import_via_hooks(js, specifier, spec_len, base_path, attrs, false, &handled);
    if (handled) return ns;
  }

  esm_target_t target;
  ant_value_t ns = esm_locate(js, specifier, spec_len, base_path, flags | esm_referrer_trust(js, base_path), &target);
  if (is_err(ns)) return ns;

  ns = esm_import_target(js, &target, base_path, attrs);
  esm_target_free(&target);

  return ns;
}

static ant_value_t esm_unknown_builtin_error(ant_t *js, const char *specifier) {
  esm_fail(js, JS_ERR_GENERIC, "ERR_UNKNOWN_BUILTIN_MODULE", "No such built-in module: %s", specifier);
  return esm_failure_error(js);
}

static inline bool esm_specifier_is_node_scheme(const char *specifier) {
  return strncmp(specifier, "node:", 5) == 0;
}

static ant_value_t esm_module_not_found_error(ant_t *js, const char *specifier) {
  const esm_failure_t *failure = esm_failure(js);
  if (failure->code) return esm_failure_error(js);
  
  if (failure->missing_path) specifier = failure->missing_path;
  else if (esm_specifier_is_node_scheme(specifier)) return esm_unknown_builtin_error(js, specifier);
  
  esm_fail(js, JS_ERR_GENERIC, "MODULE_NOT_FOUND", "Cannot find module '%s'", specifier);
  return esm_failure_error(js);
}

static ant_value_t esm_import_not_found_error(ant_t *js, const char *specifier, const char *base_path) {
  if (esm_failure(js)->code) return esm_failure_error(js);
  if (esm_specifier_is_node_scheme(specifier)) return esm_unknown_builtin_error(js, specifier);
  if (!base_path) base_path = "";
  
  char *path = esm_missing_path(js, specifier, base_path);
  defer free(path);
  
  if (path && esm_has_encoded_separator(path, strlen(path))) esm_fail(
    js, JS_ERR_TYPE, "ERR_INVALID_MODULE_SPECIFIER",
    "Invalid module \"%s\" must not include encoded \"/\" or \"\\\" characters imported from %s", path, base_path
  );
  else if (path) esm_fail(js, JS_ERR_GENERIC, "ERR_MODULE_NOT_FOUND", "Cannot find module '%s' imported from %s", path, base_path);
  else {
    const char *slash = strchr(specifier, '/');
    if (slash && specifier[0] == '@') slash = strchr(slash + 1, '/');
    int name_len = (int)(slash ? (size_t)(slash - specifier) : strlen(specifier));
    esm_fail(js, JS_ERR_GENERIC, "ERR_MODULE_NOT_FOUND", "Cannot find package '%.*s' imported from %s", name_len, specifier, base_path);
  }
  
  return esm_failure_error(js);
}

static ant_value_t esm_require_async_module_error(ant_t *js) {
  return js_mkerr_code(
    js, JS_ERR_GENERIC, "ERR_REQUIRE_ASYNC_MODULE",
    "require() cannot be used on an ESM graph with top-level await. Use import() instead."
  );
}

static bool esm_require_reloads(ant_t *js, const esm_module_t *existing) {
  if (!existing) return false;
  
  ant_value_t failure = Ant_Value_Undefined;
  bool failed = esm_evaluation_settlement(js, existing->namespace_obj, &failure) == JS_PROMISE_REJECTED;
  
  if (existing->status == ESM_MODULE_UNLOADED && !failed) return false;
  
  return 
    existing->format == MODULE_EVAL_FORMAT_CJS || 
    existing->kind == ESM_MODULE_KIND_JSON     || 
    existing->kind == ESM_MODULE_KIND_NATIVE;
}

static char *esm_require_reload_key(ant_t *js, const char *resolved_path) {
  unsigned long long generation = ++js->modules.cjs.generation;
  int length = snprintf(NULL, 0, "ant:require:%llu:%s", generation, resolved_path);
  char *key = length < 0 ? NULL : malloc((size_t)length + 1);
  if (key) snprintf(key, (size_t)length + 1, "ant:require:%llu:%s", generation, resolved_path);
  return key;
}

static ant_value_t esm_require_file(ant_t *js, const char *specifier, const char *resolved_path) {
  ant_value_t cached = esm_require_cache_lookup(js, resolved_path, strlen(resolved_path));
  if (is_err(cached)) return cached;
  
  if (vtype(cached) != kTypeUndefined) {
    esm_cjs_update_children(js, js->modules.cjs.parent, cached, false);
    ant_value_t exports = esm_require_cached_exports(js, cached);
    return is_err(exports) ? exports : esm_require_namespace(js, exports);
  }

  esm_module_t *existing = esm_find_module(js, resolved_path);
  if (existing) esm_forget_required_module(existing);
  
  bool reload = esm_require_reloads(js, existing);
  char *reload_key = reload ? esm_require_reload_key(js, resolved_path) : NULL;
  if (reload && !reload_key) return js_mkerr(js, "Cannot allocate require cache key");

  const char *module_key = reload_key ? reload_key : resolved_path;
  const char *module_filename = existing && existing->resolved_path ? existing->resolved_path : resolved_path;
  
  GC_ROOT_SAVE(mark, js);
  ant_value_t entry = esm_create_cjs_module(js, module_filename, js->modules.cjs.parent);
  
  GC_ROOT_PIN(js, entry);
  ant_value_t ns = entry;
  GC_ROOT_PIN(js, ns);
  
  esm_module_t *loaded_mod = NULL;
  defer {
    if (reload_key && loaded_mod) esm_remove_module(js->modules.state, loaded_mod);
    free(reload_key);
    GC_ROOT_RESTORE(js, mark);
  }

  if (is_err(entry)) return ns;
  ns = esm_require_cache_store(js, resolved_path, entry);
  
  if (is_err(ns)) {
    esm_cjs_update_children(js, js->modules.cjs.parent, entry, true);
    return ns;
  }

  loaded_mod = esm_find_module(js, module_key);
  if (!loaded_mod) {
    bool bundled = reload && existing->embedded_code && !existing->owns_embedded;
    loaded_mod = bundled ? esm_create_module(
      js, specifier, module_filename, module_key, existing->format,
      existing->embedded_code, existing->embedded_code_len, false, existing->kind
    ) : esm_create_module(
      js, specifier, resolved_path, module_key,
      MODULE_EVAL_FORMAT_UNKNOWN, NULL, 0, false, ESM_MODULE_KIND_NONE
    );
  }
  
  if (loaded_mod && loaded_mod->status == ESM_MODULE_UNLOADED) loaded_mod->require_entry = entry;
  ant_esm_state_t *state = js->modules.state;
  if (state) state->require_depth++;
  
  ns = loaded_mod 
    ? esm_load_module(js, loaded_mod, entry) 
    : js_mkerr(js, "Cannot create module");
  
  if (state && --state->require_depth == 0) state->require_async = false;
  if (!is_err(ns) && vtype(esm_evaluation_promise(ns)) == kTypePromise) ns = esm_require_async_module_error(js);
  
  if (is_err(ns)) {
    js_delete_prop(js, esm_require_cache(js), resolved_path, strlen(resolved_path));
    esm_cjs_update_children(js, js->modules.cjs.parent, entry, true);
  } else if (loaded_mod && loaded_mod->format == MODULE_EVAL_FORMAT_ESM) {
    ant_value_t exports = esm_require_esm_exports(js, ns);
    js_set(js, entry, "exports", exports);
    js_set(js, entry, "loaded", Ant_Value_True);
    ns = esm_require_namespace(js, exports);
  } else if (js_get(js, entry, "loaded") != Ant_Value_True) {
    js_set(js, entry, "exports", esm_require_unwrap(js, ns));
    js_set(js, entry, "loaded", Ant_Value_True);
  }

  return ns;
}

static ant_value_t esm_require_cached_builtin(ant_t *js, const esm_target_t *target, bool *hit) {
  ant_value_t cached = target->builtin.kind == ANT_BUILTIN_NAME_BARE
    ? esm_require_cache_lookup(js, target->specifier, strlen(target->specifier))
    : Ant_Value_Undefined;

  *hit = is_err(cached) || vtype(cached) != kTypeUndefined;
  if (!*hit || is_err(cached)) return cached;

  ant_value_t exports = esm_require_cached_exports(js, cached);
  return is_err(exports) ? exports : esm_require_namespace(js, exports);
}

static ant_value_t esm_require_target(ant_t *js, const esm_target_t *target) {
  bool cached = false;
  ant_value_t ns = Ant_Value_Undefined;

  switch (target->kind) {
    case ESM_TARGET_MISSING:   return esm_module_not_found_error(js, target->specifier);
    case ESM_TARGET_MODULE:    return esm_require_file(js, target->specifier, target->path);
    case ESM_TARGET_NAMESPACE: return target->ns;
    case ESM_TARGET_BUILTIN:
      ns = esm_require_cached_builtin(js, target, &cached);
      return cached ? ns : esm_load_builtin(js, target->specifier, target->builtin);
  }

  return ns;
}

ant_value_t esm_require_cstr(ant_t *js, const char *specifier, size_t spec_len, const char *base_path, int flags) {
  if (esm_hooks_present(js)) {
    bool handled = false;
    ant_value_t ns = esm_import_via_hooks(js, specifier, spec_len, base_path, Ant_Value_Undefined, true, &handled);
    if (handled) return ns;
  }

  esm_target_t target;
  ant_value_t ns = esm_locate(js, specifier, spec_len, base_path, flags | ESM_LOCATE_REQUIRE, &target);
  if (is_err(ns)) return ns;

  ns = esm_require_target(js, &target);
  esm_target_free(&target);

  return ns;
}

ant_value_t js_esm_import_sync_cstr(ant_t *js, const char *specifier, size_t spec_len) {
  return esm_import_cstr_attrs(js, specifier, spec_len, NULL, Ant_Value_Undefined, ESM_LOCATE_TRUSTED);
}

static ant_value_t esm_import_from_attrs(ant_t *js, ant_value_t specifier, const char *base_path, ant_value_t attrs) {
  if (vtype(specifier) != kTypeString)
    return js_mkerr(js, "import() requires a string specifier");

  ant_offset_t spec_len = 0;
  ant_offset_t spec_off = vstr(js, specifier, &spec_len);
  const char *spec_str = (const char *)(uintptr_t)(spec_off);

  return esm_import_cstr_attrs(js, spec_str, (size_t)spec_len, base_path, attrs, 0);
}

ant_value_t js_esm_import_sync_from(ant_t *js, ant_value_t specifier, const char *base_path) {
  return esm_import_from_attrs(js, specifier, base_path, Ant_Value_Undefined);
}

ant_value_t js_esm_import_sync(ant_t *js, ant_value_t specifier) {
  return js_esm_import_sync_from(js, specifier, NULL);
}

ant_value_t js_esm_import_sync_typed(ant_t *js, ant_value_t specifier, const char *type, size_t type_len) {
  GC_ROOT_SCOPE(root_mark, js);
  ant_value_t attrs = Ant_Object_CreateBare(js);
  
  GC_ROOT_PIN(js, attrs);
  js_set(js, attrs, "type", js_mkstr(js, type, type_len));
  
  ant_value_t ns = esm_import_from_attrs(js, specifier, NULL, attrs);
  
  return ns;
}

ant_value_t js_esm_import_dynamic_ex(ant_t *js, ant_value_t specifier, const char *base_path, ant_value_t attrs, ant_value_t *out_tla_promise) {
  *out_tla_promise = Ant_Value_Undefined;
  ant_esm_state_t *st = esm_state(js);
  
  uint32_t evaluations = st ? st->evaluation_count : 0;
  if (st) st->dynamic_import_depth++;
  
  ant_value_t ns = esm_import_from_attrs(js, specifier, base_path, attrs);
  if (st) st->dynamic_import_depth--;
  
  if (is_err(ns)) return ns;
  ant_value_t evaluation = esm_evaluation_promise(ns);

  bool settled_earlier =
    st && st->evaluation_count == evaluations &&
    js_promise_get_settlement(js, evaluation, NULL) == JS_PROMISE_FULFILLED;

  if (!settled_earlier) *out_tla_promise = evaluation;
  return ns;
}

ant_value_t js_esm_make_file_url(ant_t *js, const char *path) {
  char *url = esm_path_to_file_url(path);
  if (!url) return Ant_Error_CreateOutOfMemory(js);
  ant_value_t result = js_mkstr(js, url, strlen(url));
  free(url);
  return result;
}

void gc_mark_esm(ant_t *js, gc_mark_fn mark) {
ant_esm_state_t *st = js->modules.state;
if (!st) return;

esm_module_t *mod = NULL, *tmp = NULL;
HASH_ITER(hh, st->modules, mod, tmp) {
  mark(js, mod->namespace_obj);
  mark(js, mod->default_export);
  mark(js, mod->require_entry);
}}

static ant_value_t esm_resolved_url(ant_t *js, const char *path) {
  if (js->modules.sealed || esm_is_url(path)) return js_mkstr(js, path, strlen(path));
  return js_esm_make_file_url(js, esm_materialized_path(js, path));
}

static ant_value_t esm_resolve_target(ant_t *js, const esm_target_t *target, const char *base_path, int flags) {
  const char *name = target->specifier;
  bool require = flags & ESM_LOCATE_REQUIRE;

  switch (target->kind) {
    case ESM_TARGET_MODULE:
      if (!require && target->url) return js_mkstr(js, target->url, strlen(target->url));
      return esm_resolved_url(js, target->path);
    case ESM_TARGET_NAMESPACE: return js_mkstr(js, name, strlen(name));
    case ESM_TARGET_BUILTIN:
      if (!require) name = esm_builtin_name(target->builtin);
      return js_mkstr(js, name, strlen(name));
    case ESM_TARGET_MISSING: break;
  }

  if (require) return esm_module_not_found_error(js, target->specifier);
  base_path = esm_referrer_path(js, base_path);
  
  bool lenient = (flags & ESM_LOCATE_MISSING_OK) && !esm_failure(js)->code;
  char *missing = lenient ? esm_missing_path(js, target->specifier, base_path) : NULL;
  defer free(missing);
  
  if (!missing || esm_has_encoded_separator(missing, strlen(missing))) return esm_import_not_found_error(js, target->specifier, base_path);
  return target->url ? js_mkstr(js, target->url, strlen(target->url)) : esm_resolved_url(js, missing);
}

static ant_value_t esm_resolve_specifier(ant_t *js, ant_value_t specifier, const char *base_path, int flags) {
  ant_offset_t spec_len = 0;
  ant_offset_t spec_off = vstr(js, specifier, &spec_len);
  const char *spec_str = (const char *)(uintptr_t)(spec_off);

  esm_target_t target;
  flags |= esm_referrer_trust(js, base_path);
  ant_value_t result = esm_locate(js, spec_str, (size_t)spec_len, base_path, flags, &target);
  if (is_err(result)) return result;

  result = esm_resolve_target(js, &target, base_path, flags);
  esm_target_free(&target);

  return result;
}

ant_value_t js_esm_resolve_url(ant_t *js, ant_value_t specifier, const char *base_path) {
  if (vtype(specifier) != kTypeString) return js_mkerr(js, "import.meta.resolve() requires a string specifier");
  return esm_resolve_specifier(js, specifier, base_path, js->modules.sealed ? 0 : ESM_LOCATE_MISSING_OK);
}

ant_value_t js_esm_resolve_specifier(ant_t *js, ant_value_t specifier, const char *base_path) {
  if (vtype(specifier) != kTypeString) return js_mkerr(js, "import.source() requires a string specifier");
  return esm_resolve_specifier(js, specifier, base_path, 0);
}

ant_value_t js_esm_resolve_specifier_require(ant_t *js, ant_value_t specifier, const char *base_path) {
  if (vtype(specifier) != kTypeString) return js_mkerr(js, "require.resolve() expects a string specifier");
  return esm_resolve_specifier(js, specifier, base_path, ESM_LOCATE_REQUIRE);
}

ant_value_t Ant_Module_ImportBuiltin(ant_t *js, const char *specifier) {
  esm_builtin_t builtin = esm_find_builtin(js, specifier, strlen(specifier));
  if (builtin.kind == ANT_BUILTIN_NAME_NONE) return esm_unknown_builtin_error(js, specifier);
  return esm_load_builtin(js, specifier, builtin);
}
