#pragma once

#include <math.h>
#include <string.h>

#include "gc/roots.h"
#include "property.h"
#include "silver/engine.h"
#include "modules/bigint.h"

static inline void sv_op_seq(sv_vm_t *vm, ant_t *js) {
  ant_value_t r = vm->stack[vm->sp - 1];
  ant_value_t l = vm->stack[vm->sp - 2];
  bool eq = Ant_Value_StrictEqualsFast(js, l, r);
  vm->sp -= 2;
  vm->stack[vm->sp++] = mkval(kTypeBool, eq);
}

static inline void sv_op_sne(sv_vm_t *vm, ant_t *js) {
  ant_value_t r = vm->stack[vm->sp - 1];
  ant_value_t l = vm->stack[vm->sp - 2];
  bool eq = Ant_Value_StrictEqualsFast(js, l, r);
  vm->sp -= 2;
  vm->stack[vm->sp++] = mkval(kTypeBool, !eq);
}

static inline ant_value_t sv_abstract_eq(ant_t *js, ant_value_t l, ant_value_t r) {
  uint8_t lt = vtype(l), rty = vtype(r);

  if ((lt == kTypeNull && rty == kTypeNull) || (lt == kTypeUndefined && rty == kTypeUndefined) ||
      (lt == kTypeUndefined && rty == kTypeNull) || (lt == kTypeNull && rty == kTypeUndefined))
    return mkval(kTypeBool, 1);

  if (lt == kTypeNull || rty == kTypeNull || lt == kTypeUndefined || rty == kTypeUndefined)
    return mkval(kTypeBool, 0);

  if (lt == rty)
    return mkval(kTypeBool, strict_eq_values(js, l, r));

  if ((lt == kTypeBigInt && rty == kTypeNumber) || (lt == kTypeNumber && rty == kTypeBigInt)) {
    double num_val = lt == kTypeNumber ? Ant_Value_AsNumberUnchecked(l) : Ant_Value_AsNumberUnchecked(r);
    ant_value_t bigint_val = lt == kTypeBigInt ? l : r;
    
    if (isfinite(num_val) && num_val == trunc(num_val)) {
      GC_ROOT_SAVE(root_mark, js);
      GC_ROOT_PIN(js, bigint_val);
      
      ant_value_t number_bigint = bigint_from_integral_double(js, num_val);
      bool equal = !is_err(number_bigint) && bigint_compare(js, bigint_val, number_bigint) == 0;
      
      GC_ROOT_RESTORE(js, root_mark);
      return is_err(number_bigint) ? number_bigint : mkval(kTypeBool, equal);
    }
    
    return mkval(kTypeBool, 0);
  }

  if (lt == kTypeBool) return sv_abstract_eq(js, Ant_Value_FromNumber(vdata(l) ? 1.0 : 0.0), r);
  if (rty == kTypeBool) return sv_abstract_eq(js, l, Ant_Value_FromNumber(vdata(r) ? 1.0 : 0.0));

  if ((lt == kTypeNumber && rty == kTypeString) || (lt == kTypeString && rty == kTypeNumber))
    return mkval(kTypeBool, js_to_number(js, l) == js_to_number(js, r));

  if ((lt == kTypeBigInt && rty == kTypeString) || (lt == kTypeString && rty == kTypeBigInt)) {
    ant_value_t bigint_val = lt == kTypeBigInt ? l : r;
    GC_ROOT_SAVE(root_mark, js);
    GC_ROOT_PIN(js, bigint_val);
    
    ant_value_t parsed = bigint_from_string_literal(js, lt == kTypeString ? l : r);
    bool equal = vtype(parsed) == kTypeBigInt && bigint_compare(js, bigint_val, parsed) == 0;
    
    GC_ROOT_RESTORE(js, root_mark);
    return is_err(parsed) ? parsed : mkval(kTypeBool, equal);
  }

  bool l_obj = is_object_type(l) || lt == kTypeBuiltin;
  bool r_obj = is_object_type(r) || rty == kTypeBuiltin;
  if (l_obj == r_obj) return mkval(kTypeBool, 0);

  ant_value_t prim = js_to_primitive(js, l_obj ? l : r, 0);
  if (is_err(prim)) return prim;

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, prim);
  
  ant_value_t res = l_obj ? sv_abstract_eq(js, prim, r) : sv_abstract_eq(js, l, prim);
  GC_ROOT_RESTORE(js, root_mark);

  return res;
}

