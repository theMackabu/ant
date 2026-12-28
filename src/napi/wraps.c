#include "napi_internal.h"
typedef struct napi_external_entry {
  napi_finalizer_t finalizer;
  uint64_t id;
  ant_value_t object;
  UT_hash_handle hh;
} napi_external_entry_t;

typedef struct napi_wrap_entry {
  napi_finalizer_t finalizer;
  uint64_t id;
  ant_value_t object;
  napi_finalizer_t *attached;
  bool has_wrap;
  bool has_type_tag;
  napi_type_tag type_tag;
  UT_hash_handle hh;
} napi_wrap_entry_t;

static_assert(offsetof(napi_external_entry_t, finalizer) == 0);
static_assert(offsetof(napi_wrap_entry_t, finalizer) == 0);

static bool Slot_ReadId(ant_value_t object, internal_slot_t slot, uint64_t *id) {
  if (!is_object_type(object)) return false;

  ant_value_t stored = js_get_slot(object, slot);
  if (vtype(stored) != kTypeNumber) return false;

  *id = (uint64_t)Ant_Value_AsNumberUnchecked(stored);
  return true;
}

static void Slot_WriteId(ant_value_t object, internal_slot_t slot, uint64_t id) {
  js_set_slot(object, slot, Ant_Value_FromNumber((double)id));
}

static napi_external_entry_t *External_Find(napi_env env, ant_value_t object) {
  uint64_t id = 0;
  napi_external_entry_t *entry = NULL;

  if (env && Slot_ReadId(object, SLOT_NAPI_EXTERNAL_ID, &id))
    HASH_FIND(hh, env->externals, &id, sizeof(id), entry);

  return entry;
}

static napi_wrap_entry_t *Wrap_Find(napi_env env, ant_value_t object) {
  uint64_t id = 0;
  napi_wrap_entry_t *entry = NULL;

  if (env && Slot_ReadId(object, SLOT_NAPI_WRAP_ID, &id))
    HASH_FIND(hh, env->wraps, &id, sizeof(id), entry);

  return entry;
}

static napi_wrap_entry_t *Wrap_FindOrCreate(napi_env env, ant_value_t object) {
  napi_wrap_entry_t *entry = Wrap_Find(env, object);
  if (entry) return entry;

  entry = calloc(1, sizeof(*entry));
  if (!entry) return NULL;

  entry->id = env->wrap_next_id++;
  entry->object = object;
  HASH_ADD(hh, env->wraps, id, sizeof(entry->id), entry);
  if (!env->young_wraps) env->young_wraps = entry;
  Slot_WriteId(object, SLOT_NAPI_WRAP_ID, entry->id);

  return entry;
}

static void Wrap_Unlink(napi_env env, napi_wrap_entry_t *entry) {
  if (env->young_wraps == entry) env->young_wraps = entry->hh.next;
  HASH_DEL(env->wraps, entry);
}

static void Wrap_ReleaseIfUnused(napi_env env, napi_wrap_entry_t *entry, ant_value_t object) {
  if (entry->has_wrap || entry->attached || entry->has_type_tag) return;
  Wrap_Unlink(env, entry);
  free(entry);
  js_set_slot(object, SLOT_NAPI_WRAP_ID, Ant_Value_Undefined);
}

static void Finalizer_Queue(napi_env env, napi_finalizer_t *item) {
  if (!item->callback) {
    free(item);
    return;
  }
  item->next = env->pending_finalizers;
  env->pending_finalizers = item;
}

static void External_Collect(napi_env env, napi_external_entry_t *entry) {
  if (env->young_externals == entry) env->young_externals = entry->hh.next;
  HASH_DEL(env->externals, entry);
  Finalizer_Queue(env, &entry->finalizer);
}

static void Wrap_Collect(napi_env env, napi_wrap_entry_t *entry) {
  Wrap_Unlink(env, entry);
  napi_finalizer_t *attached = entry->attached;
  Finalizer_Queue(env, &entry->finalizer);
  while (attached) {
    napi_finalizer_t *next = attached->next;
    Finalizer_Queue(env, attached);
    attached = next;
  }
}

