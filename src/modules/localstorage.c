#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include "uthash_keyed.h"
#include <yyjson.h>

#include "ant.h"
#include "cfunc.h"
#include "sync.h"
#include "utf8.h"
#include "errors.h"
#include "internal.h"
#include "gc/roots.h"
#include "descriptors.h"

#include "modules/fs.h"
#include "modules/json.h"
#include "modules/localstorage.h"

typedef struct storage_entry {
  UT_hash_handle hh;
  char *value;
  size_t value_len;
  char key[];
} storage_entry_t;

static storage_entry_t *local_storage = NULL;
static char *storage_file_path = NULL;
static ant_mutex_t local_storage_lock = ANT_MUTEX_INIT;

static ant_value_t storage_save(ant_t *js) {
  size_t cap = 2;
  for (storage_entry_t *entry = local_storage; entry; entry = entry->hh.next)
    cap += utf8_json_quote_bound(entry->hh.keylen) + utf8_json_quote_bound(entry->value_len) + 8;
  
  char *text = malloc(cap), *p = text;
  if (!text) return Ant_Error_CreateOutOfMemory(js);
  uint8_t high = 0;
  
  for (storage_entry_t *entry = local_storage; entry; entry = entry->hh.next) {
    memcpy(p, entry == local_storage ? "{\n    " : ",\n    ", 6);
    p += 6;
    p += utf8_json_quote_into(p, entry->key, entry->hh.keylen, &high);
    *p++ = ':';
    *p++ = ' ';
    p += utf8_json_quote_into(p, entry->value, entry->value_len, &high);
  }
  
  memcpy(p, local_storage ? "\n}" : "{}", 2);
  p += 2;
  
  size_t len = (size_t)(p - text);
  FILE *file = fopen(storage_file_path, "wb");
  int error = file && fwrite(text, 1, len, file) == len ? 0 : errno;
  if (file && fclose(file) != 0 && !error) error = errno;
  
  free(text);
  if (!error) return Ant_Value_Undefined;
  return fs_mk_errno_error(js, error, file ? "write" : "open", storage_file_path, NULL);
}

static storage_entry_t *storage_find(const char *key, size_t key_len) {
  storage_entry_t *entry = NULL;
  HASH_FIND(hh, local_storage, key, key_len, entry);
  return entry;
}

static bool storage_put(const char *key, size_t key_len, const char *value, size_t value_len) {
  char *copy = malloc(value_len + 1);
  if (!copy) return false;
  
  memcpy(copy, value, value_len);
  storage_entry_t *entry = storage_find(key, key_len);
  
  if (entry) free(entry->value); else {
    entry = calloc(1, sizeof(*entry) + key_len + 1);
    if (!entry) {
      free(copy);
      return false;
    }
    memcpy(entry->key, key, key_len);
    HASH_ADD_KEYPTR(hh, local_storage, entry->key, key_len, entry);
  }
  
  entry->value = copy;
  entry->value_len = value_len;
  return true;
}

static void storage_drop(storage_entry_t *entry) {
  HASH_DEL(local_storage, entry);
  free(entry->value);
  free(entry);
}

static void storage_clear(void) {
  storage_entry_t *entry, *tmp;
  HASH_ITER(hh, local_storage, entry, tmp) storage_drop(entry);
}

static char *storage_read_file(size_t *len) {
  FILE *file = fopen(storage_file_path, "rb");
  if (!file) return NULL;
  
  char *text = NULL;
  long size = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1;
  
  if (size >= 0 && fseek(file, 0, SEEK_SET) == 0) text = malloc((size_t)size + 1);
  if (text) *len = fread(text, 1, (size_t)size, file);
  
  fclose(file);
  return text;
}

