// TODO: cleanup and split

#pragma once

#include "gc.h"
#include "gc/roots.h"

#include "utf8.h"
#include "shapes.h"
#include "cfunc.h"
#include "protectors.h"
#include "props.h"

#include "modules/regex.h"
#include "modules/buffer.h"
#include "modules/symbol.h"
#include "silver/engine.h"
#include "silver/feedback.h"

#include <math.h>
#include <stdlib.h>

#define SV_PRIM_NEG_ALIGN_BITS 3u
#define SV_PRIM_NEG_AUX_SHIFT  17u

static_assert(
  (SV_GF_IC_AUX_ALL_MASK >> SV_PRIM_NEG_AUX_SHIFT) == 0,
  "gf aux bits overlap the packed shape; raise SV_PRIM_NEG_AUX_SHIFT"
);

static_assert(
  _Alignof(max_align_t) >= (1u << SV_PRIM_NEG_ALIGN_BITS),
  "shapes are calloc'd; packing drops SV_PRIM_NEG_ALIGN_BITS low bits and "
  "relies on allocator alignment to make them zero"
);

static inline ant_value_t sv_key_to_property_key(ant_t *js, ant_value_t key) {
  if (vtype(key) == kTypeSymbol) return key;

  ant_value_t prim = is_object_type(key) ? js_to_primitive(js, key, 1) : key;
  if (is_err(prim)) return prim;
  if (vtype(prim) == kTypeSymbol) return prim;

  return js_tostring_val(js, prim);
}

static inline ant_value_t sv_key_to_propstr(ant_t *js, ant_value_t key) {
  return coerce_to_str(js, key);
}

static inline js_error_site_t sv_error_site_at(sv_func_t *func, uint8_t *ip) {
  return js_error_site_from_bc(func, func && ip ? (int)(ip - func->code) : -1);
}

static inline ant_value_t sv_mk_nullish_read_error_by_key(
  ant_t *js, const js_error_site_t *site, ant_value_t obj, ant_value_t key
) {
  uint8_t ot = vtype(obj);
  ant_value_t key_str = sv_key_to_propstr(js, key);

  if (!is_err(key_str) && vtype(key_str) == kTypeString) {
    GC_ROOT_SAVE(root_mark, js);
    GC_ROOT_PIN(js, key_str);
    
    ant_offset_t klen = 0;
    ant_offset_t koff = vstr(js, key_str, &klen);
    const char *kptr = (const char *)(uintptr_t)(koff);
    
    ant_value_t err = js_mkerr_typed_at(site, js, JS_ERR_TYPE,
      "Cannot read properties of %s (reading '%.*s')",
      ot == kTypeNull ? "null" : "undefined", (int)klen, kptr
    );
    
    GC_ROOT_RESTORE(js, root_mark);
    return err;
  }

  return js_mkerr_typed_at(site, js, JS_ERR_TYPE,
    "Cannot read properties of %s",
    ot == kTypeNull ? "null" : "undefined"
  );
}

static inline ant_object_t *sv_array_obj_ptr(ant_value_t obj) {
  if (!is_object_type(obj)) return NULL;
  ant_object_t *ptr = js_obj_ptr(js_as_obj(obj));
  return (ptr && ptr->type_tag == kTypeArray) ? ptr : NULL;
}

static inline bool sv_array_proto_owns_key(const ant_object_t *ptr, const char *interned) {
  if (ptr->type_tag != kTypeArray) return false;
  char c = interned[0];
  return (c >= '0' && c <= '9') || (c == 'l' && strcmp(interned, "length") == 0);
}

static inline bool sv_try_get_shape_data_prop(
  ant_t *js,
  ant_object_t *ptr,
  const char *interned,
  ant_value_t *out,
  bool *should_fallback
) {
  if (!ptr) {
    *should_fallback = true;
    return false;
  }
  if (ptr->flags.is_exotic) {
    *should_fallback = true;
    return false;
  }
  if (!ptr->shape) return false;

  int32_t slot = ant_shape_lookup_interned(ptr->shape, interned);
  if (slot < 0) return false;

  uint32_t idx = (uint32_t)slot;
  const ant_shape_prop_t *prop = ant_shape_prop_at(ptr->shape, idx);
  if (!prop) {
    *out = Ant_Value_Undefined;
    return true;
  }
  if (prop->has_getter || prop->has_setter) {
    *should_fallback = true;
    return false;
  }

  *out = (idx < ptr->prop_count) ? ant_object_prop_get_unchecked(ptr, idx) : Ant_Value_Undefined;
  
  return true;
}

static inline bool sv_same_obj_identity(ant_value_t a, ant_value_t b) {
  if (!is_object_type(a) || !is_object_type(b)) return false;
  return vdata(js_as_obj(a)) == vdata(js_as_obj(b));
}

static inline ant_value_t sv_obj_proto_or_null(ant_value_t v) {
  if (!is_object_type(v)) return Ant_Value_Null;
  ant_object_t *ptr = js_obj_ptr(js_as_obj(v));
  if (!ptr) return Ant_Value_Null;
  return is_object_type(ant_object_proto(ptr)) ? ant_object_proto(ptr) : Ant_Value_Null;
}

typedef struct {
  int depth;
  bool overflow;
  ant_value_t fast;
} sv_proto_guard_t;

static inline void sv_proto_guard_init(sv_proto_guard_t *g) {
  g->depth = 0;
  g->overflow = false;
  g->fast = Ant_Value_Null;
}

static inline bool sv_proto_guard_hit_cycle(sv_proto_guard_t *g, ant_value_t cur) {
  if (!g->overflow) {
    if (++g->depth < MAX_PROTO_CHAIN_DEPTH) return false;
    g->overflow = true;
    g->fast = cur;
  }

  g->fast = sv_obj_proto_or_null(g->fast);
  g->fast = sv_obj_proto_or_null(g->fast);
  return sv_same_obj_identity(cur, g->fast);
}

static inline void sv_ic_set_shape_ref(
  ant_t *js, sv_ic_entry_t *ic, ant_shape_t **slot, sv_ic_flags_t mask, ant_shape_t *shape
) {
  if (shape && ant_shape_is_dictionary(shape)) shape = NULL;
  if (!ic || !slot || *slot == shape) return;
  
  if ((ic->shape_ref_mask & mask) == 0) {
    if (!shape) return;
    if (!(ic->shape_ref_mask & SV_IC_UNIT_OWNED) && !sv_ic_shape_ref_register(js, slot)) return;
    ic->shape_ref_mask |= mask;
  }

  if (shape) ant_shape_retain(shape);
  if (*slot) ant_shape_release(*slot);
  *slot = shape;
  
}

static inline void sv_ic_set_cached_shape(ant_t *js, sv_ic_entry_t *ic, ant_shape_t *shape) {
  sv_ic_set_shape_ref(js, ic, &ic->cached_shape, SV_IC_SHAPE_REF_CACHED, shape);
}

#ifdef ANT_WASM_EMBED
static inline uint32_t sv_gf_ic_proto_id(const sv_ic_entry_t *ic) {
  return ic->wasm32_proto_identity;
}

static inline void sv_gf_ic_set_proto_id(sv_ic_entry_t *ic, uint32_t id) {
  ic->wasm32_proto_identity = id;
}
#else
#define SV_GF_IC_PROTO_ID_MASK \
  ((uintptr_t)UINT32_MAX << SV_GF_IC_PROTO_ID_SHIFT)

static_assert(
  UINTPTR_MAX > UINT32_MAX,
  "property IC prototype identities require a 64-bit uintptr_t"
);

static inline uint32_t sv_gf_ic_proto_id(const sv_ic_entry_t *ic) {
  return (uint32_t)(ic->cached_aux >> SV_GF_IC_PROTO_ID_SHIFT);
}

static inline void sv_gf_ic_set_proto_id(sv_ic_entry_t *ic, uint32_t id) {
  ic->cached_aux = (ic->cached_aux & ~SV_GF_IC_PROTO_ID_MASK) |
    ((uintptr_t)id << SV_GF_IC_PROTO_ID_SHIFT);
}
#endif

static inline uint32_t sv_ic_object_identity(ant_t *js, ant_object_t *obj) {
  if (!js || !obj) return 0;
  if (obj->ic_identity != 0) return obj->ic_identity;

  uint32_t id = js->ic.next_object_identity;
  if (__builtin_expect(id >= SV_IC_IDENTITY_MAX, 0)) {
    ant_ic_epoch_bump(js);
    sv_ic_identities_reset(js);
    id = 0;
  }
  
  js->ic.next_object_identity = ++id;
  obj->ic_identity = id;
  
  return id;
}

static inline bool sv_gf_read_slot(
  ant_object_t *source, uint32_t index, const char *key, ant_value_t *out, ant_value_t *getter_out
) {
  if (index >= source->prop_count) return false;
  const ant_shape_prop_t *prop = ant_shape_prop_at(source->shape, index);
  if (!prop || prop->type != ANT_SHAPE_KEY_STRING || prop->key.interned != key) return false;
  
  if (prop->has_getter || prop->has_setter) {
    if (!getter_out || !prop->has_getter || !is_callable(prop->getter)) return false;
    *getter_out = prop->getter;
    return true;
  }
  
  *out = ant_object_prop_get_unchecked(source, index);
  return true;
}

static inline bool sv_absence_cacheable_holder(ant_value_t value, const ant_object_t *ptr) {
  uint8_t type = vtype(value);
  if (__builtin_expect(type == kTypeObject, 1)) return ptr->type_tag == kTypeObject;
  return type == kTypeFunction && ptr->type_tag == kTypeObject;
}

static inline bool sv_absence_cacheable_receiver(ant_value_t obj, const ant_object_t *ptr, const sv_atom_t *a) {
  uint8_t type = vtype(obj);
  if (__builtin_expect(type == kTypeObject, 1)) return ptr->type_tag == kTypeObject;
  if (type != kTypeFunction || ptr->type_tag != kTypeObject) return false;
  return !(a->len == 4 && memcmp(a->str, "meta", 4) == 0);
}

static inline bool sv_ic_try_get_hit(
  ant_t *js, sv_ic_entry_t *ic, ant_value_t obj, ant_object_t *receiver, 
  sv_atom_t *a, ant_value_t *out, ant_value_t *getter_out
) {
  if (!ic || !receiver) return false;
  if (ic->epoch != js->ic.epoch) return false;
  if (ic->cached_shape != receiver->shape) return false;

  ant_value_t receiver_proto = ant_object_proto(receiver);
  if (ic->get_kind == SV_GF_IC_MISSING) {
    if (!sv_absence_cacheable_receiver(obj, receiver, a) || receiver->flags.is_exotic ||
      !receiver->shape || receiver_proto != ic->guard.receiver_proto) return false;
    
    if (is_object_type(receiver_proto)) {
      ant_object_t *proto = js_obj_ptr(js_as_obj(receiver_proto));
      if (!proto || proto->ic_identity != sv_gf_ic_proto_id(ic)) return false;
    } else if (vtype(receiver_proto) != kTypeNull) return false;
    
    *out = Ant_Value_Undefined;
    return true;
  }

  ant_object_t *source;
  
  if (sv_gf_kind_is_own(ic->get_kind)) source = receiver;
  else if (sv_gf_kind_is_proto(ic->get_kind)) {
    if (receiver_proto != ic->guard.receiver_proto) return false;
    if (!is_object_type(receiver_proto)) return false;
    
    ant_object_t *proto = js_obj_ptr(js_as_obj(receiver_proto));
    if (!proto || proto->ic_identity != sv_gf_ic_proto_id(ic)) return false;
    
    source = ic->cached_holder;
    if (!source || source->flags.is_exotic || !source->shape) return false;
  } else return false;
  
  return sv_gf_read_slot(source, ic->cached_index, a->str, out, getter_out);
}

static inline int sv_gf_poly_find(
  ant_t *js, const sv_gf_poly_t *poly,
  ant_object_t *receiver,
  const char *interned,
  ant_value_t *out,
  ant_value_t *getter_out
) {
  if (!receiver->shape) return -1;
  for (unsigned i = 0; i < SV_GF_POLY_WAYS; i++) {
    const sv_gf_poly_entry_t *e = &poly->entries[i];
    if (e->shape != receiver->shape || e->epoch != js->ic.epoch) continue;

    ant_object_t *source = receiver;
    if (sv_gf_kind_is_proto(e->kind)) {
      ant_value_t receiver_proto = ant_object_proto(receiver);
      if (receiver_proto != e->receiver_proto || !is_object_type(receiver_proto)) continue;
      ant_object_t *proto = js_obj_ptr(js_as_obj(receiver_proto));
      if (!proto || proto->ic_identity != e->proto_id) continue;
      source = e->holder;
      if (!source || source->flags.is_exotic || !source->shape) continue;
    } else if (!sv_gf_kind_is_own(e->kind)) continue;

    if (sv_gf_read_slot(source, e->index, interned, out, getter_out)) return (int)i;
  }
  
  return -1;
}