void Ant_Napi_SweepObjects(napi_env env, gc_weak_key_alive_fn alive) {
  ant_t *js = env->js;
  napi_external_entry_t *ext = js->gc.minor ? env->young_externals : env->externals;
  napi_wrap_entry_t *wrap = js->gc.minor ? env->young_wraps : env->wraps;
  env->young_externals = NULL;
  env->young_wraps = NULL;

  while (ext) {
    napi_external_entry_t *next = ext->hh.next;
    if (!alive(js, ext->object)) External_Collect(env, ext);
    ext = next;
  }
  while (wrap) {
    napi_wrap_entry_t *next = wrap->hh.next;
    if (!alive(js, wrap->object)) Wrap_Collect(env, wrap);
    wrap = next;
  }
}

void Ant_Napi_RunFinalizers(napi_env env, napi_finalizer_t *pending) {
  while (pending) {
    napi_finalizer_t *next = pending->next;
    NAPI_CALL_ADDON(env, pending->callback, env, pending->data, pending->hint);
    Ant_Napi_SettleFinalizer(env);
    free(pending);
    pending = next;
  }
}

void Ant_Napi_FinishObjects(napi_env env) {
  while (env->pending_finalizers || env->wraps || env->externals) {
    if (env->pending_finalizers) {
      napi_finalizer_t *pending = env->pending_finalizers;
      env->pending_finalizers = NULL;
      Ant_Napi_RunFinalizers(env, pending);
    } else if (env->wraps) Wrap_Collect(env, env->wraps);
    else External_Collect(env, env->externals);
  }
}

static napi_status Wrap_Finish(napi_env env, napi_value object, napi_ref *result) {
  if (result) return napi_create_reference(env, object, 0, result);
  return Napi_Ok(env);
}

