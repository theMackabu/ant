#include <compat.h> // IWYU pragma: keep
#include "loader_cache.h"
#include "tsconfig.h"

#include "internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <stddefer.h>
#include <stdlib.h>
#include <string.h>
#include "uthash_keyed.h"

typedef struct esm_package_json_cache_entry {
  char *path;
  yyjson_doc *doc;
  bool invalid;
  UT_hash_handle hh;
} esm_package_json_cache_entry_t;

typedef struct esm_resolve_cache_entry {
  char *key;
  size_t key_len;
  char *resolved_path;
  UT_hash_handle hh;
} esm_resolve_cache_entry_t;

typedef struct esm_path_resolve_cache_entry {
  char *key;
  char *resolved_path;
  bool found;
  UT_hash_handle hh;
} esm_path_resolve_cache_entry_t;

typedef struct esm_base_dir_cache_entry {
  char *key;
  char *base_dir;
  UT_hash_handle hh;
} esm_base_dir_cache_entry_t;

typedef struct esm_package_dir_cache_entry {
  char *key;
  char *package_dir;
  bool found;
  UT_hash_handle hh;
} esm_package_dir_cache_entry_t;

ant_esm_state_t *esm_state(ant_t *js) {
  if (!js) return NULL;
  if (js->modules.state) return js->modules.state;

  ant_esm_state_t *st = calloc(1, sizeof(*st));
  if (!st) return NULL;

  js->modules.state = st;
  return st;
}

static char *esm_make_pair_cache_key(const char *left, const char *right) {
  size_t left_len = left ? strlen(left) : 0;
  size_t right_len = right ? strlen(right) : 0;

  size_t len = snprintf(
    NULL, 0, "%zu:%s:%zu:%s",
    left_len,
    left ? left : "",
    right_len,
    right ? right : ""
  );

  char *key = malloc(len + 1u);
  if (!key) return NULL;

  snprintf(
    key, len + 1u, "%zu:%s:%zu:%s",
    left_len,
    left ? left : "",
    right_len,
    right ? right : ""
  );

  return key;
}

typedef struct {
  char *bytes;
  size_t len;
  char inline_bytes[512];
} resolve_key_t;

static bool ResolveKey_Init(resolve_key_t *key, const char *specifier, const char *base_key, bool prefer_require) {
  size_t spec_len = strlen(specifier);
  size_t base_len = strlen(base_key);

  key->len = 1 + spec_len + 1 + base_len;
  key->bytes = key->len <= sizeof(key->inline_bytes) ? key->inline_bytes : malloc(key->len);
  if (!key->bytes) return false;

  key->bytes[0] = prefer_require ? 'r' : 'i';
  memcpy(key->bytes + 1, specifier, spec_len + 1);
  memcpy(key->bytes + 1 + spec_len + 1, base_key, base_len);

  return true;
}

static void ResolveKey_Release(resolve_key_t *key) {
  if (key->bytes != key->inline_bytes) free(key->bytes);
}

char *esm_resolve_cache_get(ant_t *js, const char *specifier, const char *base_key, bool prefer_require) {
  ant_esm_state_t *st = esm_state(js);
  resolve_key_t key;
  if (!st || !ResolveKey_Init(&key, specifier, base_key, prefer_require)) return NULL;

  esm_resolve_cache_entry_t *entry = NULL;
  HASH_FIND(hh, st->resolve_cache, key.bytes, key.len, entry);
  ResolveKey_Release(&key);

  return entry ? strdup(entry->resolved_path) : NULL;
}

static esm_resolve_cache_entry_t *ResolveEntry_Create(const resolve_key_t *key, const char *resolved_path) {
  esm_resolve_cache_entry_t *entry = calloc(1, sizeof(*entry));
  if (!entry) return NULL;

  entry->key = malloc(key->len);
  entry->key_len = key->len;
  entry->resolved_path = strdup(resolved_path);

  if (entry->key && entry->resolved_path) {
    memcpy(entry->key, key->bytes, key->len);
    return entry;
  }

  free(entry->key);
  free(entry->resolved_path);
  free(entry);

  return NULL;
}

void esm_resolve_cache_put(ant_t *js, const char *specifier, const char *base_key, bool prefer_require, const char *resolved_path) {
  ant_esm_state_t *st = esm_state(js);
  resolve_key_t key;
  if (!st || !ResolveKey_Init(&key, specifier, base_key, prefer_require)) return;

  esm_resolve_cache_entry_t *entry = NULL;
  HASH_FIND(hh, st->resolve_cache, key.bytes, key.len, entry);

  if (!entry) entry = ResolveEntry_Create(&key, resolved_path);
  else entry = NULL;

  if (entry) HASH_ADD_KEYPTR(hh, st->resolve_cache, entry->key, entry->key_len, entry);
  ResolveKey_Release(&key);
}