static inline void sv_gf_poly_promote(sv_ic_entry_t *ic, sv_gf_poly_t *poly, int index) {
  if (!(ic->shape_ref_mask & SV_IC_SHAPE_REF_CACHED)) return;
  sv_gf_poly_entry_t *e = &poly->entries[index];
  
  sv_gf_poly_entry_t old = {
    .shape = ic->cached_shape, .receiver_proto = ic->guard.receiver_proto,
    .holder = ic->cached_holder, .index = ic->cached_index,
    .proto_id = sv_gf_ic_proto_id(ic), .epoch = ic->epoch, .kind = ic->get_kind,
  };
  
  ic->cached_shape = e->shape;
  ic->guard.receiver_proto = e->receiver_proto;
  ic->cached_holder = e->holder;
  ic->cached_index = e->index;
  
  sv_gf_ic_set_proto_id(ic, e->proto_id);
  ic->epoch = e->epoch;
  ic->get_kind = e->kind;
  *e = old;
}

static inline uint32_t sv_gf_mega_primary_hash(const ant_shape_t *shape, ant_value_t proto, const char *key) {
  uintptr_t h = ((uintptr_t)shape >> SV_GF_MEGA_SHAPE_SHIFT) ^
    ((uintptr_t)key >> SV_GF_MEGA_KEY_SHIFT) ^ ((uintptr_t)proto >> SV_GF_MEGA_PROTO_SHIFT);
  return (uint32_t)((h ^ (h >> SV_GF_MEGA_MIX_SHIFT)) & (SV_GF_MEGA_PRIMARY - 1));
}

static inline uint32_t sv_gf_mega_secondary_hash(const ant_shape_t *shape, ant_value_t proto, const char *key) {
  uintptr_t h = (uintptr_t)shape + (uintptr_t)key + ((uintptr_t)proto >> 3);
  return (uint32_t)((h + (h >> 10)) & (SV_GF_MEGA_SECONDARY - 1));
}

static inline sv_get_field_ic_kind_t sv_gf_kind_for(const ant_object_t *receiver, const ant_object_t *holder, bool accessor) {
  if (!holder) return SV_GF_IC_MISSING;
  if (holder == receiver) return accessor ? SV_GF_IC_OWN_GETTER : SV_GF_IC_OWN;
  return accessor ? SV_GF_IC_PROTO_GETTER : SV_GF_IC_PROTOTYPE;
}

static inline uint32_t sv_gf_proto_id_for(ant_t *js, const ant_object_t *receiver, sv_get_field_ic_kind_t kind) {
  ant_value_t receiver_proto = ant_object_proto(receiver);
  return sv_gf_kind_is_own(kind) || !is_object_type(receiver_proto)
    ? 0 : sv_ic_object_identity(js, js_obj_ptr(js_as_obj(receiver_proto)));
}

static inline int sv_gf_mega_entry_kind(
  ant_t *js, const sv_gf_mega_entry_t *e, ant_object_t *receiver, const char *key
) {
  ant_value_t receiver_proto = ant_object_proto(receiver);
  if (
    e->shape != receiver->shape || e->key != key || 
    e->epoch != js->ic.epoch || e->receiver_proto != receiver_proto
  ) return -1;
  
  if (sv_gf_kind_is_own(e->kind)) return e->kind;
  if (!sv_gf_kind_is_proto(e->kind) && e->kind != SV_GF_IC_MISSING) return -1;
  if (vtype(receiver_proto) == kTypeNull) return e->kind == SV_GF_IC_MISSING ? SV_GF_IC_MISSING : -1;
  if (!is_object_type(receiver_proto)) return -1;
  
  ant_object_t *proto = js_obj_ptr(js_as_obj(receiver_proto));
  if (!proto || proto->ic_identity != e->proto_id) return -1;
  if (e->kind == SV_GF_IC_MISSING) return SV_GF_IC_MISSING;
  
  return e->holder && !e->holder->flags.is_exotic && e->holder->shape ? e->kind : -1;
}

static inline const sv_gf_mega_entry_t *sv_gf_mega_lookup(
  ant_t *js, const sv_gf_mega_cache_t *cache, ant_object_t *receiver, const char *key, int *kind
) {
  ant_value_t receiver_proto = ant_object_proto(receiver);
  const sv_gf_mega_entry_t *e = &cache->primary[sv_gf_mega_primary_hash(receiver->shape, receiver_proto, key)];
  if ((*kind = sv_gf_mega_entry_kind(js, e, receiver, key)) >= 0) return e;
  e = &cache->secondary[sv_gf_mega_secondary_hash(receiver->shape, receiver_proto, key)];
  return (*kind = sv_gf_mega_entry_kind(js, e, receiver, key)) >= 0 ? e : NULL;
}

static inline bool sv_gf_mega_find(
  ant_t *js, ant_object_t *receiver, const char *key, ant_value_t *out, ant_value_t *getter_out
) {
  sv_gf_mega_cache_t *cache = js->ic.gf_mega;
  if (!cache || !receiver->shape) return false;
  
  int kind = -1;
  const sv_gf_mega_entry_t *e = sv_gf_mega_lookup(js, cache, receiver, key, &kind);
  if (!e || kind < 0 || kind == SV_GF_IC_MISSING) return false;
  
  ant_object_t *source = sv_gf_kind_is_own((sv_get_field_ic_kind_t)kind) ? receiver : e->holder;
  return sv_gf_read_slot(source, e->index, key, out, getter_out);
}

__attribute__((noinline)) void sv_gf_mega_store_in(
  ant_t *js, sv_gf_mega_cache_t *cache, ant_object_t *receiver, 
  const char *key, ant_object_t *holder, uint32_t index, bool accessor
);

static inline void sv_gf_mega_store(
  ant_t *js, ant_object_t *receiver, const char *key, 
  ant_object_t *holder, uint32_t index, bool accessor
) {
  sv_gf_mega_store_in(js, sv_gf_mega_ensure(js), receiver, key, holder, index, accessor);
}

static constexpr uint32_t SV_GF_POLY_MEGA_KEPT = 2 * SV_GF_POLY_WAYS;

__attribute__((noinline, cold)) void sv_gf_poly_keep(
  ant_t *js, sv_ic_entry_t *ic, const sv_gf_poly_entry_t *keep
);

static inline bool sv_field_can_cache_absence(const char *interned) {
  const char c = interned[0];
  return !(c >= '0' && c <= '9');
}

static inline bool sv_ic_numeric_exotic(const ant_object_t *ptr) {
  const ant_exotic_ops_t *ops = ant_object_exotic_ops(ptr);
  return ptr->flags.is_exotic && ops && ops->keys == ANT_EXOTIC_KEYS_NUMERIC;
}

static inline bool sv_ic_exotic_admits(const ant_object_t *ptr, const sv_atom_t *a) {
  return sv_ic_numeric_exotic(ptr) && !a->maybe_numeric;
}

typedef enum {
  SV_PROBE_CACHE_MISS     = 1u << 0,
  SV_PROBE_ADMIT_RECEIVER = 1u << 1,
  SV_PROBE_ACCESSORS      = 1u << 2,
} sv_probe_flags_t;

typedef struct {
  ant_object_t *holder;
  ant_value_t value;
  uint32_t index;
  bool accessor;
} sv_probe_hit_t;

static inline __attribute__((always_inline)) bool sv_ic_probe_get_chain(
  ant_value_t obj, const char *interned, unsigned flags, sv_probe_hit_t *hit
) {
  bool cache_miss = (flags & SV_PROBE_CACHE_MISS) != 0;
  bool admit_receiver = (flags & SV_PROBE_ADMIT_RECEIVER) != 0;
  hit->accessor = false;
  
  ant_value_t cur = obj;
  sv_proto_guard_t guard;
  sv_proto_guard_init(&guard);
  while (is_object_type(cur)) {
    ant_object_t *ptr = js_obj_ptr(js_as_obj(cur));
    if (!ptr || (ptr->flags.is_exotic && !(admit_receiver && cur == obj))) return false;
    if (cur != obj && sv_array_proto_owns_key(ptr, interned)) return false;
    cache_miss = cache_miss && sv_absence_cacheable_holder(cur, ptr);
    
    if (!ptr->shape) {
      if (cur != obj) ant_object_guard_absence(ptr);
      ant_value_t next = ant_object_proto(ptr);
      if (!is_object_type(next)) { cur = next; break; }
      cur = next;
      if (sv_proto_guard_hit_cycle(&guard, cur)) break;
      continue;
    }

    int32_t slot = ant_shape_lookup_interned(ptr->shape, interned);
    if (slot < 0) {
      if (cur != obj) ant_object_guard_absence(ptr);
      ant_value_t next = ant_object_proto(ptr);
      if (!is_object_type(next)) { cur = next; break; }
      cur = next;
      if (sv_proto_guard_hit_cycle(&guard, cur)) break;
      continue;
    }

    uint32_t idx = (uint32_t)slot;
    const ant_shape_prop_t *prop = ant_shape_prop_at(ptr->shape, idx);
    if (!prop) return false;
    
    if (prop->has_getter || prop->has_setter) {
      if (!(flags & SV_PROBE_ACCESSORS) || !prop->has_getter || !is_callable(prop->getter) ||
        js_is_symbol_description_getter(prop->getter)) return false;
      *hit = (sv_probe_hit_t){ .holder = ptr, .value = prop->getter, .index = idx, .accessor = true };
      return true;
    }

    ant_value_t value = idx < ptr->prop_count ? ant_object_prop_get_unchecked(ptr, idx) : Ant_Value_Undefined;
    *hit = (sv_probe_hit_t){ .holder = ptr, .value = value, .index = idx };
    return true;
  }

  if (cache_miss && vtype(cur) == kTypeNull) {
    *hit = (sv_probe_hit_t){ .holder = NULL, .value = Ant_Value_Undefined };
    return true;
  }
  
  return false;
}

static inline bool sv_try_get_data_prop_chain_no_effect(
  ant_t *js,
  ant_value_t obj,
  const char *interned,
  ant_value_t *out
) {
  if (!interned || !out || !is_object_type(obj)) return false;
  bool can_miss = sv_field_can_cache_absence(interned);
  
  ant_value_t cur = obj;
  sv_proto_guard_t guard;
  sv_proto_guard_init(&guard);
  
  while (is_object_type(cur)) {
    ant_object_t *ptr = js_obj_ptr(js_as_obj(cur));
    bool should_fallback = false;
    
    if (sv_try_get_shape_data_prop(js, ptr, interned, out, &should_fallback)) return true;
    if (should_fallback) return false;
    
    can_miss = can_miss && vtype(cur) == kTypeObject && ptr->type_tag == kTypeObject;
    cur = ant_object_proto(ptr);
    
    if (!is_object_type(cur)) {
      if (!can_miss || vtype(cur) != kTypeNull) return false;
      *out = Ant_Value_Undefined;
      return true;
    }
    
    if (sv_proto_guard_hit_cycle(&guard, cur)) return false;
  }

  return false;
}

static inline bool sv_try_get_data_prop_no_effect_interned(
  ant_t *js,
  ant_value_t obj,
  const char *interned,
  size_t len,
  ant_value_t *out
) {
  if (!interned || !out) return false;

  uint8_t t = vtype(obj);
  if (is_length_key(interned, len)) {
    if (t == kTypeString) {
      *out = Ant_Value_FromNumber((double)str_utf16_len(js, obj));
      return true;
    }
    if (t == kTypeObject) {
      ant_value_t primitive = js_get_slot(obj, SLOT_PRIMITIVE);
      if (vtype(primitive) == kTypeString) {
        *out = Ant_Value_FromNumber((double)str_utf16_len(js, primitive));
        return true;
      }
    }
    if (t == kTypeArray) {
      ant_object_t *ptr = js_obj_ptr(js_as_obj(obj));
      if (!ptr || ptr->flags.is_exotic) return false;
      if (!ptr->flags.arguments_object) {
        *out = Ant_Value_FromNumber((double)js_arr_len(js, js_as_obj(obj)));
        return true;
      }
    }
  }

  if (is_object_type(obj))
    return sv_try_get_data_prop_chain_no_effect(js, obj, interned, out);

  switch (t) {
    case kTypeString:
    case kTypeNumber:
    case kTypeBool:
    case kTypeBigInt:
    case kTypeSymbol: {
      ant_value_t proto = js_primitive_prototype(js, t);
      return sv_try_get_data_prop_chain_no_effect(js, proto, interned, out);
    }
    default: return false;
  }
}

static inline bool sv_try_get_data_prop_no_effect(
  ant_t *js,
  ant_value_t obj,
  const char *str,
  size_t len,
  ant_value_t *out
) {
  if (!str || !out) return false;
  const char *interned = intern_find(js, str, len);
  if (!interned) return false;
  return sv_try_get_data_prop_no_effect_interned(js, obj, interned, len, out);
}