bool Ant_Napi_IsExternal(ant_t *js, napi_value value) {
  return External_Find(js->napi_env, Napi_Decode(value)) != NULL;
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_create_external(
  napi_env env, void *data, node_api_basic_finalize finalize_cb, void *finalize_hint,
  napi_value *result
) {
  if (!env || !env->js || !result) return Napi_InvalidArg(env);
  napi_status status = Ant_Napi_PrepareFinalizer(env, finalize_cb);
  if (status != napi_ok) return status;

  napi_external_entry_t *entry = calloc(1, sizeof(*entry));
  if (!entry) return Napi_OutOfMemory(env);

  ant_value_t object = Ant_Object_CreateBare(env->js);
  if (Napi_Failed(env, object)) {
    free(entry);
    return Ant_Napi_CapturePending(env, object);
  }
  entry->id = env->external_next_id++;
  entry->object = object;
  entry->finalizer = (napi_finalizer_t){ finalize_cb, data, finalize_hint, NULL };
  HASH_ADD(hh, env->externals, id, sizeof(entry->id), entry);
  if (!env->young_externals) env->young_externals = entry;

  Slot_WriteId(object, SLOT_NAPI_EXTERNAL_ID, entry->id);

  *result = Ant_Napi_Pin(env, object);
  return Napi_Ok(env);
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_get_value_external(napi_env env, napi_value value, void **result) {
  if (!env || !env->js || !result) return Napi_InvalidArg(env);

  napi_external_entry_t *entry = External_Find(env, Napi_Decode(value));
  if (!entry) return Ant_Napi_SetLastError(env, napi_invalid_arg, "not an external");

  *result = entry->finalizer.data;
  return Napi_Ok(env);
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_wrap(
  napi_env env, napi_value js_object, void *native_object, node_api_basic_finalize finalize_cb,
  void *finalize_hint, napi_ref *result
) {
  ant_value_t object = Napi_Decode(js_object);
  if (!env || !env->js || !is_object_type(object)) return Napi_InvalidArg(env);
  napi_status status = Ant_Napi_PrepareFinalizer(env, finalize_cb);
  if (status != napi_ok) return status;

  napi_wrap_entry_t *entry = Wrap_FindOrCreate(env, object);
  if (!entry) return Napi_OutOfMemory(env);
  if (entry->has_wrap) return Napi_InvalidArg(env);
  status = Wrap_Finish(env, js_object, result);
  if (status != napi_ok) {
    Wrap_ReleaseIfUnused(env, entry, object);
    return status;
  }

  entry->finalizer = (napi_finalizer_t){ finalize_cb, native_object, finalize_hint, NULL };
  entry->has_wrap = true;

  return napi_ok;
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_unwrap(napi_env env, napi_value js_object, void **result) {
  if (!env || !env->js || !result) return Napi_InvalidArg(env);

  napi_wrap_entry_t *entry = Wrap_Find(env, Napi_Decode(js_object));
  if (!entry || !entry->has_wrap) return Ant_Napi_SetLastError(env, napi_invalid_arg, "object not wrapped");

  *result = entry->finalizer.data;
  return Napi_Ok(env);
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_remove_wrap(napi_env env, napi_value js_object, void **result) {
  if (!env || !env->js) return Napi_InvalidArg(env);

  ant_value_t object = Napi_Decode(js_object);
  napi_wrap_entry_t *entry = Wrap_Find(env, object);
  if (!entry || !entry->has_wrap) return Ant_Napi_SetLastError(env, napi_invalid_arg, "object not wrapped");

  if (result) *result = entry->finalizer.data;
  entry->finalizer = (napi_finalizer_t){0};
  entry->has_wrap = false;

  Wrap_ReleaseIfUnused(env, entry, object);
  return Napi_Ok(env);
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_add_finalizer(
  napi_env env, napi_value js_object, void *finalize_data, node_api_basic_finalize finalize_cb,
  void *finalize_hint, napi_ref *result
) {
  ant_value_t object = Napi_Decode(js_object);
  if (!env || !env->js || !is_object_type(object) || !finalize_cb) return Napi_InvalidArg(env);
  napi_status status = Ant_Napi_PrepareFinalizer(env, finalize_cb);
  if (status != napi_ok) return status;

  napi_wrap_entry_t *entry = Wrap_FindOrCreate(env, object);
  if (!entry) return Napi_OutOfMemory(env);

  napi_finalizer_t *item = malloc(sizeof(*item));
  status = item ? Wrap_Finish(env, js_object, result) : Napi_OutOfMemory(env);
  if (status != napi_ok) {
    free(item);
    Wrap_ReleaseIfUnused(env, entry, object);
    return status;
  }
  *item = (napi_finalizer_t){
    .callback = finalize_cb, .data = finalize_data, .hint = finalize_hint,
    .next = entry->attached,
  };
  entry->attached = item;
  return napi_ok;
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_type_tag_object(napi_env env, napi_value value, const napi_type_tag *type_tag) {
  ant_value_t object = Napi_Decode(value);
  if (!env || !env->js || !type_tag) return Napi_InvalidArg(env);
  if (!is_object_type(object)) return Napi_ObjectExpected(env);
  if (env->js->destroying) return Napi_Closing(env);

  napi_wrap_entry_t *entry = Wrap_FindOrCreate(env, object);
  if (!entry) return Napi_OutOfMemory(env);
  if (entry->has_type_tag) return Ant_Napi_SetLastError(env, napi_invalid_arg, "object already has a type tag");

  entry->type_tag = *type_tag;
  entry->has_type_tag = true;
  return Napi_Ok(env);
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_check_object_type_tag(napi_env env, napi_value value, const napi_type_tag *type_tag, bool *result) {
  ant_value_t object = Napi_Decode(value);
  if (!env || !env->js || !type_tag || !result) return Napi_InvalidArg(env);
  if (!is_object_type(object)) return Napi_ObjectExpected(env);

  napi_wrap_entry_t *entry = Wrap_Find(env, object);
  *result = entry && entry->has_type_tag
    && entry->type_tag.lower == type_tag->lower
    && entry->type_tag.upper == type_tag->upper;
  return Napi_Ok(env);
}