static inline bool sv_abstract_eq_simple(ant_value_t l, ant_value_t r, bool *eq) {
  uint8_t lt = vtype(l), rty = vtype(r);
  if (lt == kTypeNumber && rty == kTypeNumber) {
    *eq = Ant_Value_AsNumberUnchecked(l) == Ant_Value_AsNumberUnchecked(r);
    return true;
  }

  bool l_nullish = lt == kTypeNull || lt == kTypeUndefined;
  bool r_nullish = rty == kTypeNull || rty == kTypeUndefined;
  if (l_nullish || r_nullish) {
    *eq = l_nullish && r_nullish;
    return true;
  }

  if (lt != rty || lt == kTypeString || lt == kTypeBigInt) return false;
  *eq = l == r;
  return true;
}

static inline ant_value_t sv_op_eq(sv_vm_t *vm, ant_t *js) {
  ant_value_t r = vm->stack[vm->sp - 1];
  ant_value_t l = vm->stack[vm->sp - 2];
  bool simple;
  if (sv_abstract_eq_simple(l, r, &simple)) {
    vm->sp--;
    vm->stack[vm->sp - 1] = mkval(kTypeBool, simple);
    return Ant_Value_Undefined;
  }
  ant_value_t eq = sv_abstract_eq(js, l, r);
  if (is_err(eq)) return eq;
  vm->sp -= 2;
  vm->stack[vm->sp++] = eq;
  return eq;
}

static inline ant_value_t sv_op_ne(sv_vm_t *vm, ant_t *js) {
  ant_value_t r = vm->stack[vm->sp - 1];
  ant_value_t l = vm->stack[vm->sp - 2];
  bool simple;
  if (sv_abstract_eq_simple(l, r, &simple)) {
    vm->sp--;
    vm->stack[vm->sp - 1] = mkval(kTypeBool, !simple);
    return Ant_Value_Undefined;
  }
  ant_value_t eq = sv_abstract_eq(js, l, r);
  if (is_err(eq)) return eq;
  vm->sp -= 2;
  vm->stack[vm->sp++] = mkval(kTypeBool, !vdata(eq));
  return eq;
}

static inline int sv_strcmp(ant_t *js, ant_value_t l, ant_value_t r) {
  ant_offset_t n1, off1 = vstr(js, l, &n1);
  ant_offset_t n2, off2 = vstr(js, r, &n2);
  return str_compare_utf16(
    (const char *)(uintptr_t)off1, (size_t)n1,
    (const char *)(uintptr_t)off2, (size_t)n2);
}

static inline bool sv_coerce_relational(ant_t *js, ant_value_t *l, ant_value_t *r) {
  if (is_object_type(*l)) {
    ant_value_t prim = js_to_primitive(js, *l, 2);
    if (is_err(prim)) return false;
    *l = prim;
  }
  
  if (is_object_type(*r)) {
    ant_value_t prim = js_to_primitive(js, *r, 2);
    if (is_err(prim)) return false;
    *r = prim;
  }
  
  if (vtype(*l) == kTypeSymbol || vtype(*r) == kTypeSymbol) {
    js_mkerr_typed(js, JS_ERR_TYPE, "Cannot convert a Symbol value to a number");
    return false;
  }
  
  return true;
}

typedef enum {
  SV_REL_LT,
  SV_REL_LE,
  SV_REL_GT,
  SV_REL_GE,
} sv_rel_op_t;

static inline ant_value_t sv_bigint_compare_number(
  ant_t *js, ant_value_t bigint, double num, bool *ordered, int *cmp
) {
  double integer = floor(num);
  bool fractional = integer != num;
  ant_value_t number_bigint;

  *ordered = false;
  *cmp = 0;

  if (isnan(num)) return Ant_Value_Undefined;
  *ordered = true;
  if (isinf(num)) {
    *cmp = num > 0 ? -1 : 1;
    return Ant_Value_Undefined;
  }

  number_bigint = bigint_from_integral_double(js, integer);
  if (is_err(number_bigint)) return number_bigint;

  *cmp = bigint_compare(js, bigint, number_bigint);
  if (fractional && *cmp == 0) *cmp = -1;
  
  return Ant_Value_Undefined;
}