static inline void sv_ic_guard_absent_prefix(
  ant_value_t start,
  const ant_object_t *holder
) {
  ant_value_t cur = start;
  sv_proto_guard_t guard;
  sv_proto_guard_init(&guard);

  while (is_object_type(cur)) {
    ant_object_t *ptr = js_obj_ptr(js_as_obj(cur));
    if (!ptr || ptr == holder) return;
    ant_object_guard_absence(ptr);

    ant_value_t next = ant_object_proto(ptr);
    if (!is_object_type(next)) return;
    cur = next;
    if (sv_proto_guard_hit_cycle(&guard, cur)) return;
  }
}

static inline uintptr_t sv_prim_neg_pack_shape(uintptr_t aux, const ant_shape_t *shape2) {
#if UINTPTR_MAX > UINT32_MAX
  Ant_Assert(
    ((uintptr_t)shape2 >> 50) == 0,
    "primitive IC shape pointer exceeds the 50-bit packed representation"
  );
#endif
  return (aux & SV_GF_IC_AUX_ALL_MASK) | (
    ((uintptr_t)shape2 >> SV_PRIM_NEG_ALIGN_BITS) << SV_PRIM_NEG_AUX_SHIFT
  );
}

static inline ant_shape_t *sv_prim_neg_unpack_shape(uintptr_t aux) {
  return (ant_shape_t *)((aux >> SV_PRIM_NEG_AUX_SHIFT) << SV_PRIM_NEG_ALIGN_BITS);
}

static inline bool sv_ic_try_get_miss_prim(
  ant_t *js, sv_ic_entry_t *ic,
  uint8_t prim_type,
  ant_value_t *out
) {
  if (ic->get_kind != SV_GF_IC_PRIMITIVE_MISSING) return false;
  if (ic->epoch != js->ic.epoch) return false;
  if (vtype(ic->guard.receiver_proto) != prim_type) return false;

  ant_object_t *holder1 = ic->cached_holder;
  if (!holder1 || !holder1->shape || holder1->shape != ic->cached_shape) return false;

  ant_shape_t *shape2 = sv_prim_neg_unpack_shape(ic->cached_aux);
  ant_value_t next = ant_object_proto(holder1);
  
  if (shape2) {
    if (!is_object_type(next)) return false;
    ant_object_t *holder2 = js_obj_ptr(js_as_obj(next));
    if (!holder2 || holder2->shape != shape2) return false;
  } else if (is_object_type(next)) return false;

  *out = Ant_Value_Undefined;
  return true;
}

static inline bool sv_ic_probe_chain_absent(
  ant_value_t proto,
  const char *interned,
  ant_object_t **out_holder1,
  ant_shape_t **out_shape2
) {
  if (!is_object_type(proto)) return false;
  ant_object_t *p1 = js_obj_ptr(js_as_obj(proto));
  
  if (!p1 || p1->flags.is_exotic || !p1->shape) return false;
  if (ant_shape_lookup_interned(p1->shape, interned) >= 0) return false;

  ant_value_t next = ant_object_proto(p1);
  if (!is_object_type(next)) {
    *out_holder1 = p1;
    *out_shape2 = NULL;
    return true;
  }

  ant_object_t *p2 = js_obj_ptr(js_as_obj(next));
  if (!p2 || p2->flags.is_exotic || !p2->shape) return false;
  if (ant_shape_lookup_interned(p2->shape, interned) >= 0) return false;
  if (is_object_type(ant_object_proto(p2))) return false;

  *out_holder1 = p1;
  *out_shape2 = p2->shape;
  
  return true;
}

static inline bool sv_ic_try_get_hit_prim(
  ant_t *js, sv_ic_entry_t *ic,
  uint8_t prim_type,
  sv_atom_t *a,
  ant_value_t *out
) {
  if (!ic || ic->get_kind != SV_GF_IC_PRIMITIVE_DATA) return false;
  if (ic->epoch != js->ic.epoch) return false;
  if (vtype(ic->guard.receiver_proto) != prim_type) return false;

  ant_object_t *holder = ic->cached_holder;
  if (!holder || holder->flags.is_exotic || !holder->shape) return false;
  if (holder->shape != ic->cached_shape) return false;
  if (ic->cached_index >= holder->prop_count) return false;

  const ant_shape_prop_t *prop = ant_shape_prop_at(holder->shape, ic->cached_index);
  if (!prop) return false;
  if (prop->type != ANT_SHAPE_KEY_STRING || prop->key.interned != a->str) return false;
  if (prop->has_getter || prop->has_setter) return false;

  *out = ant_object_prop_get_unchecked(holder, ic->cached_index);
  return true;
}

static inline void sv_gf_ic_note_success(sv_ic_entry_t *ic) {
  if (!ic) return;
  uintptr_t aux = ic->cached_aux;
  uint8_t warmup = sv_gf_ic_warmup(aux);
  if (warmup < 0xFFu) warmup++;
  bool active = sv_gf_ic_active(aux) || warmup >= SV_GF_IC_WARMUP_ENABLE;
  ic->cached_aux = (aux & ~SV_GF_IC_AUX_ALL_MASK) |
    sv_gf_ic_pack_aux(warmup, 0u, active);
}

static inline void sv_gf_ic_note_miss(sv_ic_entry_t *ic) {
  if (!ic) return;
  uintptr_t aux = ic->cached_aux;
  uint8_t warmup = sv_gf_ic_warmup(aux);
  uint8_t miss = sv_gf_ic_miss_streak(aux);
  bool active = sv_gf_ic_active(aux);

  if (miss < 0xFFu) miss++;
  if (miss >= SV_GF_IC_MISS_DISABLE) {
    warmup = 0;
    miss = 0;
    active = false;
  }

  ic->cached_aux = (aux & ~SV_GF_IC_AUX_ALL_MASK) |
    sv_gf_ic_pack_aux(warmup, miss, active);
}

static inline bool sv_getprop_interned_plain(ant_t *js, ant_value_t obj, ant_value_t key, ant_value_t *out) {
  if (vtype(key) != kTypeString || vtype(obj) != kTypeObject || str_is_heap_rope(key) || str_is_heap_builder(key)) return false;

  ant_offset_t len = 0;
  const char *bytes = (const char *)(uintptr_t)vstr(js, key, &len);
  const char *interned = intern_find_flat(js, bytes, (size_t)len);
  if (!interned) return false;

  ant_value_t cur = obj;
  for (int depth = 0; depth < 8; depth++) {
    ant_object_t *ptr = js_obj_ptr(cur);
    if (!ptr || !ptr->shape || ptr->flags.is_exotic || ant_object_exotic_ops(ptr) || is_proxy(cur)) return false;

    int32_t slot = ant_shape_lookup_interned(ptr->shape, interned);
    if (slot >= 0) {
      if ((uint32_t)slot >= ptr->prop_count) return false;
      const ant_shape_prop_t *prop = ant_shape_prop_at(ptr->shape, (uint32_t)slot);
      if (!prop || prop->has_getter || prop->has_setter) return false;
      *out = ant_object_prop_get_unchecked(ptr, (uint32_t)slot);
      return true;
    }

    if (ptr->extra_slots && vtype(js_string_wrapper_value(cur)) == kTypeString) return false;
    cur = ant_object_proto(ptr);
    if (vtype(cur) == kTypeNull) {
      *out = Ant_Value_Undefined;
      return true;
    }
    if (vtype(cur) != kTypeObject) return false;
  }

  return false;
}

static inline ant_value_t sv_getprop_by_key(ant_t *js, ant_value_t obj, ant_value_t key) {
  ant_value_t own;
  if (sv_getprop_interned_plain(js, obj, key, &own)) return own;

  ant_value_t prop_key = sv_key_to_property_key(js, key);
  if (is_err(prop_key)) return prop_key;
  if (vtype(prop_key) == kTypeSymbol) return js_get_sym(js, obj, prop_key);

  ant_value_t key_str = prop_key;
  if (is_err(key_str) || vtype(key_str) != kTypeString) return Ant_Value_Undefined;

  GC_ROOT_SAVE(root_mark, js);
  if (key_str != key) GC_ROOT_PIN(js, key_str);

  ant_offset_t klen = 0;
  ant_offset_t koff = vstr(js, key_str, &klen);

  const char *kptr = (const char *)(uintptr_t)(koff);
  ant_value_t res = js_getprop_fallback_len(js, obj, kptr, (size_t)klen);
  
  GC_ROOT_RESTORE(js, root_mark);
  return res;
}

static inline ant_value_t sv_prop_get_at(
  ant_t *js, ant_value_t obj, const char *interned, uint32_t len,
  sv_func_t *func, uint8_t *ip
) {
  uint8_t t = vtype(obj);

  if (t == kTypeNull || t == kTypeUndefined) {
    js_error_site_t site = sv_error_site_at(func, ip);
    return js_mkerr_typed_at(&site, js, JS_ERR_TYPE,
      "Cannot read properties of %s (reading '%.*s')",
      t == kTypeNull ? "null" : "undefined", (int)len, interned);
  }

  ant_value_t host_out;
  if (
    t == kTypeObject && js_obj_ptr(obj)->flags.is_exotic && 
    js_try_host_proxy_get(js, obj, interned, len, &host_out)
  ) return host_out;

  ant_value_t str_prim = Ant_Value_Undefined;
  if (t == kTypeString) str_prim = obj;
  else if (t == kTypeObject) {
    ant_value_t prim = js_get_slot(obj, SLOT_PRIMITIVE);
    if (vtype(prim) == kTypeString) str_prim = prim;
  }

  if (vtype(str_prim) == kTypeString && is_length_key(interned, len)) {
    return Ant_Value_FromNumber((double)str_utf16_len(js, str_prim));
  }

  if (is_length_key(interned, len)) {
    ant_object_t *arr_ptr = sv_array_obj_ptr(obj);
    if (ant_object_is_array(arr_ptr)) return Ant_Value_FromNumber((double)js_arr_len(js, js_as_obj(obj)));
  }

  if (t == kTypeObject || t == kTypeArray || t == kTypeFunction || t == kTypePromise) {
    ant_value_t cur = obj;
    sv_proto_guard_t guard;
    sv_proto_guard_init(&guard);
    while (is_object_type(cur)) {
      ant_object_t *ptr = js_obj_ptr(js_as_obj(cur));
      if (cur != obj && ptr && sv_array_proto_owns_key(ptr, interned)) break;
      bool should_fallback = false;
      ant_value_t fast_out = Ant_Value_Undefined;
      if (sv_try_get_shape_data_prop(js, ptr, interned, &fast_out, &should_fallback))
        return fast_out;
      if (should_fallback) break;
      cur = ant_object_proto(ptr);
      if (sv_proto_guard_hit_cycle(&guard, cur)) break;
    }
  }

  return js_getprop_fallback_len(js, obj, interned, len);
}

static inline bool sv_number_key_index(ant_value_t key, uint32_t *idx) {
  if (vtype(key) != kTypeNumber) return false;
  double d = Ant_Value_AsNumberUnchecked(key);
  
  if (!(d >= 0 && d < (double)UINT32_MAX)) return false;
  *idx = (uint32_t)d;
  
  return d == (double)*idx;
}

static inline bool sv_parse_string_index_key(ant_t *js, ant_value_t key, size_t *out_idx) {
  if (vtype(key) == kTypeNumber) {
    double d = Ant_Value_AsNumberUnchecked(key);
    if (!isfinite(d) || d < 0.0) return false;
    double di = floor(d);
    if (di != d || di > (double)SIZE_MAX) return false;
    *out_idx = (size_t)di;
    return true;
  }

  if (vtype(key) != kTypeString) return false;

  ant_offset_t klen = 0;
  ant_offset_t koff = vstr(js, key, &klen);
  const char *k = (const char *)(uintptr_t)(koff);
  if (klen == 0) return false;
  if (klen > 1 && k[0] == '0') return false;

  size_t idx = 0;
  for (ant_offset_t i = 0; i < klen; i++) {
    if (k[i] < '0' || k[i] > '9') return false;
    size_t digit = (size_t)(k[i] - '0');
    if (idx > (SIZE_MAX - digit) / 10) return false;
    idx = idx * 10 + digit;
  }

  *out_idx = idx;
  return true;
}

static inline bool sv_string_char_get(ant_t *js, ant_value_t obj, ant_value_t str, size_t idx, ant_value_t *out) {
  ant_offset_t byte_len = 0;
  ant_offset_t str_off = vstr(js, str, &byte_len);
  const char *str_data = (const char *)(uintptr_t)(str_off);
  
  uint32_t code_unit = utf16_code_unit_at(str_data, byte_len, idx);
  if (code_unit == 0xFFFFFFFF) {
    if (!js_string_past_end_is_undefined(js, obj)) return false;
    *out = Ant_Value_Undefined;
    return true;
  }

  *out = js_string_from_utf16_code_unit(js, code_unit);
  return true;
}

static inline bool sv_try_index_get(ant_t *js, ant_value_t obj, ant_value_t key, ant_value_t *out) {
  uint32_t num_idx;
  if (sv_number_key_index(key, &num_idx)) {
    if (vtype(obj) == kTypeObject) return js_get_plain_index(js, obj, num_idx, out);
    return vtype(obj) == kTypeString && sv_string_char_get(js, obj, obj, num_idx, out);
  }
  
  size_t idx = 0;
  ant_value_t str = vtype(obj) == kTypeObject ? js_string_wrapper_value(obj) : obj;
  
  return vtype(str) == kTypeString && 
    sv_parse_string_index_key(js, key, &idx) && 
    sv_string_char_get(js, obj, str, idx, out);
}

