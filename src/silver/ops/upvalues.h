#pragma once

#include "internal.h"
#include "silver/engine.h"
#include "silver/jit.h"
#include "silver/upvalues.h"
#include "eval_env.h"

static constexpr unsigned SV_CAPTURE_SHORT_WALK = 8;

static inline ant_value_t sv_mkprop_interned_exact_key(
  ant_t *js, ant_value_t obj,
  const char *interned_key, const char *fallback_key,
  size_t fallback_len, ant_value_t val, uint8_t attrs
) {
  if (!interned_key) interned_key = intern_string(js, fallback_key, fallback_len);
  if (!interned_key) return js_mkerr(js, "oom");
  return mkprop_interned_exact(js, obj, interned_key, val, attrs);
}

static inline ant_value_t sv_define_function_length(ant_t *js, ant_value_t func_obj, double length) {
  return sv_mkprop_interned_exact_key(
    js, func_obj,
    js->intern.length, "length", 6,
    Ant_Value_FromNumber(length), ANT_PROP_ATTR_CONFIGURABLE
  );
}

static inline ant_value_t sv_setup_function_prototype_with_parent(
  ant_t *js, ant_value_t func_obj,
  ant_value_t func_val, ant_value_t parent_proto
) {
  ant_value_t proto_obj = js_mkobj_with_proto(js, parent_proto);
  if (is_err(proto_obj)) return proto_obj;

  if (!js_func_closure(func_val)->func->is_generator) {
    ant_value_t set_ctor = sv_mkprop_interned_exact_key(
      js, proto_obj,
      js->intern.constructor, "constructor", 11,
      func_val, ANT_PROP_ATTR_WRITABLE | ANT_PROP_ATTR_CONFIGURABLE
    );
    if (is_err(set_ctor)) return set_ctor;
  }

  ant_value_t set_proto = sv_mkprop_interned_exact_key(
    js, func_obj,
    js->intern.prototype, "prototype", 9,
    proto_obj, ANT_PROP_ATTR_WRITABLE
  );
  
  if (is_err(set_proto)) return set_proto;
  return Ant_Value_Undefined;
}

static inline ant_value_t sv_get_current_closure_module_ctx(ant_t *js, ant_value_t parent_func) {
  if (vtype(parent_func) == kTypeFunction) {
    sv_closure_t *pc = js_func_closure(parent_func);
    if (is_object_type(pc->module_ctx)) return pc->module_ctx;
    if (pc->func_obj) {
      ant_value_t module_ctx = js_get_slot(pc->func_obj, SLOT_MODULE_CTX);
      if (is_object_type(module_ctx)) return module_ctx;
    }
  }

  return js_module_eval_active_ctx(js);
}

static inline void sv_init_closure_function_object(
  ant_t *js,
  sv_closure_t *closure,
  ant_value_t func_val,
  ant_value_t module_ctx
) {
  sv_func_t *child = closure->func;
  gc_remember_closure(js, closure);
  
  ant_value_t func_obj = mkobj(js, 0);
  closure->func_obj = func_obj;
  if (is_err(func_obj) || !child) return;

  js_mark_constructor(
    func_obj,
    !child->is_arrow && !child->is_method && !child->is_generator && !child->is_async
  );
  
  sv_define_function_length(js, func_obj, (double)child->function_length);

  if (!(closure->call_flags & SV_CALL_HAS_BOUND_ARGS) && closure->u.pending.name) {
    js_set_function_name(js, func_val, closure->u.pending.name, closure->u.pending.len);
    closure->u.pending.name = NULL;
    closure->u.pending.len = 0;
  }

  if (is_object_type(module_ctx)) js_set_slot_wb(js, func_obj, SLOT_MODULE_CTX, module_ctx);

  if (child->is_generator || (!child->is_arrow && !child->is_method && !child->is_async)) {
    ant_value_t parent_proto = child->is_async
      ? js->sym.async_generator_proto
      : (child->is_generator ? js->sym.generator_proto : js->sym.object_proto);
    (void)sv_setup_function_prototype_with_parent(js, func_obj, func_val, parent_proto);
  }

  if (child->is_async && child->is_generator) {
    js_set_slot(func_obj, SLOT_ASYNC, Ant_Value_True);
    ant_value_t async_generator_proto = js_get_slot(js->global, SLOT_ASYNC_GENERATOR_PROTO);
    if (is_object_type(async_generator_proto)) js_set_proto_init(func_obj, async_generator_proto);
  }
  
  else if (child->is_async) {
    js_set_slot(func_obj, SLOT_ASYNC, Ant_Value_True);
    ant_value_t async_proto = js_get_slot(js->global, SLOT_ASYNC_PROTO);
    if (is_object_type(async_proto)) js_set_proto_init(func_obj, async_proto);
  }
  
  else if (child->is_generator) {
    ant_value_t generator_proto = js_get_slot(js->global, SLOT_GENERATOR_PROTO);
    if (is_object_type(generator_proto)) js_set_proto_init(func_obj, generator_proto);
  }
  
  else {
    ant_value_t func_proto = js_get_slot(js->global, SLOT_FUNC_PROTO);
    if (vtype(func_proto) == kTypeFunction) js_set_proto_init(func_obj, func_proto);
  }
}

