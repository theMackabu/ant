#pragma once

#include "ant.h"
#include "value.h"
#include "object.h"
#include "isolate.h"

void ant_protectors_invalidate(ant_t *js, ant_object_t *holder, const char *key);
void ant_symbol_protectors_invalidate(ant_t *js, ant_object_t *holder, ant_offset_t sym_off);
void ant_regexp_protectors_invalidate(ant_t *js, ant_object_t *holder, bool species);
void ant_protector_break_all_realms(ant_t *js, uint32_t protectors);
void ant_property_mutation_invalidate_slow(ant_t *js, ant_object_t *holder, const char *key);

typedef enum: uint8_t {
#define ANT_PROTECTOR(name) ANT_PROTECTOR_BIT_##name,
#include "protectors/list.h"
  ANT_PROTECTOR_COUNT
} ant_protector_bit_t;

typedef enum: uint32_t {
#define ANT_PROTECTOR(name) ANT_PROTECTOR_##name = 1u << ANT_PROTECTOR_BIT_##name,
#include "protectors/list.h"
} ant_protector_t;

static_assert(
  ANT_PROTECTOR_COUNT <= 32, 
  "protectors_invalid holds at most 32 protectors"
);

static inline bool ant_protector_intact(const ant_t *js, uint32_t protectors) {
  return (js->protectors_invalid & protectors) == 0;
}

static inline void ant_protector_break(ant_t *js, uint32_t protectors) {
  js->protectors_invalid |= protectors;
}

static inline void ant_protector_rearm(ant_t *js, uint32_t protectors) {
  js->protectors_invalid &= ~protectors;
}

static inline void ant_prototype_write_epoch_bump(ant_t *js) {
  js->construct_dirty_seed = js->construct_seed;
  if (++js->prototype_write_epoch != 0) return;
  ant_ic_epoch_bump(js);
  js->prototype_write_epoch = 1;
}

typedef enum: uint8_t {
  ANT_KEY_PROTECTOR = 1u << 0,
  ANT_KEY_BREAKS    = 1u << 1,
  ANT_KEY_WATCHED   = 1u << 2,
} ant_key_role_t;

__attribute__((always_inline))
static inline bool ant_property_key_has_role(ant_t *js, const char *key, uint8_t roles) {
#define ANT_PROTECTOR_KEY(name, role) if ((roles & ANT_KEY_##role) && key == js->intern.name) return true;
#include "protectors/keys.h"
  return false;
}

static inline bool ant_property_key_is_protector(ant_t *js, const char *key) {
  return ant_property_key_has_role(js, key, ANT_KEY_PROTECTOR);
}

static inline bool ant_property_key_breaks_protector(ant_t *js, const char *key) {
  return ant_property_key_has_role(js, key, ANT_KEY_PROTECTOR | ANT_KEY_BREAKS);
}

static inline bool ant_property_key_is_watched(ant_t *js, const char *key) {
  return ant_property_key_has_role(js, key, ANT_KEY_PROTECTOR | ANT_KEY_WATCHED);
}

static inline void ant_protector_holder_mark(ant_value_t value) {
  ant_object_t *obj = js_obj_ptr(value);
  if (obj) ant_object_protector_holder_add(obj, ANT_PROTECTOR_HOLDER);
}

static inline void ant_iterator_protector_holder_mark(ant_value_t value) {
  ant_object_t *obj = js_obj_ptr(value);
  if (obj) ant_object_protector_holder_add(obj, ANT_PROTECTOR_HOLDER | ANT_PROTECTOR_HOLDER_ITERATOR);
}

static inline void ant_protector_holder_proto_changed(ant_t *js, const ant_object_t *obj) {
  uint8_t holder = ant_object_protector_holder(obj);
  if (holder & ANT_PROTECTOR_HOLDER) ant_protector_break_all_realms(js, ANT_PROTECTOR_TO_JSON);
  if (holder & ANT_PROTECTOR_HOLDER_ITERATOR) ant_protector_break_all_realms(js, ANT_PROTECTOR_ITERATOR_RETURN);
}

static inline void ant_typed_array_protector_holder_mark(ant_value_t value) {
  ant_object_t *obj = js_obj_ptr(value);
  if (obj) ant_object_protector_holder_add(obj, ANT_PROTECTOR_HOLDER_TYPED_ARRAY);
}

static inline void ant_regexp_protector_holder_mark(ant_value_t value) {
  ant_object_t *obj = js_obj_ptr(value);
  if (obj) ant_object_protector_holder_add(obj, ANT_PROTECTOR_HOLDER_REGEXP);
}

__attribute__((always_inline)) 
static inline void ant_property_mutation_invalidate(ant_t *js, ant_object_t *holder, const char *key) {
  if (!js || !holder || !key) return;
  
  if (__builtin_expect(
    !ant_object_protector_holder(holder) && key != js->intern.prototype &&
    holder->type_tag != kTypeArray && holder->type_tag != kTypePromise, 1
  )) return;
  
  ant_property_mutation_invalidate_slow(js, holder, key);
}

static inline void ant_symbol_property_mutation_invalidate(ant_t *js, ant_object_t *holder, ant_offset_t sym_off) {
  ant_proto_watch_note_change(holder);
  
  if (__builtin_expect(ant_object_protector_holder(holder) & ANT_PROTECTOR_HOLDER_REGEXP, 0))
    ant_regexp_protectors_invalidate(js, holder, sym_off == (ant_offset_t)vdata(js->sym.species_sym));
  
  if (!ant_object_protector_holder(holder) && holder->type_tag != kTypeArray) return;
  
  if (
    sym_off != (ant_offset_t)vdata(js->sym.iterator_sym) &&
    sym_off != (ant_offset_t)vdata(js->sym.asyncIterator_sym) &&
    sym_off != (ant_offset_t)vdata(js->sym.species_sym) &&
    sym_off != (ant_offset_t)vdata(js->sym.isConcatSpreadable_sym)
  ) return;
  
  ant_symbol_protectors_invalidate(js, holder, sym_off);
}