static inline bool sv_cfunc_virtual_own_key(ant_t *js, const sv_atom_t *a) {
  return a->str == js->intern.prototype || a->str == js->intern.name;
}

static inline bool sv_prim_ic_lookup(
  ant_t *js, ant_value_t obj, sv_atom_t *a, sv_ic_entry_t *ic, ant_value_t *out
) {
  uint8_t pt = vtype(obj);
  bool builtin = pt == kTypeBuiltin;
  
  if (!builtin && pt != kTypeString && pt != kTypeNumber && pt != kTypeBool && pt != kTypeSymbol) return false;
  if (pt == kTypeString && a->len > 0 && a->str[0] >= '0' && a->str[0] <= '9') return false;
  if (builtin && (sv_cfunc_virtual_own_key(js, a) || js_cfunc_lookup_promoted(js, obj) != obj)) return false;

  if (sv_ic_try_get_hit_prim(js, ic, pt, a, out)) {
    sv_gf_ic_note_success(ic);
    return true;
  }
  
  if (sv_ic_try_get_miss_prim(js, ic, pt, out)) return true;
  ant_value_t proto = builtin ? js->sym.function_proto : js_primitive_prototype(js, pt);
  if (!is_object_type(proto)) return false;

  sv_probe_hit_t probe;
  if (sv_ic_probe_get_chain(proto, a->str, 0, &probe)) {
    ant_object_t *holder = probe.holder;
    uint32_t prop_idx = probe.index;
    *out = probe.value;
    sv_ic_guard_absent_prefix(proto, holder);
    ic->cached_holder = holder;
    sv_ic_set_cached_shape(js, ic, holder->shape);
    ic->cached_index = prop_idx;
    ic->get_kind = SV_GF_IC_PRIMITIVE_DATA;
    ic->guard.receiver_proto = mkval(pt, 0);
    ic->epoch = js->ic.epoch;
    sv_gf_ic_set_proto_id(ic, 0);
    sv_gf_ic_note_success(ic);
    
    return true;
  }

  ant_object_t *holder1 = NULL;
  ant_shape_t *shape2 = NULL;
  
  if (sv_ic_probe_chain_absent(proto, a->str, &holder1, &shape2)) {
    sv_ic_guard_absent_prefix(proto, NULL);
    ic->cached_holder = holder1;
    sv_ic_set_cached_shape(js, ic, holder1->shape);
    ic->cached_index = 0;
    ic->get_kind = SV_GF_IC_PRIMITIVE_MISSING;
    ic->guard.receiver_proto = mkval(pt, 0);
    ic->cached_aux = sv_prim_neg_pack_shape(ic->cached_aux, shape2);
    ic->epoch = js->ic.epoch;
    *out = Ant_Value_Undefined;
    
    return true;
  }

  return false;
}

void sv_gf_ic_fill(
  ant_t *js, sv_ic_entry_t *ic, ant_object_t *receiver, ant_object_t *holder, uint32_t prop_idx, bool accessor
);

static inline __attribute__((always_inline)) bool sv_try_prop_get_ic_lookup(
  ant_t *js, ant_value_t obj, sv_atom_t *a, sv_ic_entry_t *ic, bool poly, ant_value_t *out, ant_value_t *getter_out
) {
  ant_object_t *ptr = is_object_type(obj) ? js_obj_ptr(js_as_obj(obj)) : NULL;

  bool length_key = is_length_key(a->str, a->len);
  bool own_length_only = length_key && !(ptr && vtype(obj) == kTypeObject && ptr->type_tag == kTypeObject && sv_ic_numeric_exotic(ptr));
  bool track_ic = ic && (!own_length_only || (ptr && vtype(obj) != kTypeArray));
  bool track_obj = track_ic && ptr && (!ptr->flags.is_exotic || sv_ic_exotic_admits(ptr, a));

  ant_value_t hit = Ant_Value_Undefined;
  if (track_obj && sv_ic_try_get_hit(js, ic, obj, ptr, a, &hit, getter_out)) {
    sv_gf_ic_note_success(ic);
    *out = hit;
    return true;
  }

  poly = poly && !own_length_only;
  bool mega = poly && track_obj && (ic->shape_ref_mask & SV_IC_POLY_MEGA);
  if (mega && sv_gf_mega_find(js, ptr, a->str, &hit, getter_out)) {
    sv_gf_ic_note_success(ic);
    *out = hit;
    return true;
  }

  if (poly && track_obj && ic->guard.get.poly) {
    int index = sv_gf_poly_find(js, ic->guard.get.poly, ptr, a->str, &hit, getter_out);
    if (index >= 0) {
      sv_gf_poly_promote(ic, ic->guard.get.poly, index);
      sv_gf_ic_note_success(ic);
      *out = hit;
      return true;
    }
  }

  if (track_obj) {
    bool cache_miss = !own_length_only &&
      ptr->shape && !ptr->flags.is_exotic &&
      sv_absence_cacheable_receiver(obj, ptr, a) && sv_field_can_cache_absence(a->str);
    
    unsigned flags = SV_PROBE_ADMIT_RECEIVER | (cache_miss ? SV_PROBE_CACHE_MISS : 0) | (getter_out ? SV_PROBE_ACCESSORS : 0);
    sv_probe_hit_t probe;
    
    if (sv_ic_probe_get_chain(obj, a->str, flags, &probe) && (!own_length_only || probe.holder == ptr)) {
      ant_object_t *holder = probe.holder;
      uint32_t prop_idx = probe.index;
      ant_value_t found = probe.value;
      bool accessor = probe.accessor;
      if (mega && holder && ptr->shape) sv_gf_mega_store(js, ptr, a->str, holder, prop_idx, accessor);
      if (poly && holder && ic->cached_shape &&
          (ic->cached_shape != ptr->shape || ic->guard.receiver_proto != ant_object_proto(ptr)) &&
          ic->epoch == js->ic.epoch &&
          (sv_gf_kind_is_own(ic->get_kind) || sv_gf_kind_is_proto(ic->get_kind))) {
        sv_gf_poly_entry_t keep = {
          .shape = ic->cached_shape, .receiver_proto = ic->guard.receiver_proto,
          .holder = ic->cached_holder, .index = ic->cached_index,
          .proto_id = sv_gf_ic_proto_id(ic), .epoch = ic->epoch, .kind = ic->get_kind,
        };
        sv_gf_poly_keep(js, ic, &keep);
      }
      sv_gf_ic_fill(js, ic, ptr, holder, prop_idx, accessor);
      if (accessor) *getter_out = found;
      else *out = found;
      
      return true;
    }
  }

  if (!ptr && track_ic && sv_prim_ic_lookup(js, obj, a, ic, &hit)) {
    *out = hit;
    return true;
  }
  
  if (track_ic) sv_gf_ic_note_miss(ic);

  return false;
}

static inline bool sv_try_prop_get_field_ic_no_effect(
  ant_t *js, ant_value_t obj, sv_atom_t *a, sv_func_t *func, uint8_t *ip, ant_value_t *out
) {
  return sv_try_prop_get_ic_lookup(js, obj, a, sv_atom_ic_slot(js, func, ip), true, out, NULL);
}

static inline bool sv_try_prop_get_ic_no_effect(
  ant_t *js, ant_value_t obj, sv_atom_t *a, sv_ic_entry_t *ic, ant_value_t *out
) {
  return sv_try_prop_get_ic_lookup(js, obj, a, ic, false, out, NULL);
}

bool sv_try_symbol_description_ic(
  ant_t *js, ant_value_t obj, sv_atom_t *a, sv_ic_entry_t *ic, ant_value_t *out
);

ant_value_t sv_prop_get_field_ic_entry(
  ant_t *js, ant_value_t obj, sv_atom_t *a, sv_ic_entry_t *ic, sv_func_t *func, uint8_t *ip
);

static inline __attribute__((always_inline)) bool sv_get_field_own_data_hit(
  ant_t *js, ant_value_t obj, sv_atom_t *a, sv_ic_entry_t *ic, ant_value_t *out
) {
  if (!ic || ic->get_kind != SV_GF_IC_OWN || vtype(obj) != kTypeObject) return false;
  ant_object_t *ptr = js_obj_ptr(obj);
  
  if (
    !ptr || ptr->flags.is_exotic ||
    ic->epoch != js->ic.epoch || ic->cached_shape != ptr->shape ||
    !sv_gf_read_slot(ptr, ic->cached_index, a->str, out, NULL)
  ) return false;
  
  sv_gf_ic_note_success(ic);
  return true;
}

static inline ant_value_t sv_prop_get_field_ic(
  ant_t *js, ant_value_t obj, sv_atom_t *a, sv_func_t *func, uint8_t *ip
) {
  return sv_prop_get_field_ic_entry(js, obj, a, sv_atom_ic_slot(js, func, ip), func, ip);
}

static inline ant_value_t sv_prop_get_field_ic_interp(
  ant_t *js, ant_value_t obj, sv_atom_t *a, sv_func_t *func, uint8_t *ip
) {
  sv_ic_entry_t *ic = sv_atom_ic_slot(js, func, ip);
  ant_value_t out;
  if (sv_get_field_own_data_hit(js, obj, a, ic, &out)) return out;
  return sv_prop_get_field_ic_entry(js, obj, a, ic, func, ip);
}

static inline ant_value_t sv_op_get_field(
  sv_vm_t *vm, ant_t *js,
  sv_func_t *func, uint8_t *ip
) {
  uint32_t idx = sv_get_u32(ip + 1);
  sv_atom_t *a = &func->atoms[idx];
  ant_value_t obj = vm->stack[--vm->sp];
  ant_value_t res = sv_prop_get_field_ic_interp(js, obj, a, func, ip);
  if (is_err(res)) return res;
  vm->stack[vm->sp++] = res;
  return Ant_Value_Undefined;
}

static inline bool sv_chain_is_plain(ant_object_t *ptr) {
  for (int depth = 0; depth < MAX_PROTO_CHAIN_DEPTH; depth++) {
    if (vtype(ant_object_proto(ptr)) == kTypeNull) return true;
    if (vtype(ant_object_proto(ptr)) != kTypeObject) return false;
    ptr = js_obj_ptr(ant_object_proto(ptr));
    if (!ptr || !ptr->shape || ptr->flags.is_exotic || ptr->type_tag != kTypeObject) return false;
  }
  return false;
}

__attribute__((noinline)) ant_value_t sv_prop_in_value(ant_t *js, ant_value_t l, ant_value_t r);

static inline ant_value_t sv_prop_in_field_ic(ant_t *js, ant_value_t obj, sv_atom_t *a, sv_ic_entry_t *ic) {
  ant_object_t *ptr = ic && is_object_type(obj) ? js_obj_ptr(js_as_obj(obj)) : NULL;
  if (!ptr || ptr->flags.is_exotic) return js_in_str(js, obj, a->str, a->len);
  
  ant_value_t found;
  if (sv_ic_try_get_hit(js, ic, obj, ptr, a, &found, NULL)) {
    sv_gf_ic_note_success(ic);
    return Ant_Value_FromBool(ic->get_kind != SV_GF_IC_MISSING);
  }
  
  bool cache_miss = 
    ptr->shape && vtype(obj) == kTypeObject && 
    ptr->type_tag == kTypeObject && sv_field_can_cache_absence(a->str);
  
  sv_probe_hit_t probe;
  if (!sv_ic_probe_get_chain(obj, a->str, cache_miss ? SV_PROBE_CACHE_MISS : 0, &probe)) 
    return js_in_str(js, obj, a->str, a->len);
  
  if (ptr->shape) sv_gf_ic_fill(js, ic, ptr, probe.holder, probe.index, false);
  return Ant_Value_FromBool(probe.holder != NULL);
}

static inline ant_value_t sv_op_in_field(
  sv_vm_t *vm, ant_t *js,
  sv_func_t *func, uint8_t *ip
) {
  sv_atom_t *a = &func->atoms[sv_get_u32(ip + 1)];
  ant_value_t res = sv_prop_in_field_ic(js, vm->stack[vm->sp - 1], a, sv_atom_ic_slot(js, func, ip));
  if (is_err(res)) return res;
  vm->stack[vm->sp - 1] = res;
  return Ant_Value_Undefined;
}

static inline ant_value_t sv_op_get_field2(
  sv_vm_t *vm, ant_t *js,
  sv_func_t *func, uint8_t *ip
) {
  uint32_t idx = sv_get_u32(ip + 1);
  sv_atom_t *a = &func->atoms[idx];
  ant_value_t obj = vm->stack[vm->sp - 1];
  ant_value_t res = sv_prop_get_field_ic_interp(js, obj, a, func, ip);
  if (is_err(res)) return res;
  vm->stack[vm->sp++] = res;
  return Ant_Value_Undefined;
}