static inline bool sv_rel_order(int order, sv_rel_op_t op) {
  switch (op) {
    case SV_REL_LT: return order <  0;
    case SV_REL_LE: return order <= 0;
    case SV_REL_GT: return order >  0;
    case SV_REL_GE: return order >= 0;
  }
  return false;
}

static inline bool sv_rel_numbers(double l, double r, sv_rel_op_t op) {
  switch (op) {
    case SV_REL_LT: return l <  r;
    case SV_REL_LE: return l <= r;
    case SV_REL_GT: return l >  r;
    case SV_REL_GE: return l >= r;
  }
  return false;
}

ant_value_t sv_rel_objects(ant_t *js, ant_value_t l, ant_value_t r, sv_rel_op_t op);

static inline __attribute__((always_inline)) ant_value_t sv_rel_values(ant_t *js, ant_value_t l, ant_value_t r, sv_rel_op_t op) {
  static constexpr uint32_t text = 1u << kTypeString;
  static constexpr uint32_t plain = text | 1u << kTypeNumber | 1u << kTypeBool | 1u << kTypeNull | 1u << kTypeUndefined;
  uint32_t lt = 1u << vtype(l), rt = 1u << vtype(r);
  
  if ((lt | rt) & ~plain) return sv_rel_objects(js, l, r, op);
  if (lt & rt & text) return Ant_Value_FromBool(sv_rel_order(sv_strcmp(js, l, r), op));
  return Ant_Value_FromBool(sv_rel_numbers(js_to_number(js, l), js_to_number(js, r), op));
}

static inline ant_value_t sv_op_relational(sv_vm_t *vm, ant_t *js, sv_rel_op_t op) {
  ant_value_t result = sv_rel_values(js, vm->stack[vm->sp - 2], vm->stack[vm->sp - 1], op);
  vm->sp -= 2;
  if (!is_err(result)) vm->stack[vm->sp++] = result;
  return result;
}

static inline bool sv_instanceof_lhs_cache_key(
  ant_value_t l,
  ant_object_t **out_obj,
  ant_value_t *out_proto,
  ant_object_t **out_proto_obj
) {
  ant_object_t *obj = is_object_type(l) ? js_obj_ptr(js_as_obj(l)) : NULL;
  if (!obj || obj->flags.is_exotic) return false;

  ant_value_t proto = ant_object_proto(obj);
  ant_object_t *proto_obj = is_object_type(proto) ? js_obj_ptr(js_as_obj(proto)) : NULL;
  if (!proto_obj || (proto_obj->flags.is_exotic && is_proxy(proto))) return false;

  if (out_obj) *out_obj = obj;
  if (out_proto) *out_proto = proto;
  if (out_proto_obj) *out_proto_obj = proto_obj;
  return true;
}

static inline bool sv_instanceof_chain_has_no_proxy(ant_value_t proto) {
  for (int depth = 0; is_object_type(proto); depth++) {
    ant_object_t *ptr = js_obj_ptr(js_as_obj(proto));
    if (!ptr || depth >= MAX_PROTO_CHAIN_DEPTH || (ptr->flags.is_exotic && is_proxy(proto))) return false;
    proto = ant_object_proto(ptr);
  }
  
  return true;
}

static inline int sv_instanceof_plain_walk(ant_value_t proto, ant_value_t target) {
  ant_object_t *target_ptr = js_obj_ptr(js_as_obj(target));
  
  for (int depth = 0; is_object_type(proto); depth++) {
    ant_object_t *ptr = js_obj_ptr(js_as_obj(proto));
    if (!ptr || depth >= MAX_PROTO_CHAIN_DEPTH || (ptr->flags.is_exotic && is_proxy(proto))) return -1;
    if (ptr == target_ptr) return 1;
    proto = ant_object_proto(ptr);
  }
  
  return 0;
}

static inline bool sv_instanceof_rhs_ordinary_proto(
  ant_t *js,
  ant_value_t r,
  ant_value_t *out_proto
) {
  if (vtype(r) != kTypeFunction || js_resolve_bound_target(r) != r) return false;

  ant_value_t func_obj = js_func_obj(r);
  ant_object_t *func_ptr = js_obj_ptr(func_obj);
  if (!func_ptr || !func_ptr->shape || js_chain_may_override_has_instance(js, func_obj, true)) return false;

  ant_prop_loc_t proto_off = lkp_interned(func_obj, js->intern.prototype);
  if (!proto_off.obj) return false;

  ant_value_t proto = js_prop_load(proto_off);
  if (!is_object_type(proto)) return false;
  if (out_proto) *out_proto = proto;
  
  return true;
}