bool esm_path_resolve_cache_get(ant_t *js, const char *path, char **resolved_path_out) {
  if (resolved_path_out) *resolved_path_out = NULL;
  ant_esm_state_t *st = esm_state(js);
  if (!st || !path) return false;

  esm_path_resolve_cache_entry_t *entry = NULL;
  HASH_FIND_STR(st->path_resolve_cache, path, entry);
  if (!entry) return false;

  if (resolved_path_out && entry->found) *resolved_path_out = strdup(entry->resolved_path);
  return true;
}

void esm_path_resolve_cache_put(ant_t *js, const char *path, const char *resolved_path) {
  ant_esm_state_t *st = esm_state(js);
  if (!st || !path) return;

  esm_path_resolve_cache_entry_t *existing = NULL;
  HASH_FIND_STR(st->path_resolve_cache, path, existing);
  if (existing) return;

  esm_path_resolve_cache_entry_t *entry = (esm_path_resolve_cache_entry_t *)calloc(1, sizeof(*entry));
  if (!entry) return;

  entry->key = strdup(path);
  entry->resolved_path = resolved_path ? strdup(resolved_path) : NULL;
  entry->found = resolved_path != NULL;

  if (!entry->key || (resolved_path && !entry->resolved_path)) {
    free(entry->key);
    free(entry->resolved_path);
    free(entry);
    return;
  }

  HASH_ADD_STR(st->path_resolve_cache, key, entry);
}

bool esm_base_dir_cache_get(ant_t *js, const char *base_path, char **base_dir_out) {
  if (base_dir_out) *base_dir_out = NULL;
  ant_esm_state_t *st = esm_state(js);
  if (!st || !base_path) return false;

  esm_base_dir_cache_entry_t *entry = NULL;
  HASH_FIND_STR(st->base_dir_cache, base_path, entry);
  if (!entry) return false;

  if (base_dir_out) *base_dir_out = strdup(entry->base_dir);
  return true;
}

void esm_base_dir_cache_put(ant_t *js, const char *base_path, const char *base_dir) {
  ant_esm_state_t *st = esm_state(js);
  if (!st || !base_path || !base_dir) return;

  esm_base_dir_cache_entry_t *existing = NULL;
  HASH_FIND_STR(st->base_dir_cache, base_path, existing);
  if (existing) return;

  esm_base_dir_cache_entry_t *entry = (esm_base_dir_cache_entry_t *)calloc(1, sizeof(*entry));
  if (!entry) return;

  entry->key = strdup(base_path);
  entry->base_dir = strdup(base_dir);

  if (!entry->key || !entry->base_dir) {
    free(entry->key);
    free(entry->base_dir);
    free(entry);
    return;
  }

  HASH_ADD_STR(st->base_dir_cache, key, entry);
}

bool esm_package_dir_cache_get(ant_t *js, const char *start_dir, const char *package_name, char **package_dir_out) {
  if (package_dir_out) *package_dir_out = NULL;
  ant_esm_state_t *st = esm_state(js);
  if (!st) return false;

  char *key = esm_make_pair_cache_key(start_dir, package_name);
  if (!key) return false;

  esm_package_dir_cache_entry_t *entry = NULL;
  HASH_FIND_STR(st->package_dir_cache, key, entry);
  free(key);
  if (!entry) return false;

  if (package_dir_out && entry->found) *package_dir_out = strdup(entry->package_dir);
  return true;
}

void esm_package_dir_cache_put(ant_t *js, const char *start_dir, const char *package_name, const char *package_dir) {
  ant_esm_state_t *st = esm_state(js);
  if (!st) return;

  char *key = esm_make_pair_cache_key(start_dir, package_name);
  if (!key) return;

  esm_package_dir_cache_entry_t *existing = NULL;
  HASH_FIND_STR(st->package_dir_cache, key, existing);
  if (existing) {
    free(key);
    return;
  }

  esm_package_dir_cache_entry_t *entry = (esm_package_dir_cache_entry_t *)calloc(1, sizeof(*entry));
  if (!entry) {
    free(key);
    return;
  }

  entry->key = key;
  entry->package_dir = package_dir ? strdup(package_dir) : NULL;
  entry->found = package_dir != NULL;

  if (package_dir && !entry->package_dir) {
    free(entry->key);
    free(entry);
    return;
  }

  HASH_ADD_STR(st->package_dir_cache, key, entry);
}

const esm_failure_t *esm_failure(ant_t *js) {
  static const esm_failure_t none = {0};
  ant_esm_state_t *st = esm_state(js);
  return st ? &st->failure : &none;
}

void esm_forget_failure(ant_t *js) {
  ant_esm_state_t *st = js ? js->modules.state : NULL;
  if (!st || (!st->failure.code && !st->failure.missing_path)) return;
  
  free(st->failure.message);
  free(st->failure.missing_path);
  st->failure = (esm_failure_t){0};
}