static inline ant_value_t sv_upval_tdz_error(ant_t *js) {
  return js_mkerr_typed(js, JS_ERR_REFERENCE, "Cannot access variable before initialization");
}

static inline ant_value_t sv_op_get_upval(
  sv_vm_t *vm, sv_frame_t *frame,
  ant_t *js, uint8_t *ip
) {
  uint16_t idx = sv_get_u16(ip + 1);
  sv_upvalue_t *uv = frame->upvalues[idx];
  ant_value_t val = *uv->location;
  
  if (val == SV_TDZ) return sv_upval_tdz_error(js);
  
  if (vtype(val) == kTypeString && str_is_heap_builder(val)) {
    val = str_materialize(js, val);
    if (is_err(val)) return val;
  }
  
  vm->stack[vm->sp++] = val;
  return Ant_Value_Undefined;
}

static inline void sv_op_get_upval_val(sv_vm_t *vm, sv_frame_t *frame, uint8_t *ip) {
  uint16_t idx = sv_get_u16(ip + 1);
  vm->stack[vm->sp++] = (ant_value_t)(uintptr_t)frame->upvalues[idx];
}

static inline ant_value_t sv_op_put_upval(sv_vm_t *vm, sv_frame_t *frame, uint8_t *ip) {
  uint16_t idx = sv_get_u16(ip + 1);
  sv_upvalue_t *uv = frame->upvalues[idx];
  
  if (__builtin_expect(*uv->location == SV_TDZ, 0)) return sv_upval_tdz_error(vm->js);
  ant_value_t val = vm->stack[--vm->sp];
  sv_upvalue_store(vm->js, uv, val);
  
  return Ant_Value_Undefined;
}

static inline ant_value_t sv_op_set_upval(sv_vm_t *vm, sv_frame_t *frame, uint8_t *ip) {
  uint16_t idx = sv_get_u16(ip + 1);
  sv_upvalue_t *uv = frame->upvalues[idx];
  
  if (__builtin_expect(*uv->location == SV_TDZ, 0)) return sv_upval_tdz_error(vm->js);
  ant_value_t val = vm->stack[vm->sp - 1];
  sv_upvalue_store(vm->js, uv, val);
  
  return Ant_Value_Undefined;
}

static inline ant_value_t sv_op_close_upval(sv_vm_t *vm, sv_frame_t *frame, uint8_t *ip) {
  uint16_t idx = sv_get_u16(ip + 1);
  ant_value_t *slot = sv_frame_slot_ptr(frame, idx);
  
  if (!slot) return Ant_Value_Undefined;
  sv_close_upvalues_from_slot(vm, slot);

  return Ant_Value_Undefined;
}

static inline sv_upvalue_t *sv_open_upvalue_at(sv_vm_t *vm, sv_upvalue_t **pp, ant_value_t *slot) {
  sv_upvalue_t *uv = *pp;
  if (uv && uv->location == slot) return uv;

  uv = js_upvalue_alloc(vm->js);
  if (!uv) return NULL;
  uv->location = slot;
  uv->next = *pp;
  *pp = uv;

  return uv;
}