static void storage_load(void) {
  storage_clear();
  if (!storage_file_path) return;
  
  size_t len = 0;
  char *text = storage_read_file(&len);
  yyjson_doc *doc = text ? json_read_doc(text, len, NULL) : NULL;
  
  free(text);
  if (!doc) return;
  
  yyjson_val *root = yyjson_doc_get_root(doc), *key;
  yyjson_obj_iter iter = yyjson_obj_iter_with(root);
  
  while ((key = yyjson_obj_iter_next(&iter))) {
    yyjson_val *val = yyjson_obj_iter_get_val(key);
    if (yyjson_is_str(val)) storage_put(yyjson_get_str(key), yyjson_get_len(key), yyjson_get_str(val), yyjson_get_len(val));
  }
  
  yyjson_doc_free(doc);
}

static size_t storage_length(void) {
  return HASH_COUNT(local_storage);
}

static storage_entry_t *storage_at(uint32_t index) {
  storage_entry_t *entry = local_storage;
  while (entry && index--) entry = entry->hh.next;
  return entry;
}

static bool storage_file_set(void) {
  ant_mutex_lock(&local_storage_lock);
  bool set = storage_file_path != NULL;
  ant_mutex_unlock(&local_storage_lock);
  return set;
}

static ant_value_t storage_file_unset_error(ant_t *js) {
  return js_mkerr(js, "localStorage requires a file path: pass --localstorage-file or call localStorage.setFile(path)");
}

// localStorage.setItem(key, value)
static ant_value_t js_localstorage_setItem(ant_params_t) {
  if (!storage_file_set()) return storage_file_unset_error(js);
  
  if (nargs < 2) {
    return js_mkerr(js, "Failed to execute 'setItem' on 'Storage': 2 arguments required");
  }
  
  GC_ROOT_SCOPE(mark, js);
  ant_value_t key = js_template_to_string(js, args[0]);
  if (is_err(key)) return key;
  
  GC_ROOT_PIN(js, key);
  ant_value_t value = js_template_to_string(js, args[1]);
  if (is_err(value)) return value;
  
  GC_ROOT_PIN(js, value);
  size_t key_len, value_len;
  const char *key_str = js_getstr(js, key, &key_len);
  const char *value_str = js_getstr(js, value, &value_len);
  
  ant_mutex_lock(&local_storage_lock);
  bool stored = storage_put(key_str, key_len, value_str, value_len);
  ant_value_t result = stored ? storage_save(js) : Ant_Error_CreateOutOfMemory(js);
  ant_mutex_unlock(&local_storage_lock);
  
  return result;
}

// localStorage.getItem(key)
static ant_value_t js_localstorage_getItem(ant_params_t) {
  if (!storage_file_set()) return storage_file_unset_error(js);
  
  if (nargs < 1) {
    return js_mkerr(js, "Failed to execute 'getItem' on 'Storage': 1 argument required");
  }
  
  ant_value_t key = js_template_to_string(js, args[0]);
  if (is_err(key)) return key;
  
  size_t key_len;
  const char *key_str = js_getstr(js, key, &key_len);
  
  ant_mutex_lock(&local_storage_lock);
  storage_entry_t *entry = storage_find(key_str, key_len);
  ant_value_t result = entry ? js_mkstr(js, entry->value, entry->value_len) : Ant_Value_Null;
  ant_mutex_unlock(&local_storage_lock);
  
  return result;
}

// localStorage.removeItem(key)
static ant_value_t js_localstorage_removeItem(ant_params_t) {
  if (!storage_file_set()) return storage_file_unset_error(js);
  
  if (nargs < 1) {
    return js_mkerr(js, "Failed to execute 'removeItem' on 'Storage': 1 argument required");
  }
  
  ant_value_t key = js_template_to_string(js, args[0]);
  if (is_err(key)) return key;
  
  size_t key_len;
  const char *key_str = js_getstr(js, key, &key_len);
  
  ant_mutex_lock(&local_storage_lock);
  storage_entry_t *entry = storage_find(key_str, key_len);
  ant_value_t result = Ant_Value_Undefined;
  if (entry) {
    storage_drop(entry);
    result = storage_save(js);
  }
  ant_mutex_unlock(&local_storage_lock);
  
  return result;
}

