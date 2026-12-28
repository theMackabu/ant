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

static napi_external_entry_t *External_Find(ant_napi_state_t *state, ant_value_t object) {
  uint64_t id = 0;
  napi_external_entry_t *entry = NULL;

  if (state && Slot_ReadId(object, SLOT_NAPI_EXTERNAL_ID, &id))
    HASH_FIND_BYHASHVALUE(hh, state->externals, &id, sizeof(id), (unsigned)id, entry);

  return entry;
}

static napi_wrap_entry_t *Wrap_Find(ant_napi_state_t *state, ant_value_t object) {
  uint64_t id = 0;
  napi_wrap_entry_t *entry = NULL;

  if (state && Slot_ReadId(object, SLOT_NAPI_WRAP_ID, &id))
    HASH_FIND_BYHASHVALUE(hh, state->wraps, &id, sizeof(id), (unsigned)id, entry);

  return entry;
}

static napi_wrap_entry_t *Wrap_FindOrCreate(ant_napi_state_t *state, ant_value_t object) {
  napi_wrap_entry_t *entry = Wrap_Find(state, object);
  if (entry) return entry;

  entry = calloc(1, sizeof(*entry));
  if (!entry) return NULL;

  entry->id = state->wrap_next_id++;
  entry->object = object;
  HASH_ADD_BYHASHVALUE(hh, state->wraps, id, sizeof(entry->id), (unsigned)entry->id, entry);
  if (!state->young_wraps) state->young_wraps = entry;
  Slot_WriteId(object, SLOT_NAPI_WRAP_ID, entry->id);

  return entry;
}

static void Wrap_Unlink(ant_napi_state_t *state, napi_wrap_entry_t *entry) {
  if (state->young_wraps == entry) state->young_wraps = entry->hh.next;
  HASH_DEL(state->wraps, entry);
}

static void Wrap_ReleaseIfUnused(ant_napi_state_t *state, napi_wrap_entry_t *entry, ant_value_t object) {
  if (entry->has_wrap || entry->attached || entry->has_type_tag) return;
  Wrap_Unlink(state, entry);
  free(entry);
  js_set_slot(object, SLOT_NAPI_WRAP_ID, Ant_Value_Undefined);
}

static __attribute__((noinline)) void Finalizer_RunInGc(napi_finalizer_t *item) {
  napi_env env = item->env;
  ant_t *js = env->js;
  env->js = NULL;
  ANT_FOREIGN_CALL(js, ANT_FOREIGN_NATIVE, item->callback(env, item->data, item->hint));
  env->js = js;
  free(item);
}

static void Finalizer_Release(ant_napi_state_t *state, napi_finalizer_t *item) {
  if (!item->callback) {
    free(item);
    return;
  }
  if (__builtin_expect(item->env->finalizes_in_gc, 0) && state->js->gc_running) {
    Finalizer_RunInGc(item);
    return;
  }
  item->next = state->pending_finalizers;
  state->pending_finalizers = item;
}

static void External_Collect(ant_napi_state_t *state, napi_external_entry_t *entry) {
  if (state->young_externals == entry) state->young_externals = entry->hh.next;
  HASH_DEL(state->externals, entry);
  Finalizer_Release(state, &entry->finalizer);
}

static void Wrap_Collect(ant_napi_state_t *state, napi_wrap_entry_t *entry) {
  Wrap_Unlink(state, entry);
  napi_finalizer_t *attached = entry->attached;
  Finalizer_Release(state, &entry->finalizer);
  while (attached) {
    napi_finalizer_t *next = attached->next;
    Finalizer_Release(state, attached);
    attached = next;
  }
}

void Ant_Napi_SweepObjects(ant_napi_state_t *state, gc_weak_key_alive_fn alive) {
  ant_t *js = state->js;
  napi_external_entry_t *ext = js->gc.minor ? state->young_externals : state->externals;
  napi_wrap_entry_t *wrap = js->gc.minor ? state->young_wraps : state->wraps;
  state->young_externals = NULL;
  state->young_wraps = NULL;

  while (ext) {
    napi_external_entry_t *next = ext->hh.next;
    if (!alive(js, ext->object)) External_Collect(state, ext);
    ext = next;
  }
  while (wrap) {
    napi_wrap_entry_t *next = wrap->hh.next;
    if (!alive(js, wrap->object)) Wrap_Collect(state, wrap);
    wrap = next;
  }
}

void Ant_Napi_RunFinalizers(napi_finalizer_t *pending) {
  while (pending) {
    napi_finalizer_t *next = pending->next;
    Napi_CallFinalizer(pending->env, pending->callback, pending->data, pending->hint);
    free(pending);
    pending = next;
  }
}

void Ant_Napi_FinalizeObjects(ant_napi_state_t *state) {
  while (state->pending_finalizers || state->wraps || state->externals) {
    if (state->pending_finalizers) {
      napi_finalizer_t *pending = state->pending_finalizers;
      state->pending_finalizers = NULL;
      Ant_Napi_RunFinalizers(pending);
    } else if (state->wraps) Wrap_Collect(state, state->wraps);
    else External_Collect(state, state->externals);
  }
}

static napi_status Wrap_Finish(napi_env env, napi_value object, napi_ref *result) {
  if (result) return napi_create_reference(env, object, 0, result);
  return Napi_Ok(env);
}