static inline bool sv_capture_hint_holds(ant_t *js, const sv_upvalue_t *uv, const ant_value_t *slot) {
  return uv && fixed_arena_contains(&js->upvalue_arena, uv) && uv->location == slot;
}

static inline void sv_remember_capture(sv_vm_t *vm, size_t index, sv_upvalue_t *uv) {
  vm->capture_hints[index] = uv;
  vm->capture_hinted[index / 64] |= UINT64_C(1) << (index % 64);
}

static sv_upvalue_t **sv_capture_hinted_above(sv_vm_t *vm, size_t index, sv_upvalue_t **fallback) {
  const ant_value_t *top = vm->open_upvalues->location;
  size_t end = sv_slot_in_vm_stack(vm, top) ? (size_t)(top - vm->stack) + 1 : (size_t)vm->stack_size;

  for (size_t i = index + 1; i < end;) {
    uint64_t hinted = vm->capture_hinted[i / 64] >> (i % 64);
    if (!hinted) {
      i = (i / 64 + 1) * 64;
      continue;
    }

    i += (size_t)__builtin_ctzll(hinted);
    if (i >= end) break;
    if (sv_capture_hint_holds(vm->js, vm->capture_hints[i], vm->stack + i)) return &vm->capture_hints[i]->next;

    vm->capture_hinted[i / 64] &= ~(UINT64_C(1) << (i % 64));
    i++;
  }

  return fallback;
}

__attribute__((noinline))
static sv_upvalue_t *sv_capture_upvalue_deep(sv_vm_t *vm, sv_upvalue_t **pp, ant_value_t *slot) {
  if (!sv_slot_in_vm_stack(vm, slot)) {
    while (*pp && (uintptr_t)(*pp)->location > (uintptr_t)slot) pp = &(*pp)->next;
    return sv_open_upvalue_at(vm, pp, slot);
  }

  size_t index = (size_t)(slot - vm->stack);
  sv_upvalue_t *hint = vm->capture_hints[index];
  if (sv_capture_hint_holds(vm->js, hint, slot)) return hint;

  pp = sv_capture_hinted_above(vm, index, pp);
  unsigned budget = 64;
  while (*pp && (uintptr_t)(*pp)->location > (uintptr_t)slot && budget--) pp = &(*pp)->next;

  while (*pp && (uintptr_t)(*pp)->location > (uintptr_t)slot) {
    sv_upvalue_t *above = *pp;
    if (sv_slot_in_vm_stack(vm, above->location))
      sv_remember_capture(vm, (size_t)(above->location - vm->stack), above);
    pp = &above->next;
  }

  sv_upvalue_t *uv = sv_open_upvalue_at(vm, pp, slot);
  if (uv) sv_remember_capture(vm, index, uv);

  return uv;
}

static inline sv_upvalue_t *sv_capture_upvalue(sv_vm_t *vm, ant_value_t *slot) {
  sv_upvalue_t **pp = &vm->open_upvalues;
  unsigned budget = SV_CAPTURE_SHORT_WALK;

  while (*pp && (uintptr_t)(*pp)->location > (uintptr_t)slot) {
    if (__builtin_expect(--budget == 0, 0)) return sv_capture_upvalue_deep(vm, pp, slot);
    pp = &(*pp)->next;
  }

  return sv_open_upvalue_at(vm, pp, slot);
}

static inline sv_closure_t *sv_closure_init(
  ant_t *js, sv_func_t *child, ant_value_t this_val
) {
  sv_closure_t *closure = js_closure_alloc_hot(js);
  if (!closure) return NULL;

  if (__builtin_expect(child->has_closure, 1)) sv_func_note_multi_closure(child);
  else child->has_closure = true;
  
  closure->func = child;
  closure->bound_this = child->is_arrow ? this_val : Ant_Value_Undefined;
  closure->bound_argc = 0;
  closure->super_val = Ant_Value_Undefined;
  closure->call_flags = child->is_arrow ? SV_CALL_IS_ARROW : 0;

  if (child->upvalue_count > 0) closure->upvalues = child->upvalue_count <= SV_CLOSURE_INLINE_UPVALS
    ? closure->inline_upvals
    : calloc((size_t)child->upvalue_count, sizeof(sv_upvalue_t *));

  return closure;
}