void esm_fail(ant_t *js, js_err_type_t type, const char *code, const char *format, ...) {
  va_list args, sizing;
  va_start(args, format);
  va_copy(sizing, args);
  int length = vsnprintf(NULL, 0, format, sizing);
  va_end(sizing);

  char *message = length < 0 ? NULL : malloc((size_t)length + 1);
  if (message) vsnprintf(message, (size_t)length + 1, format, args);
  va_end(args);

  ant_esm_state_t *st = esm_state(js);
  esm_forget_failure(js);
  if (st) st->failure = (esm_failure_t){ .code = code, .message = message, .type = type };
  else free(message);
}

void esm_fail_missing(ant_t *js, const char *dir, const char *name) {
  size_t size = strlen(dir) + strlen(name) + 2;
  char *path = malloc(size);
  if (path) snprintf(path, size, "%s/%s", dir, name);

  ant_esm_state_t *st = esm_state(js);
  esm_forget_failure(js);
  if (st) st->failure.missing_path = path;
  else free(path);
}

static yyjson_doc *esm_package_json_read(const char *path, bool *invalid) {
  FILE *file = fopen(path, "rb");
  if (!file) return NULL;
  defer fclose(file);

  char mark[3];
  bool marked = fread(mark, 1, sizeof(mark), file) == sizeof(mark) && memcmp(mark, "\xEF\xBB\xBF", sizeof(mark)) == 0;
  if (!marked) rewind(file);
  
  yyjson_read_err error;
  yyjson_doc *doc = yyjson_read_fp(file, 0, NULL, &error);
  if (!doc) {
    *invalid = error.code != YYJSON_READ_ERROR_FILE_READ && error.code != YYJSON_READ_ERROR_MEMORY_ALLOCATION;
    return NULL;
  }
  
  if (yyjson_is_obj(yyjson_doc_get_root(doc))) return doc;
  *invalid = true;
  yyjson_doc_free(doc);
  return NULL;
}

yyjson_doc *esm_package_json_cache_read(ant_t *js, const char *pkg_json_path, bool *out_owned) {
  *out_owned = false;
  if (!pkg_json_path || !pkg_json_path[0]) return NULL;

  ant_esm_state_t *st = esm_state(js);
  esm_package_json_cache_entry_t *entry = NULL;
  if (st) HASH_FIND_STR(st->package_json_cache, pkg_json_path, entry);
  
  if (!entry) {
    entry = st ? calloc(1, sizeof(*entry)) : NULL;
    char *path = entry ? strdup(pkg_json_path) : NULL;
    bool invalid = false;
    
    if (!path) {
      free(entry);
      *out_owned = true;
      return esm_package_json_read(pkg_json_path, &invalid);
    }
    
    entry->path = path;
    entry->doc = esm_package_json_read(path, &entry->invalid);
    HASH_ADD_STR(st->package_json_cache, path, entry);
  }

  if (entry->invalid) esm_fail(js, JS_ERR_GENERIC, "ERR_INVALID_PACKAGE_CONFIG", "Invalid package config %s.", entry->path);
  return entry->doc;
}

void esm_loader_cache_cleanup(ant_t *js) {
  ant_esm_state_t *st = js ? js->modules.state : NULL;
  if (!st) return;
  esm_forget_failure(js);

  esm_package_json_cache_entry_t *pkg_current, *pkg_tmp;
  HASH_ITER(hh, st->package_json_cache, pkg_current, pkg_tmp) {
    HASH_DEL(st->package_json_cache, pkg_current);
    free(pkg_current->path);
    if (pkg_current->doc) yyjson_doc_free(pkg_current->doc);
    free(pkg_current);
  }

  esm_resolve_cache_entry_t *resolve_current, *resolve_tmp;
  HASH_ITER(hh, st->resolve_cache, resolve_current, resolve_tmp) {
    HASH_DEL(st->resolve_cache, resolve_current);
    free(resolve_current->key);
    free(resolve_current->resolved_path);
    free(resolve_current);
  }

  esm_path_resolve_cache_entry_t *path_current, *path_tmp;
  HASH_ITER(hh, st->path_resolve_cache, path_current, path_tmp) {
    HASH_DEL(st->path_resolve_cache, path_current);
    free(path_current->key);
    free(path_current->resolved_path);
    free(path_current);
  }

  esm_base_dir_cache_entry_t *base_current, *base_tmp;
  HASH_ITER(hh, st->base_dir_cache, base_current, base_tmp) {
    HASH_DEL(st->base_dir_cache, base_current);
    free(base_current->key);
    free(base_current->base_dir);
    free(base_current);
  }

  esm_package_dir_cache_entry_t *dir_current, *dir_tmp;
  HASH_ITER(hh, st->package_dir_cache, dir_current, dir_tmp) {
    HASH_DEL(st->package_dir_cache, dir_current);
    free(dir_current->key);
    free(dir_current->package_dir);
    free(dir_current);
  }

  esm_tsconfig_cache_cleanup(st);
  free(st);
  js->modules.state = NULL;
}