// localStorage.clear()
static ant_value_t js_localstorage_clear(ant_params_t) {
  if (!storage_file_set()) return storage_file_unset_error(js);
  (void)args; (void)nargs;
  ant_mutex_lock(&local_storage_lock);
  storage_clear();
  ant_value_t result = storage_save(js);
  ant_mutex_unlock(&local_storage_lock);
  return result;
}

// localStorage.key(index)
static ant_value_t js_localstorage_key(ant_params_t) {
  if (!storage_file_set()) return storage_file_unset_error(js);
  
  if (nargs < 1) {
    return js_mkerr(js, "Failed to execute 'key' on 'Storage': 1 argument required");
  }
  
  bool number = vtype(args[0]) == kTypeNumber;
  double index = number ? Ant_Value_AsNumberUnchecked(args[0]) : js_to_number(js, args[0]);
  if (!number && Ant_Exception_Pending(js)) return Ant_Exception_Current(js);
  
  ant_mutex_lock(&local_storage_lock);
  storage_entry_t *entry = storage_at(js_to_uint32(index));
  ant_value_t result = entry ? js_mkstr(js, entry->key, entry->hh.keylen) : Ant_Value_Null;
  ant_mutex_unlock(&local_storage_lock);
  
  return result;
}

// localStorage.length
static ant_value_t js_localstorage_length(ant_params_t) {
  if (!storage_file_set()) return storage_file_unset_error(js);
  ant_mutex_lock(&local_storage_lock);
  
  size_t length = storage_length();
  ant_mutex_unlock(&local_storage_lock);
  
  return Ant_Value_FromNumber((double)length);
}

// localStorage.setFile(path)
static ant_value_t js_localstorage_setFile(ant_params_t) {
  if (nargs < 1) {
    return js_mkerr(js, "Failed to execute 'setFile' on 'Storage': 1 argument required");
  }
  
  if (vtype(args[0]) != kTypeString) return js_mkerr_typed(js, JS_ERR_TYPE, "localStorage.setFile requires a string path");
  char *next = strdup(js_getstr(js, args[0], NULL));
  if (!next) return Ant_Error_CreateOutOfMemory(js);
  
  ant_mutex_lock(&local_storage_lock);
  free(storage_file_path);
  
  storage_file_path = next;
  storage_load();
  ant_mutex_unlock(&local_storage_lock);
  
  return Ant_Value_Undefined;
}

void init_localstorage_module(ant_t *js) {
  ant_value_t glob = js_glob(js);
  const char *file_path = js->runtime.ls_fp;
  
  ant_mutex_lock(&local_storage_lock);
  if (file_path && !storage_file_path) {
    storage_file_path = strdup(file_path);
    storage_load();
  }
  
  ant_mutex_unlock(&local_storage_lock);
  ant_value_t storage_obj = Ant_Object_Create(js);
  
  js_set(js, storage_obj, "setItem", Ant_Function_Create(js_localstorage_setItem));
  js_set(js, storage_obj, "getItem", Ant_Function_Create(js_localstorage_getItem));
  js_set(js, storage_obj, "removeItem", Ant_Function_Create(js_localstorage_removeItem));
  js_set(js, storage_obj, "clear", Ant_Function_Create(js_localstorage_clear));
  js_set(js, storage_obj, "key", Ant_Function_Create(js_localstorage_key));
  js_set(js, storage_obj, "setFile", Ant_Function_Create(js_localstorage_setFile));
  
  ant_value_t length_getter = Ant_Function_Create(js_localstorage_length);
  js_set_getter_desc(js, storage_obj, "length", 6, length_getter, 0);
  
  js_set_tostringtag(js, storage_obj, js_mkstr(js, "Storage", 7));
  js_set(js, glob, "localStorage", storage_obj);
}