__attribute__((noinline)) ant_value_t sv_instanceof_ic_miss(
  ant_t *js, ant_value_t l, ant_value_t r, sv_ic_entry_t *ic
);

static inline ant_value_t sv_instanceof_ic_eval(
  ant_t *js, ant_value_t l, ant_value_t r,
  sv_func_t *func, uint8_t *ip
) {
  sv_ic_entry_t *ic = sv_ic_slot_for_operand(js, func, ip, 1);
  
  ant_object_t *lhs_ptr = NULL;
  ant_value_t lhs_proto = Ant_Value_Undefined;
  ant_object_t *lhs_proto_ptr = NULL;
  bool lhs_cacheable = sv_instanceof_lhs_cache_key(l, &lhs_ptr, &lhs_proto, &lhs_proto_ptr);
  
  if (!ic || vtype(r) != kTypeFunction) goto miss;
  
  if (
    ic->epoch != js->ic.epoch || ic->prototype_epoch != js->prototype_write_epoch || 
    ic->cached_aux != (uintptr_t)vdata(r)
  ) goto miss;
  
  if (!lhs_cacheable) {
    if (!is_object_type(l) && vtype(l) != kTypeBuiltin) return Ant_Value_False;
    goto miss;
  }
  
  if (lhs_proto == ic->guard.comparison.receiver_proto) return Ant_Value_True;
  
  if (
    lhs_ptr->shape == ic->cached_shape && lhs_proto_ptr == ic->cached_holder &&
    ic->guard.comparison.object_epoch == js->ic.obj_epoch
  ) return Ant_Value_FromBool(ic->cached_index != 0);

  int found = sv_instanceof_plain_walk(lhs_proto, ic->guard.comparison.receiver_proto);
  if (found >= 0) {
    ic->cached_shape = lhs_ptr->shape;
    ic->cached_holder = lhs_proto_ptr;
    ic->cached_index = (uint32_t)found;
    ic->guard.comparison.object_epoch = js->ic.obj_epoch;
    return Ant_Value_FromBool(found);
  }

miss:
  return sv_instanceof_ic_miss(js, l, r, ic);
}

static inline ant_value_t sv_op_instanceof(
  sv_vm_t *vm, ant_t *js,
  sv_func_t *func, uint8_t *ip
) {
  ant_value_t r = vm->stack[vm->sp - 1];
  ant_value_t l = vm->stack[vm->sp - 2];
  
  ant_value_t res = sv_instanceof_ic_eval(js, l, r, func, ip);
  vm->sp -= 2;
  if (!is_err(res)) vm->stack[vm->sp++] = res;
  
  return res;
}

static inline ant_value_t sv_isproto_ic_eval(
  ant_t *js, ant_value_t proto_obj, ant_value_t obj,
  sv_func_t *func, uint8_t *ip
) {
  sv_ic_entry_t *ic = sv_ic_slot_for_operand(js, func, ip, 1);
  ant_object_t *proto_ptr = is_object_type(proto_obj) ? js_obj_ptr(js_as_obj(proto_obj)) : NULL;
  ant_object_t *obj_ptr = is_object_type(obj) ? js_obj_ptr(js_as_obj(obj)) : NULL;

  if (
    ic && proto_ptr && obj_ptr &&
    ic->epoch == js->ic.epoch &&
    ic->guard.comparison.object_epoch == js->ic.obj_epoch &&
    ic->cached_holder == proto_ptr &&
    (ant_object_t *)(uintptr_t)ic->cached_shape == obj_ptr
  ) {
    return Ant_Value_FromBool(ic->cached_index != 0);
  }

  bool cacheable = false;
  ant_value_t result = js_object_is_prototype_of(js, proto_obj, obj, &cacheable);
  
  if (ic && proto_ptr && obj_ptr && cacheable) {
    ic->cached_holder = proto_ptr;
    ic->cached_shape = (ant_shape_t *)(uintptr_t)obj_ptr;
    ic->cached_index = result == Ant_Value_True ? 1u : 0u;
    ic->epoch = js->ic.epoch;
    ic->guard.comparison.object_epoch = js->ic.obj_epoch;
  }
  return result;
}

