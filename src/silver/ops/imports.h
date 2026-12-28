#pragma once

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
  return vtype(value) == kTypeUndefined ? sv_import_undefined_value(js, ns, a->str, a->len) : value;
}

static inline ant_value_t sv_import_named_atom(ant_t *js, ant_value_t ns, const sv_atom_t *a) {
  ant_value_t value;
  if (
    vtype(ns) != kTypeObject || is_proxy(js_as_obj(ns)) ||
    !sv_try_get_data_prop_no_effect_interned(js, ns, a->str, a->len, &value)
  ) return sv_import_named_value(js, ns, a->str, a->len);
  return vtype(value) == kTypeUndefined ? sv_import_undefined_value(js, ns, a->str, a->len) : value;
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