static inline bool sv_try_put_field_fast(
  ant_t *js,
  ant_value_t obj,
  const sv_atom_t *a,
  ant_value_t val,
  uint32_t *out_index
) {
  if (!is_object_type(obj)) return false;

  ant_object_t *ptr = js_obj_ptr(js_as_obj(obj));
  if (!ptr || ptr->flags.is_exotic || !ptr->shape) return false;
  if (ptr->type_tag == kTypeArray && is_length_key(a->str, a->len)) return false;

  int32_t slot = ant_shape_lookup_interned(ptr->shape, a->str);
  if (slot < 0) return false;

  uint32_t prop_idx = (uint32_t)slot;
  if (prop_idx >= ptr->prop_count) return false;

  const ant_shape_prop_t *prop = ant_shape_prop_at(ptr->shape, prop_idx);
  if (!prop) return false;
  if (prop->has_getter || prop->has_setter) return false;
  if ((prop->attrs & ANT_PROP_ATTR_WRITABLE) == 0) return false;

  ant_object_prop_set_unchecked(ptr, prop_idx, val);
  gc_write_barrier_prop(js, ptr, val);
  ant_property_mutation_invalidate(js, ptr, a->str);
  if (out_index) *out_index = prop_idx;
  
  return true;
}

static inline bool sv_is_proto_atom(const sv_atom_t *a) {
  return a && a->len == sizeof("__proto__") - 1 &&
    memcmp(a->str, "__proto__", sizeof("__proto__") - 1) == 0;
}

static inline void sv_ic_set_add_transition(
  ant_t *js,
  sv_ic_entry_t *ic,
  ant_shape_t *from,
  ant_shape_t *to,
  uint32_t slot,
  uint32_t epoch,
  uintptr_t proto
) {
  if (!ic) return;

  sv_ic_set_shape_ref(js, ic, &ic->guard.add.from_shape, SV_IC_SHAPE_REF_ADD_FROM, from);
  sv_ic_set_shape_ref(js, ic, &ic->guard.add.to_shape, SV_IC_SHAPE_REF_ADD_TO, to);

  ic->guard.add.slot = slot;
  ic->guard.add.epoch = epoch;
  ic->add_proto = proto;
}

static inline uintptr_t sv_add_proto_key(ant_t *js, const ant_object_t *receiver) {
  if (vtype(ant_object_proto(receiver)) == kTypeNull) return (uintptr_t)ant_object_proto(receiver);
  if (!is_object_type(ant_object_proto(receiver))) return 0;
  
  ant_object_t *proto = js_obj_ptr(js_as_obj(ant_object_proto(receiver)));
  if (!proto) return 0;
  
  if (proto->flags.generation == 1) return (uintptr_t)ant_object_proto(receiver);
  uint32_t id = sv_ic_object_identity(js, proto);
  
  return id ? (uintptr_t)id << 1 | 1u : 0;
}

static_assert(SV_IC_IDENTITY_MAX <= (UINTPTR_MAX >> 1), "tagged add keys hold any identity");

static inline bool sv_add_proto_matches(const ant_object_t *receiver, uintptr_t key) {
  if (!(key & 1u)) return key != 0 && (uintptr_t)ant_object_proto(receiver) == key;
  if (!is_object_type(ant_object_proto(receiver))) return false;
  ant_object_t *proto = js_obj_ptr(js_as_obj(ant_object_proto(receiver)));
  return proto && proto->ic_identity == (uint32_t)(key >> 1);
}

typedef enum {
  SV_CHAIN_KEY_ABSENT,
  SV_CHAIN_KEY_HELD,
  SV_CHAIN_KEY_UNKNOWN,
} sv_chain_key_state_t;

typedef struct {
  sv_chain_key_state_t state;
  ant_object_t *holder;
  uint32_t slot;
  uint32_t depth;
} sv_chain_key_t;

static inline sv_chain_key_t sv_proto_chain_find_key(ant_value_t start, const char *interned, bool guards_absence) {
  ant_value_t cur = start;
  uint32_t depth = 0;
  
  sv_proto_guard_t guard;
  sv_proto_guard_init(&guard);
  
  while (is_object_type(cur)) {
    ant_object_t *ptr = js_obj_ptr(js_as_obj(cur));
    if (!ptr || ptr->flags.is_exotic || sv_array_proto_owns_key(ptr, interned)) return (sv_chain_key_t){SV_CHAIN_KEY_UNKNOWN, NULL, 0, 0};
    
    int32_t slot = ptr->shape ? ant_shape_lookup_interned(ptr->shape, interned) : -1;
    if (slot >= 0) return (sv_chain_key_t){SV_CHAIN_KEY_HELD, ptr, (uint32_t)slot, depth};
    
    if (guards_absence) ant_object_guard_absence(ptr);
    ant_value_t next = ant_object_proto(ptr);
    
    if (!is_object_type(next) && vtype(next) != kTypeNull && vtype(cur) != kTypeObject) return (sv_chain_key_t){SV_CHAIN_KEY_UNKNOWN, NULL, 0, 0};
    cur = next;
    depth++;
    if (sv_proto_guard_hit_cycle(&guard, cur)) return (sv_chain_key_t){SV_CHAIN_KEY_UNKNOWN, NULL, 0, 0};
  }
  
  return (sv_chain_key_t){SV_CHAIN_KEY_ABSENT, NULL, 0, 0};
}

static inline bool sv_add_proto_chain_admits(ant_value_t proto, const char *interned) {
  sv_chain_key_t found = sv_proto_chain_find_key(proto, interned, true);
  if (found.state != SV_CHAIN_KEY_HELD) return found.state == SV_CHAIN_KEY_ABSENT;
  
  const ant_shape_prop_t *prop = ant_shape_prop_at(found.holder->shape, found.slot);
  return prop && !prop->has_getter && !prop->has_setter && (prop->attrs & ANT_PROP_ATTR_WRITABLE) != 0;
}

static inline bool sv_add_chain_admits(const ant_object_t *receiver, const char *interned) {
  return sv_add_proto_chain_admits(ant_object_proto(receiver), interned);
}

__attribute__((noinline, cold)) void sv_pf_poly_keep(
  ant_t *js, sv_ic_entry_t *ic, ant_shape_t *shape, ant_shape_t *to_shape,
  uint32_t index, uint32_t epoch, uintptr_t proto, bool add
);

static inline void sv_pf_poly_promote(sv_ic_entry_t *ic, sv_pf_poly_entry_t *e) {
  if (!e->add) {
    if (!(ic->shape_ref_mask & SV_IC_SHAPE_REF_CACHED)) return;
    ant_shape_t *shape = ic->cached_shape; uint32_t index = ic->cached_index, epoch = ic->epoch;
    ic->cached_shape = e->shape; ic->cached_index = e->index; ic->epoch = e->epoch;
    e->shape = shape; e->index = index; e->epoch = epoch;
    return;
  }
  sv_ic_flags_t add_refs = SV_IC_SHAPE_REF_ADD_FROM | SV_IC_SHAPE_REF_ADD_TO;
  if ((ic->shape_ref_mask & add_refs) != add_refs) return;
  ant_shape_t *from = ic->guard.add.from_shape, *to = ic->guard.add.to_shape;
  uint32_t slot = ic->guard.add.slot, epoch = ic->guard.add.epoch;
  uintptr_t proto = ic->add_proto;
  ic->guard.add.from_shape = e->shape; ic->guard.add.to_shape = e->to_shape;
  ic->guard.add.slot = e->index; ic->guard.add.epoch = e->epoch; ic->add_proto = e->proto;
  e->shape = from; e->to_shape = to; e->index = slot; e->epoch = epoch; e->proto = proto;
}

static inline __attribute__((always_inline)) void sv_store_data_slot(
  ant_t *js, ant_object_t *ptr, uint32_t slot, ant_value_t val, const sv_atom_t *a
) {
  ant_object_prop_set_unchecked(ptr, slot, val);
  gc_write_barrier_prop(js, ptr, val);
  ant_property_mutation_invalidate(js, ptr, a->str);
}

static inline __attribute__((always_inline)) bool sv_apply_add_transition(
  ant_t *js, ant_object_t *ptr, ant_shape_t *to_shape, uint32_t slot, ant_value_t val, const sv_atom_t *a
) {
  ant_shape_t *old_shape = ptr->shape;
  ant_shape_retain(to_shape);
  
  ptr->shape = to_shape;
  ant_shape_release(old_shape);
  ant_object_invalidate_guarded_absence(js, ptr);
  ant_property_mutation_invalidate(js, ptr, a->str);
  
  if (slot >= ptr->prop_count && !js_obj_ensure_prop_capacity(js, ptr, slot + 1)) return false;
  ant_object_prop_set_unchecked(ptr, slot, val);
  gc_write_barrier_prop(js, ptr, val);
  
  return true;
}

static inline int sv_pf_poly_try_store(
  ant_t *js, sv_ic_entry_t *ic, ant_object_t *ptr, const sv_atom_t *a, ant_value_t val
) {
  sv_pf_poly_t *poly = ic->put_poly;
  for (unsigned i = 0; i < SV_GF_POLY_WAYS; i++) {
    sv_pf_poly_entry_t *e = &poly->entries[i];
    if (e->shape != ptr->shape || e->epoch != js->ic.epoch) continue;

    if (!e->add) {
      if (e->index >= ptr->prop_count) continue;
      const ant_shape_prop_t *prop = ant_shape_prop_at(ptr->shape, e->index);
      if (!prop || prop->type != ANT_SHAPE_KEY_STRING || prop->key.interned != a->str ||
          prop->has_getter || prop->has_setter || (prop->attrs & ANT_PROP_ATTR_WRITABLE) == 0) continue;
      sv_store_data_slot(js, ptr, e->index, val, a);
      sv_pf_poly_promote(ic, e);
      return 1;
    }

    if (
      ptr->flags.frozen || ptr->flags.sealed || !ptr->flags.extensible   ||
      ptr->type_tag == kTypeArray || sv_is_proto_atom(a) || !e->to_shape ||
      !sv_add_proto_matches(ptr, e->proto)
    ) continue;
    
    if (!sv_apply_add_transition(js, ptr, e->to_shape, e->index, val, a)) return -1;
    sv_pf_poly_promote(ic, e);
    
    return 1;
  }
  
  return 0;
}

static inline __attribute__((always_inline)) bool sv_shape_prop_is_writable_data(const ant_shape_prop_t *prop, const char *interned) {
  return
    prop && prop->type == ANT_SHAPE_KEY_STRING && prop->key.interned == interned &&
    !prop->has_getter && !prop->has_setter && (prop->attrs & ANT_PROP_ATTR_WRITABLE) != 0;
}

static inline bool sv_put_field_try_cached(
  ant_t *js, ant_value_t obj, ant_value_t val,
  const sv_atom_t *a, sv_ic_entry_t *ic, ant_value_t *out
) {
  ant_object_t *ptr = is_object_type(obj) ? js_obj_ptr(js_as_obj(obj)) : NULL;
  regexp_note_property_write(js, a->str, a->len);
  *out = val;

  if (ic && ptr && !ptr->flags.is_exotic && ptr->shape &&
      ic->epoch == js->ic.epoch &&
      ic->cached_shape == ptr->shape &&
      ic->cached_index < ptr->prop_count) {
    if (sv_shape_prop_is_writable_data(ant_shape_prop_at(ptr->shape, ic->cached_index), a->str)) {
      sv_store_data_slot(js, ptr, ic->cached_index, val, a);
      return true;
    }
  }

  if (ic && ptr && !ptr->flags.is_exotic && ptr->shape &&
      !ptr->flags.frozen && !ptr->flags.sealed && ptr->flags.extensible &&
      ptr->type_tag != kTypeArray &&
      !sv_is_proto_atom(a) &&
      ic->guard.add.epoch == js->ic.epoch &&
      ic->guard.add.from_shape == ptr->shape &&
      ic->guard.add.to_shape &&
      sv_add_proto_matches(ptr, ic->add_proto)) {
    if (!sv_apply_add_transition(js, ptr, ic->guard.add.to_shape, ic->guard.add.slot, val, a)) {
      *out = js_mkerr(js, "oom");
      return true;
    }
    sv_ic_set_cached_shape(js, ic, ptr->shape);
    ic->cached_index = ic->guard.add.slot;
    ic->epoch = js->ic.epoch;
    if ((ic->add_proto & 1u) && js_obj_ptr(js_as_obj(ant_object_proto(ptr)))->flags.generation == 1)
      ic->add_proto = (uintptr_t)ant_object_proto(ptr);
    return true;
  }

  if (ic && ic->put_poly && ptr && !ptr->flags.is_exotic && ptr->shape) {
    int stored;
    [[clang::always_inline]]
    stored = sv_pf_poly_try_store(js, ic, ptr, a, val);
    if (stored < 0) *out = js_mkerr(js, "oom");
    if (stored != 0) return true;
  }

  return false;
}