static inline ant_value_t sv_op_in(sv_vm_t *vm, ant_t *js) {
  ant_value_t r = vm->stack[--vm->sp];
  ant_value_t l = vm->stack[--vm->sp];
  ant_value_t res = sv_prop_in_value(js, l, r);
  if (!is_err(res)) vm->stack[vm->sp++] = res;
  return res;
}

#ifdef SV_OPS_IMPLEMENTATION

static ant_value_t sv_rel_bigints(ant_t *js, ant_value_t l, ant_value_t r, sv_rel_op_t op) {
  bool left = vtype(l) == kTypeBigInt;
  ant_value_t bigint = left ? l : r, other = left ? r : l;
  
  int order = 0;
  bool ordered = true;

  if (vtype(other) == kTypeString) {
    other = bigint_from_string_literal(js, other);
    if (is_err(other)) return other;
    ordered = vtype(other) == kTypeBigInt;
  }

  if (vtype(other) == kTypeBigInt) order = bigint_compare(js, bigint, other);
  else if (ordered) {
    ant_value_t status = sv_bigint_compare_number(js, bigint, js_to_number(js, other), &ordered, &order);
    if (is_err(status)) return status;
  }

  return Ant_Value_FromBool(ordered && sv_rel_order(left ? order : -order, op));
}

ant_value_t sv_rel_objects(ant_t *js, ant_value_t l, ant_value_t r, sv_rel_op_t op) {
  GC_ROOT_SCOPE(mark, js);
  GC_ROOT_PIN(js, l);
  GC_ROOT_PIN(js, r);
  
  if (!sv_coerce_relational(js, &l, &r)) return Ant_Exception_Current(js);
  if (vtype(l) == kTypeBigInt || vtype(r) == kTypeBigInt) return sv_rel_bigints(js, l, r, op);
  return sv_rel_values(js, l, r, op);
}

ant_value_t sv_instanceof_ic_miss(
  ant_t *js, ant_value_t l, ant_value_t r, sv_ic_entry_t *ic
) {
  ant_object_t *lhs_ptr = NULL;
  ant_value_t lhs_proto = Ant_Value_Undefined;
  ant_object_t *lhs_proto_ptr = NULL;
  
  bool lhs_cacheable = sv_instanceof_lhs_cache_key(l, &lhs_ptr, &lhs_proto, &lhs_proto_ptr);
  bool primitive = !is_object_type(l) && vtype(l) != kTypeBuiltin;
  
  ant_value_t ctor_proto = Ant_Value_Undefined;
  bool rhs_cacheable = ic && (lhs_cacheable || primitive) && sv_instanceof_rhs_ordinary_proto(js, r, &ctor_proto);
  if (rhs_cacheable && lhs_cacheable && !sv_instanceof_chain_has_no_proxy(lhs_proto)) rhs_cacheable = false;
  
  if (rhs_cacheable && primitive) {
    ic->cached_shape = NULL;
    ic->cached_holder = NULL;
    ic->cached_index = 0;
    ic->epoch = js->ic.epoch;
    ic->cached_aux = (uintptr_t)vdata(r);
    ic->guard.comparison.receiver_proto = ctor_proto;
    ic->guard.comparison.object_epoch = js->ic.obj_epoch;
    ic->prototype_epoch = js->prototype_write_epoch;
    return Ant_Value_False;
  }
  
  ant_value_t res = rhs_cacheable ? Ant_Value_FromBool(js_instance_of_proto(js, l, ctor_proto)) : do_instanceof(js, l, r);
  if (!rhs_cacheable) lhs_cacheable = sv_instanceof_lhs_cache_key(l, &lhs_ptr, &lhs_proto, &lhs_proto_ptr);

  if (!is_err(res) && rhs_cacheable && lhs_cacheable && vtype(res) == kTypeBool) {
    ic->cached_shape = lhs_ptr->shape;
    ic->cached_holder = lhs_proto_ptr;
    ic->cached_index = (uint32_t)(vdata(res) ? 1u : 0u);
    ic->epoch = js->ic.epoch;
    ic->cached_aux = (uintptr_t)vdata(r);
    ic->guard.comparison.receiver_proto = ctor_proto;
    ic->guard.comparison.object_epoch = js->ic.obj_epoch;
    ic->prototype_epoch = js->prototype_write_epoch;
  }

  return res;
}

#endif
