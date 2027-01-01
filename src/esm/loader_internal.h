#pragma once

#include "types.h"
#include "esm/loader.h"
#include "esm/library.h"
#include "esm/builtin_bundle.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "uthash_keyed.h"
#include <yyjson.h>

typedef enum {
  ESM_MODULE_KIND_NONE = -1,
  ESM_MODULE_KIND_CODE = 0,
  ESM_MODULE_KIND_JSON,
  ESM_MODULE_KIND_TEXT,
  ESM_MODULE_KIND_IMAGE,
  ESM_MODULE_KIND_NATIVE,
  ESM_MODULE_KIND_ASSET,
  ESM_MODULE_KIND_URL,
} esm_module_kind_t;

typedef enum {
  ESM_MODULE_UNLOADED,
  ESM_MODULE_LOADING,
  ESM_MODULE_LOADED,
} esm_module_status_t;

typedef struct esm_module {
  char *path;
  char *cache_key;
  char *resolved_path;
  char *url_content;
  
  size_t url_content_len;
  const uint8_t *embedded_code;
  size_t embedded_code_len;
  
  ant_value_t namespace_obj;
  ant_value_t default_export;
  ant_value_t require_entry;
  UT_hash_handle hh;
  esm_module_kind_t kind;
  ant_module_format_t format;
  
  esm_module_status_t status;
  bool owns_embedded;
  bool builtin;
} esm_module_t;

enum {
  ESM_LOCATE_REQUIRE     = 1 << 0,
  ESM_LOCATE_NOT_BUILTIN = 1 << 1,
  ESM_LOCATE_TRUSTED     = 1 << 2,
  ESM_LOCATE_MISSING_OK  = 1 << 3,
};

typedef struct {
  char *data;
  size_t size;
} esm_file_data_t;

typedef struct {
  const ant_builtin_bundle_alias_t *alias;
  const ant_library_entry_t *library;
  const ant_host_module_t *host;
  ant_builtin_name_kind_t kind;
} esm_builtin_t;

bool esm_hooks_present(ant_t *js);
bool esm_is_json(const char *path);
bool esm_require_builtin_cacheable(ant_t *js);

const char *esm_default_base_path(ant_t *js);
char *esm_path_to_file_url(const char *path);
char *esm_path_dirname(const char *path);
char *esm_get_base_dir(ant_t *js, const char *base_path);
char *esm_resolve_path(ant_t *js, const char *specifier, const char *base_path);
char *esm_resolve_path_require(ant_t *js, const char *specifier, const char *base_path);
char *esm_resolve_import(ant_t *js, const char *specifier, const char *base_path, char **url);
char *esm_module_url(ant_t *js, const char *path, const char *suffix);
char *esm_resolve_node_module_cond(ant_t *js, const char *specifier, const char *base_path, bool prefer_require);

yyjson_doc *esm_find_nearest_package_json(
  ant_t *js, const char *start_dir,
  char *scope_dir, size_t scope_dir_size,
  bool stop_at_node_modules, bool *out_owned
);

ant_module_format_t esm_decide_module_format(ant_t *js, const char *resolved_path);
bool esm_compile_commonjs_only(ant_t *js, const char *code, size_t code_len);
esm_module_kind_t esm_classify_kind_for_path(const char *resolved_path);
esm_module_t *esm_find_module(ant_t *js, const char *module_key);
ant_value_t esm_import_required_module(ant_t *js, esm_module_t *mod);
esm_builtin_t esm_find_builtin(ant_t *js, const char *specifier, size_t spec_len);
ant_value_t esm_failure_error(ant_t *js);

ant_value_t esm_require_load_builtin(ant_t *js, const char *specifier, esm_builtin_t builtin);
ant_value_t esm_require_cstr(ant_t *js, const char *specifier, size_t spec_len, const char *base_path, int flags);
bool esm_module_is_builtin(ant_t *js, const char *module_key);

ant_value_t esm_hosted_resolve(ant_t *js, const char *specifier, const char *referrer, char **key_out);
ant_value_t esm_hosted_load(ant_t *js, esm_module_t *mod);
ant_value_t esm_value_namespace(ant_t *js, ant_value_t value, ant_value_t default_value);

ant_value_t esm_read_file(
  ant_t *js,
  const char *path,
  const char *kind,
  esm_file_data_t *out
);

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
);

ant_value_t esm_import_via_hooks(
  ant_t *js,
  const char *specifier,
  size_t spec_len,
  const char *base_path,
  ant_value_t attrs,
  bool is_require,
  bool *handled
);