static inline const ant_shape_prop_t *sv_put_field_accessor(ant_t *js, ant_value_t obj, const ant_object_t *ptr, const sv_atom_t *a) {
  if (a->str == js->intern.length && (ptr->type_tag != kTypeObject || ptr->extra_slots)) return NULL;
  if (ptr->flags.is_exotic || !sv_field_can_cache_absence(a->str)) return NULL;
  
  sv_chain_key_t found = sv_proto_chain_find_key(obj, a->str, false);
  if (found.state != SV_CHAIN_KEY_HELD) return NULL;
  
  const ant_shape_prop_t *prop = ant_shape_prop_at(found.holder->shape, found.slot);
  return prop && (prop->has_getter || prop->has_setter) ? prop : NULL;
}

static __attribute__((noinline)) void sv_put_field_bind_accessor(ant_t *js, sv_ic_entry_t *ic, ant_object_t *ptr) {
  if (ic->cached_shape && ic->cached_shape != ptr->shape && ic->epoch == js->ic.epoch)
    sv_pf_poly_keep(js, ic, ic->cached_shape, NULL, ic->cached_index, ic->epoch, 0, false);
  
  sv_ic_set_cached_shape(js, ic, ptr->shape);
  ic->cached_index = SV_PUT_IC_ACCESSOR;
  ic->epoch = js->ic.epoch;
  ic->put_meets_accessor = true;
}

static inline void sv_put_field_miss_cache(
  ant_t *js, sv_ic_entry_t *ic, ant_value_t obj, ant_object_t *ptr, const sv_atom_t *a,
  ant_shape_t *old_shape, bool keep_existing, bool keep_add
) {
  int32_t slot = ant_shape_lookup_interned(ptr->shape, a->str);
  if (slot < 0) {
    if (ptr->flags.extensible && sv_put_field_accessor(js, obj, ptr, a)) sv_put_field_bind_accessor(js, ic, ptr);
    return;
  }

  uint32_t prop_idx = (uint32_t)slot;
  if (prop_idx >= ptr->prop_count) return;

  const ant_shape_prop_t *prop = ant_shape_prop_at(ptr->shape, prop_idx);
  if (!prop || prop->type != ANT_SHAPE_KEY_STRING || prop->key.interned != a->str) return;
  if (prop->has_getter || prop->has_setter) {
    if (sv_put_field_accessor(js, obj, ptr, a)) sv_put_field_bind_accessor(js, ic, ptr);
    return;
  }
  if ((prop->attrs & ANT_PROP_ATTR_WRITABLE) == 0) return;

  bool adding = old_shape && old_shape != ptr->shape;
  if (keep_existing && !adding && ic->cached_shape != ptr->shape)
    sv_pf_poly_keep(js, ic, ic->cached_shape, NULL, ic->cached_index, ic->epoch, 0, false);

  sv_ic_set_cached_shape(js, ic, ptr->shape);
  ic->cached_index = prop_idx;
  ic->epoch = js->ic.epoch;
  if (!adding) return;

  uintptr_t proto = sv_add_proto_key(js, ptr);
  if (keep_add && (ic->guard.add.from_shape != old_shape || ic->add_proto != proto))
    sv_pf_poly_keep(js, ic, ic->guard.add.from_shape, ic->guard.add.to_shape, ic->guard.add.slot, ic->guard.add.epoch, ic->add_proto, true);

  if (proto == 0 || sv_is_proto_atom(a)) return;
  if (ptr->flags.frozen || ptr->flags.sealed || !ptr->flags.extensible) return;
  if (ptr->type_tag == kTypeArray || prop->attrs != ANT_PROP_ATTR_DEFAULT) return;
  if (!ant_shape_appends_slot(old_shape, ptr->shape, prop_idx)) return;
  if (!sv_add_chain_admits(ptr, a->str)) return;

  sv_ic_set_add_transition(js, ic, old_shape, ptr->shape, prop_idx, js->ic.epoch, proto);
}

ant_value_t sv_put_field_miss(
  ant_t *js, ant_value_t obj, ant_value_t val, const sv_atom_t *a, sv_ic_entry_t *ic
);

static inline ant_value_t sv_put_field_cached(
  ant_t *js, ant_value_t obj, ant_value_t val,
  const sv_atom_t *a, sv_ic_entry_t *ic
) {
  ant_value_t out;
  if (sv_put_field_try_cached(js, obj, val, a, ic, &out)) return out;
  return sv_put_field_miss(js, obj, val, a, ic);
}

static inline bool sv_init_field_target(const ant_object_t *ptr) {
  return ptr && ptr->shape && !ptr->flags.is_exotic && !ptr->flags.frozen && !ptr->flags.sealed && ptr->flags.extensible;
}

static inline bool sv_shape_prop_is_plain_data(const ant_shape_prop_t *prop, const char *interned) {
  return
    prop && prop->type == ANT_SHAPE_KEY_STRING && prop->key.interned == interned &&
    !prop->has_getter && !prop->has_setter && prop->attrs == ANT_PROP_ATTR_DEFAULT;
}

static inline bool sv_init_field_try_cached(
  ant_t *js, ant_object_t *ptr, ant_value_t val,
  const sv_atom_t *a, sv_ic_entry_t *ic, ant_value_t *out
) {
  if (
    ic->epoch == js->ic.epoch &&
    ic->cached_shape == ptr->shape &&
    ic->cached_index < ptr->prop_count &&
    sv_shape_prop_is_plain_data(ant_shape_prop_at(ptr->shape, ic->cached_index), a->str)
  ) {
    sv_store_data_slot(js, ptr, ic->cached_index, val, a);
    return true;
  }

  if (
    ic->guard.add.epoch == js->ic.epoch &&
    ic->guard.add.from_shape == ptr->shape &&
    ic->guard.add.to_shape &&
    sv_add_proto_matches(ptr, ic->add_proto)
  ) {
    if (!sv_apply_add_transition(js, ptr, ic->guard.add.to_shape, ic->guard.add.slot, val, a)) *out = js_mkerr(js, "oom");
    return true;
  }

  if (!ic->put_poly) return false;
  int stored = sv_pf_poly_try_store(js, ic, ptr, a, val);
  if (stored < 0) *out = js_mkerr(js, "oom");
  return stored != 0;
}

static inline void sv_init_field_miss_cache(
  ant_t *js, sv_ic_entry_t *ic, ant_object_t *ptr,
  const sv_atom_t *a, ant_shape_t *old_shape
) {
  if (!old_shape || old_shape == ptr->shape || ant_shape_is_dictionary(ptr->shape) || sv_is_proto_atom(a)) return;
  if (!sv_init_field_target(ptr) || ptr->type_tag == kTypeArray) return;

  int32_t slot = ant_shape_lookup_interned(ptr->shape, a->str);
  if (slot < 0 || (uint32_t)slot >= ptr->prop_count) return;
  if (!sv_shape_prop_is_plain_data(ant_shape_prop_at(ptr->shape, (uint32_t)slot), a->str)) return;

  uintptr_t proto = sv_add_proto_key(js, ptr);
  bool held = ic->guard.add.from_shape && ic->guard.add.to_shape && ic->guard.add.epoch == js->ic.epoch;
  if (held && (ic->guard.add.from_shape != old_shape || ic->add_proto != proto))
    sv_pf_poly_keep(js, ic, ic->guard.add.from_shape, ic->guard.add.to_shape, ic->guard.add.slot, ic->guard.add.epoch, ic->add_proto, true);

  if (proto && ant_shape_appends_slot(old_shape, ptr->shape, (uint32_t)slot))
    sv_ic_set_add_transition(js, ic, old_shape, ptr->shape, (uint32_t)slot, js->ic.epoch, proto);
}

static inline bool sv_init_field_fills(ant_t *js, sv_ic_entry_t *ic) {
  if (ic->fill_epoch != js->ic.epoch) {
    ic->fill_epoch = js->ic.epoch;
    ic->slow_hits = 0;
  }
  if (ic->slow_hits >= SV_INIT_FIELD_FILL_LIMIT) return false;
  ic->slow_hits++;
  return true;
}

ant_value_t sv_init_field_generic(
  ant_t *js, ant_value_t obj, ant_value_t val,
  const sv_atom_t *a, sv_ic_entry_t *ic
);

static inline ant_value_t sv_init_field(
  ant_t *js, ant_value_t obj, ant_value_t val,
  const sv_atom_t *a, sv_ic_entry_t *ic
) {
  ant_object_t *ptr = vtype(obj) == kTypeObject ? js_obj_ptr(obj) : NULL;
  if (!sv_init_field_target(ptr)) return sv_init_field_generic(js, obj, val, a, ic);

  ant_value_t out = val;
  if (ic && sv_init_field_try_cached(js, ptr, val, a, ic, &out)) return out;
  if (ic && !sv_init_field_fills(js, ic)) ic = NULL;

  int32_t found = ant_shape_lookup_interned(ptr->shape, a->str);
  if (found >= 0 && (uint32_t)found < ptr->prop_count && sv_shape_prop_is_plain_data(ant_shape_prop_at(ptr->shape, (uint32_t)found), a->str)) {
    sv_store_data_slot(js, ptr, (uint32_t)found, val, a);
    if (ic && !ant_shape_is_dictionary(ptr->shape)) {
      sv_ic_set_cached_shape(js, ic, ptr->shape);
      ic->cached_index = (uint32_t)found;
      ic->epoch = js->ic.epoch;
    }
    return val;
  }

  ant_shape_t *old_shape = !ic || ant_shape_is_dictionary(ptr->shape) ? NULL : ptr->shape;
  if (old_shape) ant_shape_retain(old_shape);

  out = mkprop_interned_attrs_impl(js, obj, a->str, a->len, val, 0, MKPROP_USE_DEFAULT_ATTRS | MKPROP_DATA_DEFINE);
  if (out == T_EMPTY) out = js_create_data_property_or_throw(js, obj, intern_value(js, a->str), val);
  else if (!is_err(out) && ic) sv_init_field_miss_cache(js, ic, ptr, a, old_shape);

  if (old_shape) ant_shape_release(old_shape);
  return out;
}

ant_value_t sv_op_init_field(
  sv_vm_t *vm, ant_t *js,
  sv_func_t *func, uint8_t *ip
);

static inline ant_value_t sv_op_put_field(
  sv_vm_t *vm, ant_t *js,
  sv_func_t *func, uint8_t *ip
) {
  uint32_t idx = sv_get_u32(ip + 1);
  sv_atom_t *a = &func->atoms[idx];
  ant_value_t val = vm->stack[vm->sp - 1];
  ant_value_t obj = vm->stack[vm->sp - 2];
  
  ant_value_t res = sv_put_field_cached(js, obj, val, a, sv_atom_ic_slot(js, func, ip));
  vm->sp -= 2;
  
  return res;
}

static inline ant_value_t sv_op_get_elem(
  sv_vm_t *vm, ant_t *js,
  sv_func_t *func, uint8_t *ip
) {
  ant_value_t key = vm->stack[vm->sp - 1];
  ant_value_t obj = vm->stack[vm->sp - 2];
  uint8_t ot = vtype(obj);

  if (ot == kTypeNull || ot == kTypeUndefined) {
    js_error_site_t site = sv_error_site_at(func, ip);
    ant_value_t err = sv_mk_nullish_read_error_by_key(js, &site, obj, key);
    vm->sp -= 2;
    return err;
  }

  uint32_t idx;
  if (vtype(obj) == kTypeArray && sv_number_key_index(key, &idx)) {
    ant_value_t elem = js_arr_get(js, obj, idx);
    vm->sp -= 2;
    if (__builtin_expect(is_err(elem), 0)) return elem;
    vm->stack[vm->sp++] = elem;
    return Ant_Value_Undefined;
  }

  ant_value_t str_elem = Ant_Value_Undefined;
  if (sv_try_index_get(js, obj, key, &str_elem)) {
    vm->sp -= 2;
    vm->stack[vm->sp++] = str_elem;
    return Ant_Value_Undefined;
  }

  ant_value_t res = sv_getprop_by_key(js, obj, key);
  vm->sp -= 2;
  
  if (is_err(res)) return res;
  vm->stack[vm->sp++] = res;
  
  return Ant_Value_Undefined;
}

