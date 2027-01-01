#pragma once

#include "types.h"
#include "errors.h"

#include <stdbool.h>
#include <yyjson.h>

struct ant_bundle;

typedef struct {
  const char *code;
  char *message;
  char *missing_path;
  js_err_type_t type;
} esm_failure_t;

struct ant_esm_state {
  const struct ant_bundle *bundle;
  struct esm_module *modules;
  char **active_conditions;
  esm_failure_t failure;

  #define ESM_CACHE(entry, name) struct entry *name;
  #include "loader_caches.h"

  int module_count;
  int active_condition_count;
  int dynamic_import_depth;
  int require_depth;
  
  uint32_t evaluation_count;
  bool require_async;
};

ant_esm_state_t *esm_state(ant_t *js);

const esm_failure_t *esm_failure(ant_t *js);
void esm_forget_failure(ant_t *js);
void esm_fail_missing(ant_t *js, const char *dir, const char *name);

__attribute__((format(printf, 4, 5)))
void esm_fail(ant_t *js, js_err_type_t type, const char *code, const char *format, ...);

char *esm_resolve_cache_get(ant_t *js, const char *specifier, const char *base_key, bool prefer_require);
void esm_resolve_cache_put(ant_t *js, const char *specifier, const char *base_key, bool prefer_require, const char *resolved_path);

bool esm_path_resolve_cache_get(ant_t *js, const char *path, char **resolved_path_out);
void esm_path_resolve_cache_put(ant_t *js, const char *path, const char *resolved_path);

bool esm_base_dir_cache_get(ant_t *js, const char *base_path, char **base_dir_out);
void esm_base_dir_cache_put(ant_t *js, const char *base_path, const char *base_dir);

bool esm_package_dir_cache_get(ant_t *js, const char *start_dir, const char *package_name, char **package_dir_out);
void esm_package_dir_cache_put(ant_t *js, const char *start_dir, const char *package_name, const char *package_dir);

yyjson_doc *esm_package_json_cache_read(ant_t *js, const char *pkg_json_path, bool *out_owned);
void esm_loader_cache_cleanup(ant_t *js);