bool Ant_Napi_IsExternal(ant_t *js, napi_value value) {
  return External_Find(js->napi, Napi_Decode(value)) != NULL;
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_create_external(
  napi_env env, void *data, node_api_basic_finalize finalize_cb, void *finalize_hint,
  napi_value *result
) {
  if (Napi_EnvMissing(env) || !result) return Napi_InvalidArg(env);
  if (env->js->destroying) return Napi_Closing(env);

  ant_napi_state_t *state = env->state;
  napi_external_entry_t *entry = calloc(1, sizeof(*entry));
  if (!entry) return Napi_OutOfMemory(env);

  ant_value_t object = Ant_Object_CreateBare(env->js);
  if (Napi_Failed(env, object)) {
    free(entry);
    return Ant_Napi_CapturePending(env, object);
  }
  entry->id = state->external_next_id++;
  entry->object = object;
  entry->finalizer = (napi_finalizer_t){ env, finalize_cb, data, finalize_hint, NULL };
  HASH_ADD_BYHASHVALUE(hh, state->externals, id, sizeof(entry->id), (unsigned)entry->id, entry);
  if (!state->young_externals) state->young_externals = entry;

  Slot_WriteId(object, SLOT_NAPI_EXTERNAL_ID, entry->id);

  *result = Ant_Napi_Pin(env, object);
  return Napi_Ok(env);
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_get_value_external(napi_env env, napi_value value, void **result) {
  if (Napi_EnvMissing(env) || !result) return Napi_InvalidArg(env);

  napi_external_entry_t *entry = External_Find(env->state, Napi_Decode(value));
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
  if (Napi_EnvMissing(env) || !is_object_type(object)) return Napi_InvalidArg(env);
  if (env->js->destroying) return Napi_Closing(env);

  napi_wrap_entry_t *entry = Wrap_FindOrCreate(env->state, object);
  if (!entry) return Napi_OutOfMemory(env);
  if (entry->has_wrap) return Napi_InvalidArg(env);
  napi_status status = Wrap_Finish(env, js_object, result);
  if (status != napi_ok) {
    Wrap_ReleaseIfUnused(env->state, entry, object);
    return status;
  }

  entry->finalizer = (napi_finalizer_t){ env, finalize_cb, native_object, finalize_hint, NULL };
  entry->has_wrap = true;

  return napi_ok;
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_unwrap(napi_env env, napi_value js_object, void **result) {
  if (Napi_EnvMissing(env) || !result) return Napi_InvalidArg(env);

  napi_wrap_entry_t *entry = Wrap_Find(env->state, Napi_Decode(js_object));
  if (!entry || !entry->has_wrap) return Ant_Napi_SetLastError(env, napi_invalid_arg, "object not wrapped");

  *result = entry->finalizer.data;
  return Napi_Ok(env);
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_remove_wrap(napi_env env, napi_value js_object, void **result) {
  if (Napi_EnvMissing(env)) return Napi_InvalidArg(env);

  ant_value_t object = Napi_Decode(js_object);
  napi_wrap_entry_t *entry = Wrap_Find(env->state, object);
  if (!entry || !entry->has_wrap) return Ant_Napi_SetLastError(env, napi_invalid_arg, "object not wrapped");

  if (result) *result = entry->finalizer.data;
  entry->finalizer = (napi_finalizer_t){0};
  entry->has_wrap = false;

  Wrap_ReleaseIfUnused(env->state, entry, object);
  return Napi_Ok(env);
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_add_finalizer(
  napi_env env, napi_value js_object, void *finalize_data, node_api_basic_finalize finalize_cb,
  void *finalize_hint, napi_ref *result
) {
  ant_value_t object = Napi_Decode(js_object);
  if (Napi_EnvMissing(env) || !is_object_type(object) || !finalize_cb) return Napi_InvalidArg(env);
  if (env->js->destroying) return Napi_Closing(env);

  napi_wrap_entry_t *entry = Wrap_FindOrCreate(env->state, object);
  if (!entry) return Napi_OutOfMemory(env);

  napi_finalizer_t *item = malloc(sizeof(*item));
  napi_status status = item ? Wrap_Finish(env, js_object, result) : Napi_OutOfMemory(env);
  if (status != napi_ok) {
    free(item);
    Wrap_ReleaseIfUnused(env->state, entry, object);
    return status;
  }
  *item = (napi_finalizer_t){
    .env = env, .callback = finalize_cb, .data = finalize_data, .hint = finalize_hint,
    .next = entry->attached,
  };
  entry->attached = item;
  return napi_ok;
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_type_tag_object(napi_env env, napi_value value, const napi_type_tag *type_tag) {
  ant_value_t object = Napi_Decode(value);
  if (Napi_EnvMissing(env) || !type_tag) return Napi_InvalidArg(env);
  if (!is_object_type(object)) return Napi_ObjectExpected(env);
  if (env->js->destroying) return Napi_Closing(env);

  napi_wrap_entry_t *entry = Wrap_FindOrCreate(env->state, object);
  if (!entry) return Napi_OutOfMemory(env);
  if (entry->has_type_tag) return Ant_Napi_SetLastError(env, napi_invalid_arg, "object already has a type tag");

  entry->type_tag = *type_tag;
  entry->has_type_tag = true;
  return Napi_Ok(env);
}

NAPI_EXTERN napi_status NAPI_CDECL
napi_check_object_type_tag(napi_env env, napi_value value, const napi_type_tag *type_tag, bool *result) {
  ant_value_t object = Napi_Decode(value);
  if (Napi_EnvMissing(env) || !type_tag || !result) return Napi_InvalidArg(env);
  if (!is_object_type(object)) return Napi_ObjectExpected(env);

  napi_wrap_entry_t *entry = Wrap_Find(env->state, object);
  *result = entry && entry->has_type_tag
    && entry->type_tag.lower == type_tag->lower
    && entry->type_tag.upper == type_tag->upper;
  return Napi_Ok(env);
}