static inline bool sv_get_elem_string(ant_t *js, ant_value_t obj, ant_value_t key, ant_value_t *out) {
  if (vtype(key) != kTypeString || vtype(obj) != kTypeObject || str_is_heap_rope(key) || str_is_heap_builder(key)) return false;
  ant_object_t *ptr = js_obj_ptr(obj);
  
  if (!ptr || !ptr->shape || ptr->flags.is_exotic || ant_object_exotic_ops(ptr) || ptr->type_tag != kTypeObject) return false;
  ant_offset_t len = 0;
  const char *bytes = (const char *)(uintptr_t)vstr(js, key, &len);
  
  if (len == 0 || (bytes[0] >= '0' && bytes[0] <= '9') || bytes[0] == '-') return false;
  const char *interned = intern_find_flat(js, bytes, (size_t)len);
  
  if (!interned) {
    if (!sv_chain_is_plain(ptr)) return false;
    *out = Ant_Value_Undefined;
    return true;
  }
  
  sv_gf_mega_cache_t *cache = sv_gf_mega_keyed_ensure(js);
  if (!cache) return false;
  int kind = -1;
  
  const sv_gf_mega_entry_t *e = sv_gf_mega_lookup(js, cache, ptr, interned, &kind);
  if (e) {
    if (kind == SV_GF_IC_MISSING) {
      *out = Ant_Value_Undefined;
      return true;
    }
    return sv_gf_read_slot(sv_gf_kind_is_own((sv_get_field_ic_kind_t)kind) ? ptr : e->holder, e->index, interned, out, NULL);
  }
  
  sv_probe_hit_t probe;
  unsigned flags = sv_field_can_cache_absence(interned) ? SV_PROBE_CACHE_MISS : 0;
  
  if (!sv_ic_probe_get_chain(obj, interned, flags, &probe) || probe.accessor) return false;
  if (interned == js->intern.length && probe.holder != ptr) return false;
  sv_gf_mega_store_in(js, cache, ptr, interned, probe.holder, probe.index, false);
  *out = probe.value;
  
  return true;
}

static inline bool sv_put_elem_string(ant_t *js, ant_value_t obj, ant_value_t key, ant_value_t val, ant_value_t *out) {
  if (vtype(key) != kTypeString || vtype(obj) != kTypeObject || str_is_heap_rope(key) || str_is_heap_builder(key)) return false;
  ant_object_t *ptr = js_obj_ptr(obj);
  
  if (!ptr || !ptr->shape || ptr->flags.is_exotic || ant_object_exotic_ops(ptr) || ptr->native_tag) return false;
  ant_offset_t len = 0;
  
  const char *bytes = (const char *)(uintptr_t)vstr(js, key, &len);
  if (len == 0 || (bytes[0] >= '0' && bytes[0] <= '9') || bytes[0] == '-') return false;
  
  const char *interned = intern_string(js, bytes, (size_t)len);
  if (!interned) return false;
  
  sv_ic_entry_t *ic = sv_keyed_put_entry(js, ptr->shape, interned);
  sv_atom_t atom = {.str = interned, .len = (uint32_t)len};
  *out = ic ? sv_put_field_cached(js, obj, val, &atom, ic) : sv_put_field_miss(js, obj, val, &atom, NULL);
  
  return true;
}

static inline bool sv_put_elem_dense(ant_t *js, ant_value_t obj, uint32_t index, ant_value_t val) {
  static constexpr uint16_t required = ANT_OBJECT_FLAG_FAST_ARRAY | ANT_OBJECT_FLAG_DENSE_LENGTH_FITS;
  static constexpr uint16_t checked = required | ANT_OBJECT_FLAG_EXOTIC | ANT_OBJECT_FLAG_FROZEN | ANT_OBJECT_FLAG_ARGUMENTS;
  if (vtype(obj) != kTypeArray) return false;

  ant_object_t *ptr = js_obj_ptr(obj);
  if (!ptr || (ptr->flags.raw & checked) != required) return false;

  ant_value_t *data = ptr->u.array.data;
  if (!data || index >= ptr->u.array.len || vtype(data[index]) == kTypeSentinel) return false;

  data[index] = val;
  gc_write_barrier_elem(js, ptr, index, val);
  return true;
}

static inline ant_value_t sv_op_put_elem(sv_vm_t *vm, ant_t *js) {
  ant_value_t val = vm->stack[vm->sp - 1];
  ant_value_t key = vm->stack[vm->sp - 2];
  ant_value_t obj = vm->stack[vm->sp - 3];
  
  if (vtype(key) == kTypeSymbol && js_setprop_symbol_own(js, obj, key, val)) {
    vm->sp -= 3;
    return val;
  }
  
  uint32_t index;
  if (sv_number_key_index(key, &index)) {
    if (sv_put_elem_dense(js, obj, index, val)) {
      vm->sp -= 3;
      return val;
    }
    ant_value_t res = js_setprop_index(js, obj, index, val);
    vm->sp -= 3;
    return res;
  }
  
  ant_value_t fast;
  if (sv_put_elem_string(js, obj, key, val, &fast)) {
    vm->sp -= 3;
    return fast;
  }
  
  ant_value_t prop_key = sv_key_to_property_key(js, key);
  if (is_err(prop_key)) { 
    vm->sp -= 3;
    return prop_key;
  }
  
  vm->stack[vm->sp - 2] = prop_key;
  ant_value_t res = js_setprop_keyed(js, obj, prop_key, val);
  vm->sp -= 3;
  
  return res;
}

ant_value_t sv_define_field(
  ant_t *js, uint8_t flags,
  ant_value_t obj, ant_value_t key, ant_value_t value
);

static inline void sv_define_field_slow(ant_t *js, ant_value_t obj, const char *interned_key, ant_value_t val) {
  sv_define_field(js, 0, obj, intern_value(js, interned_key), val);
}

static inline bool sv_try_define_field_fast(
  ant_t *js,
  ant_value_t obj,
  const char *interned_key,
  ant_value_t val
) {
  if (!interned_key || !is_object_type(obj)) return false;

  ant_value_t as_obj = js_as_obj(obj);
  ant_object_t *ptr = js_obj_ptr(as_obj);
  if (!ptr || ptr->flags.is_exotic || !ptr->shape) return false;
  if (ptr->type_tag == kTypeArray) return false;
  if (ptr->flags.frozen || ptr->flags.sealed || !ptr->flags.extensible) return false;

  int32_t slot = ant_shape_lookup_interned(ptr->shape, interned_key);
  if (slot >= 0) {
    uint32_t idx = (uint32_t)slot;
    if (idx >= ptr->prop_count) return false;
    const ant_shape_prop_t *prop = ant_shape_prop_at(ptr->shape, idx);
    if (!prop) return false;
    if (prop->type != ANT_SHAPE_KEY_STRING || prop->key.interned != interned_key) return false;
    if (prop->has_getter || prop->has_setter) return false;
    if (prop->attrs != ANT_PROP_ATTR_DEFAULT) return false;
    ant_object_prop_set_unchecked(ptr, idx, val);
    gc_write_barrier_prop(js, ptr, val);
    ant_property_mutation_invalidate(js, ptr, interned_key);
    return true;
  }

  return !is_err(mkprop_interned_exact(js, as_obj, interned_key, val, 0));
}

static inline void sv_op_define_field(
  sv_vm_t *vm, ant_t *js,
  sv_func_t *func, uint8_t *ip
) {
  uint32_t idx = sv_get_u32(ip + 1);
  sv_atom_t *a = &func->atoms[idx];
  ant_value_t val = vm->stack[vm->sp - 1];
  ant_value_t obj = vm->stack[vm->sp - 2];
  if (!sv_try_define_field_fast(js, obj, a->str, val)) sv_define_field_slow(js, obj, a->str, val);
  vm->sp--;
}

static inline void sv_define_slot(
  ant_t *js, ant_value_t obj, ant_value_t val,
  const char *str, uint32_t len, uint32_t slot
) {
  ant_object_t *ptr = is_object_type(obj) ? js_obj_ptr(js_as_obj(obj)) : NULL;
  if (ptr && !ptr->flags.is_exotic && slot < ptr->prop_count) {
    ant_object_prop_set_unchecked(ptr, slot, val);
    gc_write_barrier_prop(js, ptr, val);
    ant_property_mutation_invalidate(js, ptr, str);
    return;
  }
  if (!sv_try_define_field_fast(js, obj, str, val)) sv_define_field_slow(js, obj, str, val);
}

static inline void sv_op_define_slot(
  sv_vm_t *vm, ant_t *js,
  sv_func_t *func, uint8_t *ip
) {
  uint32_t idx = sv_get_u32(ip + 1);
  uint16_t slot = sv_get_u16(ip + 5);
  ant_value_t val = vm->stack[vm->sp - 1];
  ant_value_t obj = vm->stack[vm->sp - 2];
  sv_atom_t *a = &func->atoms[idx];
  sv_define_slot(js, obj, val, a->str, a->len, slot);
  vm->sp--;
}

static ant_value_t sv_get_length_numeric_exotic(ant_t *js, ant_value_t obj, ant_object_t *ptr) {
  ant_value_t out = Ant_Value_Undefined, getter = Ant_Value_Undefined;
  if (sv_gf_mega_find(js, ptr, js->intern.length, &out, &getter)) {
    double length = 0;
    if (vtype(getter) == kTypeUndefined) return out;
    if (buffer_fast_length_getter(getter, obj, &length)) return Ant_Value_FromNumber(length);
    return js_call_getter(js, obj, getter);
  }
  
  sv_probe_hit_t probe;
  if (!sv_ic_probe_get_chain(obj, js->intern.length, SV_PROBE_ADMIT_RECEIVER | SV_PROBE_ACCESSORS, &probe))
    return js_getprop_fallback(js, obj, "length");
  
  if (probe.holder) sv_gf_mega_store(js, ptr, js->intern.length, probe.holder, probe.index, probe.accessor);
  return probe.accessor ? js_call_getter(js, obj, probe.value) : probe.value;
}

static inline ant_value_t sv_get_length_value(ant_t *js, ant_value_t obj) {
  if (vtype(obj) == kTypeArray) {
    ant_value_t out;
    if (!js_obj_ptr(obj)->flags.arguments_object) return Ant_Value_FromNumber((double)(uint32_t)js_arr_len(js, obj));
    if (sv_try_get_data_prop_no_effect_interned(js, obj, js->intern.length, 6, &out)) return out;
  }
  
  if (vtype(obj) == kTypeString) return Ant_Value_FromNumber((double)str_utf16_len(js, obj));
  
  if (vtype(obj) == kTypeNull || vtype(obj) == kTypeUndefined) return js_mkerr_typed(
    js, JS_ERR_TYPE, "Cannot read properties of %s (reading 'length')",
    vtype(obj) == kTypeNull ? "null" : "undefined"
  );
  
  ant_object_t *ptr = vtype(obj) == kTypeObject ? js_obj_ptr(obj) : NULL;
  double ta_length = 0;
  
  if (ptr && buffer_typedarray_length_fast(js, ptr, &ta_length)) return Ant_Value_FromNumber(ta_length);
  if (ptr && ptr->shape && ptr->type_tag == kTypeObject && sv_ic_numeric_exotic(ptr))
    return sv_get_length_numeric_exotic(js, obj, ptr);
  
  return js_getprop_fallback(js, obj, "length");
}

static inline ant_value_t sv_get_length_at(ant_t *js, ant_value_t obj, sv_func_t *func, uint8_t *ip) {
  switch (vtype(obj)) {
    case kTypeObject: case kTypeFunction: case kTypeNull: case kTypeUndefined: break;
    default: return sv_get_length_value(js, obj);
  }
  
  double ta_length = 0;
  if (vtype(obj) == kTypeObject && buffer_typedarray_length_fast(js, js_obj_ptr(obj), &ta_length)) return Ant_Value_FromNumber(ta_length);

  sv_atom_t length = sv_length_atom(js);
  sv_ic_entry_t *ic = sv_ic_slot_for_operand(js, func, ip, 1);
  return sv_prop_get_field_ic_entry(js, obj, &length, ic, func, ip);
}

static inline ant_value_t sv_op_get_length(sv_vm_t *vm, ant_t *js, sv_func_t *func, uint8_t *ip) {
  sv_tfb_record_length(func, ip, vm->stack[vm->sp - 1]);
  ant_value_t res = sv_get_length_at(js, vm->stack[vm->sp - 1], func, ip);
  
  if (is_err(res)) return res;
  vm->stack[vm->sp - 1] = res;
  
  return Ant_Value_Undefined;
}

#ifdef SV_OPS_IMPLEMENTATION

ant_value_t sv_init_field_generic(
  ant_t *js, ant_value_t obj, ant_value_t val,
  const sv_atom_t *a, sv_ic_entry_t *ic
) {
  if (ic && ic->slow_hits < SV_INIT_FIELD_FILL_LIMIT && !ic->cached_shape && !ic->guard.add.from_shape) {
    ic->fill_epoch = js->ic.epoch;
    ic->slow_hits = SV_INIT_FIELD_FILL_LIMIT;
  }
  return sv_define_field(js, SV_DEFINE_METHOD_FIELD, obj, intern_value(js, a->str), val);
}

ant_value_t sv_op_init_field(
  sv_vm_t *vm, ant_t *js,
  sv_func_t *func, uint8_t *ip
) {
  sv_atom_t *a = &func->atoms[sv_get_u32(ip + 1)];
  ant_value_t obj = vm->stack[vm->sp - 2], val = vm->stack[vm->sp - 1];
  vm->sp -= 2;
  return sv_init_field(js, obj, val, a, sv_atom_ic_slot(js, func, ip));
}

