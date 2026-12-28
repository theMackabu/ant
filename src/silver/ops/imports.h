#ifndef SV_IMPORTS_H
#define SV_IMPORTS_H

#include "property.h"
#include "coercion.h"

static inline ant_value_t sv_import_named_ic(
  ant_t *js, ant_value_t ns, sv_atom_t *a, sv_func_t *func, uint8_t *ip
) {
  sv_ic_entry_t *ic = sv_atom_ic_slot(js, func, ip);
  ant_value_t value;
  if (sv_get_field_own_data_hit(js, ns, a, ic, &value) && vtype(value) != kTypeUndefined) return value;
  if (vtype(ns) != kTypeObject || is_proxy(js_as_obj(ns))) return sv_import_named_value(js, ns, a->str, a->len);

  value = sv_prop_get_field_ic_entry(js, ns, a, ic, func, ip);
  return vtype(value) == kTypeUndefined ? esm_import_undefined(js, ns, a->str, a->len) : value;
}

static __attribute__((noinline, cold)) void sv_import_default_learn(
  ant_t *js, ant_value_t ns, ant_value_t value, sv_atom_t *a, sv_ic_entry_t *ic, sv_func_t *func, uint8_t *ip
) {
  ant_value_t held;
  if (!js_is_namespace_object(ns) || !js_try_get_own_data_prop_interned(js, ns, a->str, &held) || held != value) return;
  sv_prop_get_field_ic_entry(js, ns, a, ic, func, ip);
}

static inline ant_value_t sv_import_default_ic(
  ant_t *js, ant_value_t ns, sv_atom_t *a, sv_func_t *func, uint8_t *ip
) {
  sv_ic_entry_t *ic = sv_atom_ic_slot(js, func, ip);
  const ant_object_t *ptr = vtype(ns) == kTypeObject ? vptr(ns) : NULL;
  bool known = ic && ptr && ic->cached_shape == ptr->shape && ic->epoch == js->ic.epoch && ic->get_kind == SV_GF_IC_OWN;
  if (known && ic->cached_index < ptr->prop_count) {
    ant_value_t value = ant_object_prop_get_unchecked(ptr, ic->cached_index);
    if (vtype(value) != kTypeUndefined || !js->modules.uninitialized_exports) return value;
  }
  ant_value_t value = esm_import_default(js, ns);
  if (!known && ic && value != ns && !is_err(value)) sv_import_default_learn(js, ns, value, a, ic, func, ip);
  return value;
}

static inline ant_value_t sv_op_import_default(
  sv_vm_t *vm, ant_t *js, sv_func_t *func, uint8_t *ip
) {
  uint32_t atom_idx = sv_get_u32(ip + 1);
  if (atom_idx >= (uint32_t)func->atom_count)
    return js_mkerr(js, "invalid import atom index");

  ant_value_t value = sv_import_default_ic(js, vm->stack[vm->sp - 1], &func->atoms[atom_idx], func, ip);
  if (!is_err(value)) vm->stack[vm->sp - 1] = value;
  return value;
}

static inline ant_value_t sv_import_named_atom(ant_t *js, ant_value_t ns, const sv_atom_t *a) {
  ant_value_t value;
  if (
    vtype(ns) == kTypeObject && !is_proxy(js_as_obj(ns)) &&
    sv_try_get_data_prop_no_effect_interned(js, ns, a->str, a->len, &value) && vtype(value) != kTypeUndefined
  ) return value;
  return sv_import_named_value(js, ns, a->str, a->len);
}

static inline ant_value_t sv_op_import_named(
  sv_vm_t *vm, ant_t *js, sv_func_t *func, uint8_t *ip
) {
  uint32_t atom_idx = sv_get_u32(ip + 1);
  if (atom_idx >= (uint32_t)func->atom_count)
    return js_mkerr(js, "invalid import atom index");

  ant_value_t value = sv_import_named_ic(js, vm->stack[vm->sp - 1], &func->atoms[atom_idx], func, ip);
  if (is_err(value)) return value;
  vm->stack[vm->sp - 1] = value;

  return Ant_Value_FromNumber(0);
}

#endif