static inline void sv_closure_finish_init(
  ant_t *js, sv_closure_t *closure, ant_value_t func_val,
  ant_value_t parent_func, const char *name, uint32_t name_len,
  ant_value_t eval_env, bool attach_eval_env
) {
  closure->module_ctx = sv_get_current_closure_module_ctx(js, parent_func);
  closure->func_obj = 0;
  closure->u.pending.name = name;
  closure->u.pending.len = name_len;

  if (attach_eval_env) {
    ant_value_t func_obj = sv_closure_materialize_func_obj(js, closure, func_val);
    if (is_object_type(func_obj)) {
      js_set_slot_wb(js, func_obj, SLOT_EVAL_ENV, eval_env);
      closure->call_flags |= SV_CALL_HAS_EVAL_ENV;
    }
  }
}

static inline void sv_closure_link_arguments(ant_t *js, sv_frame_t *frame, sv_closure_t *closure) {
  for (int i = 0; i < closure->func->upvalue_count; i++)
    if (closure->func->upval_descs[i].is_local && !closure->func->upval_descs[i].by_value)
      js_arguments_link_upvalue(js, frame, closure->upvalues[i]);
}

__attribute__((noinline))
static ant_value_t sv_op_closure(
  sv_vm_t *vm, ant_t *js, sv_frame_t *frame,
  sv_func_t *func, uint8_t *ip
) {
  uint32_t idx = sv_get_u32(ip + 1);
  sv_func_t *child = (sv_func_t *)vptr(func->constants[idx]);

  sv_closure_t *closure = sv_closure_init(js, child, frame->this_val);
  if (!closure) return Ant_Exception_Current(js);

  for (int i = 0; i < child->upvalue_count; i++) {
    sv_upval_desc_t *desc = &child->upval_descs[i];
    if (desc->is_local && desc->by_value) {
      ant_value_t *slot = sv_frame_slot_ptr(frame, desc->index);
      closure->upvalues[i] = (sv_upvalue_t *)(uintptr_t)(slot ? *slot : Ant_Value_Undefined);
    } else if (desc->is_local) {
      ant_value_t *slot = sv_frame_slot_ptr(frame, desc->index);
      if (!slot) slot = frame->bp;
      closure->upvalues[i] = sv_capture_upvalue(vm, slot);
      if (!closure->upvalues[i]) return Ant_Error_CreateOutOfMemory(js);
    } else closure->upvalues[i] = frame->upvalues[desc->index];
  }

  ant_value_t func_val = mkref(kTypeFunction, closure);
  vm->stack[vm->sp++] = func_val;
  
  ant_value_t eval_env = sv_frame_eval_env(js, frame);
  if (*ip == OP_CLOSURE_EVAL) {
    eval_env = sv_eval_capture_closure_env(vm, js, frame, sv_get_u32(ip + 5));
    if (is_err(eval_env)) return eval_env;
    if (vtype(frame->arguments_obj) != kTypeUndefined && !sv_frame_is_strict(frame)) sv_closure_link_arguments(js, frame, closure);
  }
  
  GC_ROOT_SAVE(mark, js);
  if (*ip == OP_CLOSURE_EVAL) GC_ROOT_PIN(js, eval_env);
  
  sv_closure_finish_init(
    js, closure, func_val, frame->callee, NULL, 0,
    eval_env, eval_env != js->global
  );
  
  GC_ROOT_RESTORE(js, mark);
  return Ant_Value_Undefined;
}

static inline ant_value_t sv_op_closure_args(
  sv_vm_t *vm, ant_t *js, sv_frame_t *frame,
  sv_func_t *func, uint8_t *ip
) {
  ant_value_t result = sv_op_closure(vm, js, frame, func, ip);
  if (is_err(result) || vtype(frame->arguments_obj) == kTypeUndefined) return result;

  sv_closure_link_arguments(js, frame, js_func_closure(vm->stack[vm->sp - 1]));
  return result;
}