void sv_gf_mega_store_in(
  ant_t *js, sv_gf_mega_cache_t *cache, ant_object_t *receiver, 
  const char *key, ant_object_t *holder, uint32_t index, bool accessor
) {
  if (!cache || !receiver->shape || !ant_shape_worth_holding(receiver->shape)) return;
  
  sv_get_field_ic_kind_t kind = sv_gf_kind_for(receiver, holder, accessor);
  uint32_t proto_id = sv_gf_proto_id_for(js, receiver, kind);

  ant_value_t receiver_proto = ant_object_proto(receiver);
  sv_gf_mega_entry_t *p = &cache->primary[sv_gf_mega_primary_hash(receiver->shape, receiver_proto, key)];
  if (p->shape == receiver->shape && p->key == key && p->receiver_proto == receiver_proto) {
    p->holder = holder; p->index = index; p->proto_id = proto_id; p->kind = kind;
    p->epoch = js->ic.epoch;
    return;
  }
  
  if (p->shape) {
    sv_gf_mega_entry_t *q = &cache->secondary[sv_gf_mega_secondary_hash(p->shape, p->receiver_proto, p->key)];
    if (q->shape) ant_shape_release(q->shape);
    *q = *p;
  }
  
  ant_shape_retain(receiver->shape);
  
  *p = (sv_gf_mega_entry_t){
    .shape = receiver->shape, .receiver_proto = receiver_proto, .key = key,
    .holder = holder, .index = index, .proto_id = proto_id,
    .epoch = js->ic.epoch, .kind = kind,
  };
}

__attribute__((noinline, cold)) void sv_gf_poly_keep(
  ant_t *js, sv_ic_entry_t *ic, const sv_gf_poly_entry_t *keep
) {
  if (ic->shape_ref_mask & SV_IC_POLY_MEGA) return;
  if (ant_shape_is_dictionary(keep->shape)) return;
  sv_gf_poly_t *poly = ic->guard.get.poly;
  
  if (poly && poly->kept_epoch != js->ic.epoch) {
    poly->kept = 0;
    poly->kept_epoch = js->ic.epoch;
  }
  
  if (poly && ++poly->kept > SV_GF_POLY_MEGA_KEPT) {
    ic->shape_ref_mask |= SV_IC_POLY_MEGA;
    sv_gf_poly_free(js, ic);
    return;
  }
  
  if (!poly && !(poly = sv_gf_poly_new(js, ic))) return;
  sv_gf_poly_entry_t *e = &poly->entries[poly->next];
  poly->next = (uint8_t)((poly->next + 1u) % SV_GF_POLY_WAYS);

  ant_shape_retain(keep->shape);
  if (e->shape) ant_shape_release(e->shape);
  *e = *keep;
}

__attribute__((noinline))
void sv_gf_ic_fill(
  ant_t *js, sv_ic_entry_t *ic, ant_object_t *receiver, 
  ant_object_t *holder, uint32_t prop_idx, bool accessor
) {
  sv_ic_set_cached_shape(js, ic, receiver->shape);
  
  ic->cached_holder = holder;
  ic->guard.receiver_proto = ant_object_proto(receiver);
  ic->cached_index = prop_idx;
  
  ic->get_kind = sv_gf_kind_for(receiver, holder, accessor);
  ic->epoch = js->ic.epoch;
  
  sv_gf_ic_set_proto_id(ic, sv_gf_proto_id_for(js, receiver, ic->get_kind));
  sv_gf_ic_note_success(ic);
}

bool sv_try_symbol_description_ic(
  ant_t *js, ant_value_t obj, sv_atom_t *a, 
  sv_ic_entry_t *ic, ant_value_t *out
) {
  if (!ic) return false;
  ant_value_t symbol = obj;
  ant_object_t *receiver = NULL;
  
  if (vtype(obj) == kTypeObject) {
    receiver = js_obj_ptr(obj);
    if (!receiver || receiver->flags.is_exotic || !receiver->shape) return false;
    symbol = js_get_slot(obj, SLOT_PRIMITIVE);
  }
  
  if (vtype(symbol) != kTypeSymbol) return false;
  ant_value_t proto_value = js->sym.symbol_proto;
  
  if (!is_object_type(proto_value)) return false;
  ant_object_t *proto = js_obj_ptr(js_as_obj(proto_value));
  
  if (!proto || proto->flags.is_exotic || !proto->shape) return false;
  if (receiver && ant_object_proto(receiver) != proto_value) return false;

  sv_get_field_ic_kind_t kind = receiver
    ? SV_GF_IC_SYMBOL_DESCRIPTION 
    : SV_GF_IC_PRIMITIVE_SYMBOL_DESCRIPTION;
    
  ant_shape_t *shape = receiver ? receiver->shape : proto->shape;
  ant_value_t guard = receiver ? proto_value : mkval(kTypeSymbol, 0);
  
  if (
    ic->get_kind == kind && ic->epoch == js->ic.epoch &&
    ic->cached_holder == proto && ic->cached_shape == shape &&
    ic->guard.receiver_proto == guard
  ) {
    *out = js_symbol_description_value(js, symbol);
    return true;
  }

  const char *interned = a->str ? a->str : intern_string(js, "description", 11);
  if (!interned) return false;
  
  if (receiver && ant_shape_lookup_interned(receiver->shape, interned) >= 0) return false;
  int32_t index = ant_shape_lookup_interned(proto->shape, interned);
  
  if (index < 0) return false;
  const ant_shape_prop_t *prop = ant_shape_prop_at(proto->shape, (uint32_t)index);
  if (!prop || !prop->has_getter || !js_is_symbol_description_getter(prop->getter)) return false;

  sv_ic_set_cached_shape(js, ic, shape);
  if (ic->cached_shape == shape) {
    if (receiver) ant_object_guard_absence(receiver);
    ic->cached_holder = proto;
    ic->cached_index = (uint32_t)index;
    ic->guard.receiver_proto = guard;
    ic->get_kind = kind;
    ic->epoch = js->ic.epoch;
  }
  
  *out = js_symbol_description_value(js, symbol);
  return true;
}

ant_value_t sv_prop_get_field_ic_entry(
  ant_t *js, ant_value_t obj, sv_atom_t *a, sv_ic_entry_t *ic, sv_func_t *func, uint8_t *ip
) {
  ant_value_t out = Ant_Value_Undefined;
  if (ic && sv_gf_kind_is_symbol_description(ic->get_kind) && sv_try_symbol_description_ic(js, obj, a, ic, &out)) return out;
  
  ant_value_t getter = Ant_Value_Undefined;
  if (sv_try_prop_get_ic_lookup(js, obj, a, ic, true, &out, &getter))
    return vtype(getter) == kTypeUndefined ? out : js_call_getter(js, obj, getter);
  if (sv_try_symbol_description_ic(js, obj, a, ic, &out)) return out;
  
  return sv_prop_get_at(js, obj, a->str, a->len, func, ip);
}

ant_value_t sv_prop_in_value(ant_t *js, ant_value_t l, ant_value_t r) {
  ant_flat_string_t *flat = vtype(r) == kTypeObject ? ant_str_flat_ptr(l) : NULL;
  ant_object_t *ptr = flat ? js_obj_ptr(r) : NULL;
  
  if (
    !ptr || !ptr->shape || ptr->flags.is_exotic || ptr->type_tag != kTypeObject || flat->len == 0 ||
    !sv_field_can_cache_absence(flat->bytes) || is_length_key(flat->bytes, (size_t)flat->len)
  ) return do_in(js, l, r);
  
  const char *key = intern_find_flat(js, flat->bytes, (size_t)flat->len);
  if (!key) return sv_chain_is_plain(ptr) ? Ant_Value_False : do_in(js, l, r);
  
  sv_gf_mega_cache_t *cache = sv_gf_mega_ensure(js);
  if (!cache) return do_in(js, l, r);
  
  int kind = -1;
  if (sv_gf_mega_lookup(js, cache, ptr, key, &kind)) return Ant_Value_FromBool(kind != SV_GF_IC_MISSING);
  
  sv_probe_hit_t probe;
  if (!sv_ic_probe_get_chain(r, key, SV_PROBE_CACHE_MISS, &probe)) return do_in(js, l, r);
  
  sv_gf_mega_store(js, ptr, key, probe.holder, probe.index, false);
  return Ant_Value_FromBool(probe.holder != NULL);
}

__attribute__((noinline, cold)) void sv_pf_poly_keep(
  ant_t *js, sv_ic_entry_t *ic, ant_shape_t *shape, ant_shape_t *to_shape,
  uint32_t index, uint32_t epoch, uintptr_t proto, bool add
) {
  if (ic->shape_ref_mask & SV_IC_POLY_MEGA) return;
  if (ant_shape_is_dictionary(shape) || (add && ant_shape_is_dictionary(to_shape))) return;
  sv_pf_poly_t *poly = ic->put_poly;
  
  for (unsigned i = 0; poly && i < SV_GF_POLY_WAYS; i++) {
    const sv_pf_poly_entry_t *e = &poly->entries[i];
    if (
      e->shape == shape && e->add == add && e->epoch == epoch && 
      e->index == index && (!add || (e->to_shape == to_shape && e->proto == proto))
    ) return;
  }
  
  if (poly && poly->kept_epoch != js->ic.epoch) {
    poly->kept = 0;
    poly->kept_epoch = js->ic.epoch;
  }
  
  if (poly && ++poly->kept > SV_GF_POLY_MEGA_KEPT) {
    ic->shape_ref_mask |= SV_IC_POLY_MEGA;
    sv_pf_poly_free(js, ic);
    return;
  }
  
  if (!poly && !(poly = sv_pf_poly_new(js, ic))) return;
  sv_pf_poly_entry_t *e = &poly->entries[poly->next];
  
  poly->next = (uint8_t)((poly->next + 1u) % SV_GF_POLY_WAYS);
  ant_shape_retain(shape);
  
  if (add) ant_shape_retain(to_shape);
  if (e->shape) ant_shape_release(e->shape);
  if (e->to_shape) ant_shape_release(e->to_shape);
  *e = (sv_pf_poly_entry_t){
    .shape = shape, .to_shape = add ? to_shape : NULL,
    .index = index, .epoch = epoch, .proto = add ? proto : 0, .add = add,
  };
}

static __attribute__((noinline)) bool sv_try_put_field_accessor(
  ant_t *js, ant_value_t obj, ant_object_t *ptr, ant_value_t val,
  const sv_atom_t *a, sv_ic_entry_t *ic, ant_value_t *out
) {
  const ant_shape_prop_t *prop = ptr->shape ? sv_put_field_accessor(js, obj, ptr, a) : NULL;
  if (!prop) return false;
  
  *out = val;
  if (!prop->has_setter) return !sv_is_strict_context(js);
  if (!is_callable(prop->setter)) return false;
  
  bool bound = ic->cached_shape == ptr->shape && ic->cached_index == SV_PUT_IC_ACCESSOR && ic->epoch == js->ic.epoch;
  if (!bound && !(ic->shape_ref_mask & SV_IC_POLY_MEGA)) sv_put_field_bind_accessor(js, ic, ptr);
  
  ant_value_t result = sv_vm_call(js->vm, js, prop->setter, obj, &val, 1, NULL, Ant_Value_Undefined);
  if (is_err(result)) *out = result;
  return true;
}

ant_value_t sv_put_field_miss(
  ant_t *js, ant_value_t obj, ant_value_t val, const sv_atom_t *a, sv_ic_entry_t *ic
) {
  ant_object_t *ptr = is_object_type(obj) ? js_obj_ptr(js_as_obj(obj)) : NULL;
  bool live = ic && ptr;

  ant_value_t called;
  if (live && ic->put_meets_accessor && sv_try_put_field_accessor(js, obj, ptr, val, a, ic, &called)) return called;

  bool keep_existing = live && ic->cached_shape && ic->epoch == js->ic.epoch && ic->cached_shape != ptr->shape;

  uint32_t fast_idx = 0;
  if (sv_try_put_field_fast(js, obj, a, val, &fast_idx)) {
    if (ic && ptr && ptr->shape) {
      if (keep_existing) sv_pf_poly_keep(js, ic, ic->cached_shape, NULL, ic->cached_index, ic->epoch, 0, false);
      sv_ic_set_cached_shape(js, ic, ptr->shape);
      ic->cached_index = fast_idx;
      ic->epoch = js->ic.epoch;
    }
    return val;
  }

  bool keep_add = live && ic->guard.add.from_shape && ic->guard.add.to_shape && ic->guard.add.epoch == js->ic.epoch;
  ant_shape_t *old_shape = NULL;
  if (ptr && ptr->shape && !ant_shape_is_dictionary(ptr->shape)) {
    old_shape = ptr->shape;
    ant_shape_retain(old_shape);
  }

  ant_value_t out = setprop_interned(js, obj, a->str, a->len, val);
  if (is_err(out)) {
    if (old_shape) ant_shape_release(old_shape);
    return out;
  }

  if (ic && ptr && !ptr->flags.is_exotic && ptr->shape)
    sv_put_field_miss_cache(js, ic, obj, ptr, a, old_shape, keep_existing, keep_add);

  if (old_shape) ant_shape_release(old_shape);

  return out;
}

#endif
