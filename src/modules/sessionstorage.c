#include "ant.h"
#include "cfunc.h"
#include "errors.h"
#include "internal.h"
#include "gc/roots.h"
#include "descriptors.h"

#include "modules/collections.h"
#include "modules/sessionstorage.h"

static constexpr uint32_t SESSION_STORAGE_NATIVE_TAG = Ant_NativeTag("SSTG");

static __attribute__((noinline, cold)) ant_value_t SessionStorage_Error(
  ant_t *js, const collection_table_t *items, const char *method, int required
) {
  if (!items) return js_mkerr_typed(js, JS_ERR_TYPE, "Illegal invocation");
  return js_mkerr(
    js, "Failed to execute '%s' on 'Storage': %d argument%s required", 
    method, required, required == 1 ? "" : "s"
  );
}

// sessionStorage.setItem(key, value)
static ant_value_t js_sessionstorage_setItem(ant_params_t) {
  collection_table_t *items = js_get_native(call_this, SESSION_STORAGE_NATIVE_TAG);
  if (!items || nargs < 2) return SessionStorage_Error(js, items, "setItem", 2);
  
  GC_ROOT_SCOPE(mark, js);
  ant_value_t key = js_template_to_string(js, args[0]);
  if (is_err(key)) return key;
  
  GC_ROOT_PIN(js, key);
  ant_value_t value = js_template_to_string(js, args[1]);
  if (is_err(value)) return value;
  
  GC_ROOT_PIN(js, value);
  if (!collections_map_store_cloned_entry(js, items, key, value)) return Ant_Error_CreateOutOfMemory(js);
  return Ant_Value_Undefined;
}

// sessionStorage.getItem(key)
static ant_value_t js_sessionstorage_getItem(ant_params_t) {
  collection_table_t *items = js_get_native(call_this, SESSION_STORAGE_NATIVE_TAG);
  if (!items || nargs < 1) return SessionStorage_Error(js, items, "getItem", 1);
  
  ant_value_t key = js_template_to_string(js, args[0]);
  if (is_err(key)) return key;
  
  map_entry_t *entry = Ant_Map_Find(js, items, key);
  return entry ? entry->value : Ant_Value_Null;
}

// sessionStorage.removeItem(key)
static ant_value_t js_sessionstorage_removeItem(ant_params_t) {
  collection_table_t *items = js_get_native(call_this, SESSION_STORAGE_NATIVE_TAG);
  if (!items || nargs < 1) return SessionStorage_Error(js, items, "removeItem", 1);
  
  ant_value_t key = js_template_to_string(js, args[0]);
  if (is_err(key)) return key;
  
  Ant_Map_Remove(js, items, key);
  return Ant_Value_Undefined;
}

// sessionStorage.clear()
static ant_value_t js_sessionstorage_clear(ant_params_t) {
  collection_table_t *items = js_get_native(call_this, SESSION_STORAGE_NATIVE_TAG);
  if (!items) return SessionStorage_Error(js, items, "clear", 0);
  
  Ant_Collection_Clear(items);
  return Ant_Value_Undefined;
}

// sessionStorage.key(index)
static ant_value_t js_sessionstorage_key(ant_params_t) {
  collection_table_t *items = js_get_native(call_this, SESSION_STORAGE_NATIVE_TAG);
  if (!items || nargs < 1) return SessionStorage_Error(js, items, "key", 1);
  
  double index = js_to_number(js, args[0]);
  if (Ant_Exception_Pending(js)) return Ant_Exception_Current(js);
  
  uint32_t skip = js_to_uint32(index), at = 0;
  for (map_entry_t *entry; (entry = collections_map_next(items, &at)); )
    if (skip-- == 0) return entry->key;
  
  return Ant_Value_Null;
}

// sessionStorage.length
static ant_value_t js_sessionstorage_length(ant_params_t) {
  collection_table_t *items = js_get_native(call_this, SESSION_STORAGE_NATIVE_TAG);
  return items ? Ant_Value_FromNumber(items->size) : SessionStorage_Error(js, items, "length", 0);
}

void init_sessionstorage_module(ant_t *js) {
  GC_ROOT_SCOPE(mark, js);
  ant_value_t storage_obj = Ant_Object_Create(js);
  GC_ROOT_PIN(js, storage_obj);
  
  collection_table_t *items = NULL;
  js_set_slot_wb(js, storage_obj, SLOT_DATA, collections_map_create(js, &items));
  js_set_native(storage_obj, items, SESSION_STORAGE_NATIVE_TAG);
  
  js_set(js, storage_obj, "setItem", Ant_Function_Create(js_sessionstorage_setItem));
  js_set(js, storage_obj, "getItem", Ant_Function_Create(js_sessionstorage_getItem));
  js_set(js, storage_obj, "removeItem", Ant_Function_Create(js_sessionstorage_removeItem));
  js_set(js, storage_obj, "clear", Ant_Function_Create(js_sessionstorage_clear));
  js_set(js, storage_obj, "key", Ant_Function_Create(js_sessionstorage_key));
  
  ant_value_t length_getter = Ant_Function_Create(js_sessionstorage_length);
  js_set_getter_desc(js, storage_obj, "length", 6, length_getter, 0);
  
  js_set_tostringtag(js, storage_obj, Ant_String_FromLiteral(js, "Storage"));
  js_set(js, js_glob(js), "sessionStorage", storage_obj);
}
