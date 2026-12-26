#pragma once

#include "realm.h"
#include "handles.h"
#include "interrupt.h"

#include "silver/vm.h"
#include "silver/engine.h"
#include "silver/feedback.h"
#include "modules/async_context.h"
#include "../../src/silver/ops/async.h"

static constexpr int SV_CALL_INLINE_ARGS_CAP = 4;

static inline ant_value_t sv_call_resolve_closure(
  sv_vm_t *vm, ant_t *js, sv_closure_t *closure, 
  ant_value_t callee_func, sv_call_ctx_t *ctx, ant_value_t *out_this
);

static inline ant_value_t sv_call_closure_after_jit(
  sv_vm_t *vm, ant_t *js, sv_closure_t *closure, 
  ant_value_t callee_func, sv_call_ctx_t *ctx, ant_value_t *out_this
);

ant_value_t Ant_Silver_InvokeNativeScoped(ant_t *js, ant_cfunc_t fn, ant_value_t this_val, ant_value_t func, ant_call_params_t);
ant_value_t sv_invoke_builtin_in_realm(ant_t *js, const ant_cfunc_meta_t *meta, ant_value_t this_val, ant_value_t func, ant_call_params_t);

static inline ant_value_t sv_call_native_this(ant_t *js, ant_cfunc_t fn, ant_value_t this_val, ant_args_t) {
  return fn(js, args, nargs, Ant_Value_Undefined, this_val, Ant_Value_Undefined);
}

static inline ant_value_t Ant_Silver_FinishNativeCall(ant_t *js, ant_value_t result) {
  if (is_err(result)) Ant_Exception_Set(js, result);
  else if (Ant_Exception_Pending(js)) result = Ant_Exception_Current(js);
  return result;
}

static inline bool sv_check_c_stack_overflow(ant_t *js) {
  return ant_stack_address() < (uintptr_t)js->cstk.floor;
}

static inline __attribute__((always_inline)) ant_value_t sv_invoke_native(
  ant_t *js, ant_cfunc_t fn, ant_value_t this_val, ant_value_t func, ant_call_params_t
) {
  if (__builtin_expect(sv_check_c_stack_overflow(js), 0))
    return Ant_Error_CreateStackOverflow(js);

  if (__builtin_expect(Ant_Exception_Pending(js), 0))
    return Ant_Silver_InvokeNativeScoped(js, fn, this_val, func, args, nargs, new_target);

  sv_vm_t *vm = js->vm;
  if (gc_value_is_heap_ref(new_target) && vm) {
    sv_native_frame_t frame = { .caller = vm->native_frame, .new_target = new_target };
    vm->native_frame = &frame;
    
    ant_value_t result = fn(js, args, nargs, new_target, this_val, func);
    vm->native_frame = frame.caller;
    
    return Ant_Silver_FinishNativeCall(js, result);
  }

  ant_value_t result = fn(js, args, nargs, new_target, this_val, func);
  return Ant_Silver_FinishNativeCall(js, result);
}

static inline __attribute__((always_inline)) ant_value_t sv_invoke_builtin(
  ant_t *js, ant_value_t builtin, ant_value_t this_val, ant_value_t func, ant_call_params_t
) {
  const ant_cfunc_meta_t *meta = js_as_cfunc_meta(builtin);
  if (__builtin_expect(ant_cfunc_meta_realm(meta) != js->builtin_realm, 0))
    return sv_invoke_builtin_in_realm(js, meta, this_val, func, args, nargs, new_target);
  return sv_invoke_native(js, meta->fn, this_val, func, args, nargs, new_target);
}

static inline void sv_vm_maybe_checkpoint_microtasks(ant_t *js) {
  if (!js || js->microtasks_draining || js->vm_exec_depth != 0 || js->jit_active_depth != 0) return;
  
  if (__builtin_expect(Ant_Exception_Pending(js), 0)) {
    Ant_AsyncContext_Settle(js);
    return;
  }
  
  js_maybe_drain_microtasks(js);
}

typedef enum {
  SV_CALL_EXEC_NATIVE = 0,
  SV_CALL_EXEC_UNCURRIED_NATIVE,
  SV_CALL_EXEC_PROXY_APPLY,
  SV_CALL_EXEC_PROXY_CONSTRUCT,
  SV_CALL_EXEC_DEFAULT_CTOR,
  SV_CALL_EXEC_CLOSURE,
} sv_call_exec_kind_t;

typedef struct {
  sv_call_exec_kind_t kind;
  ant_value_t func;
  sv_closure_t *closure;
  sv_call_ctx_t ctx;
  ant_value_t inline_args[SV_CALL_INLINE_ARGS_CAP];
} sv_call_plan_t;

ant_value_t sv_jit_try_compile_and_call(sv_vm_t *vm, ant_t *js,
  sv_closure_t *closure, ant_value_t callee_func,
  sv_call_ctx_t *ctx, ant_value_t *out_this
);

static inline ant_value_t *sv_prepend_bound_args(
  sv_closure_t *closure, ant_value_t *args, int argc, int *out_total, ant_value_t *inline_args
) {
  int total = closure->bound_argc + argc;
  ant_value_t *combined = total <= SV_CALL_INLINE_ARGS_CAP
    ? inline_args : (ant_value_t *)malloc(sizeof(ant_value_t) * (size_t)total);

  if (!combined) { 
    *out_total = argc; 
    return NULL; 
  }
  
  ant_value_t *out = combined;
  for (int i = 0; i < closure->bound_argc; i++) *out++ = closure->u.bound_argv[i];
  for (int i = 0; i < argc; i++) *out++ = args[i];

  *out_total = total;
  return combined;
}

static inline bool sv_call_mode_is_construct(sv_call_mode_t mode) {
  return mode == SV_CALL_MODE_CONSTRUCT;
}

static inline ant_value_t sv_call_normalize_this(ant_t *js, ant_value_t this_val, sv_call_mode_t mode) {
  if (mode == SV_CALL_MODE_NORMAL && sv_is_nullish_this(this_val)) return Ant_Value_Undefined;
  return this_val;
}

ant_value_t sv_construct_fallback_proto_slow(ant_t *js, ant_value_t source);

__attribute__((always_inline))
static inline ant_value_t sv_construct_fallback_proto(ant_t *js, ant_value_t source) {
  const sv_closure_t *closure = vtype(source) == kTypeFunction ? js_func_closure(source) : NULL;
  if (closure && closure->func) return ant_realm_object_proto(js, closure->func->realm);
  if (closure && (closure->call_flags & SV_CALL_IS_DEFAULT_CTOR)) return js->sym.object_proto;
  return sv_construct_fallback_proto_slow(js, source);
}

static inline ant_value_t sv_construct_prototype_from_object(
  ant_t *js, ant_value_t proto_source, ant_object_t *ptr
) {
  ant_value_t proto = Ant_Value_Undefined;

  int32_t slot = ptr && !ptr->flags.is_exotic && ptr->shape
    ? ant_shape_lookup_interned(ptr->shape, js->intern.prototype) : -1;

  if (
    slot < 0 && js_proxy_plain_prototype(js, proto_source, &proto) &&
    (is_object_type(proto) || vtype(proto) == kTypeUndefined)
  ) return is_object_type(proto) ? proto : sv_construct_fallback_proto(js, proto_source);

  const ant_shape_prop_t *prop = slot >= 0
    ? ant_shape_prop_at(ptr->shape, (uint32_t)slot) : NULL;

  if (prop && !prop->has_getter && !prop->has_setter)
    proto = ant_object_prop_get_unchecked(ptr, (uint32_t)slot);
  else
    proto = js_getprop_fallback(js, proto_source, "prototype");

  if (is_err(proto) || is_object_type(proto)) return proto;
  return vtype(proto) == kTypeBuiltin ? js_cfunc_promote(js, proto) : sv_construct_fallback_proto(js, proto_source);
}

static inline bool sv_construct_prototype_data(
  ant_t *js, ant_object_t *ptr, sv_func_t *func, ant_value_t *out
) {
  if (!func || !ptr || ptr->flags.is_exotic || !ptr->shape) return false;
  
  sv_func_sidecar_t *sidecar = sv_func_ensure_sidecar(func);
  if (!sidecar) return false;

  if (ptr->shape != sidecar->ctor_proto_shape) {
    int32_t found = ant_shape_lookup_interned(ptr->shape, js->intern.prototype);
    if (found < 0 || (uint32_t)found >= ptr->prop_count) return false;
    
    const ant_shape_prop_t *prop = ant_shape_prop_at(ptr->shape, (uint32_t)found);
    if (!prop || prop->has_getter || prop->has_setter) return false;

    if (!sidecar->ctor_proto_shape_registered) {
      if (!func->unit && !sv_ic_shape_ref_register(js, &sidecar->ctor_proto_shape)) return false;
      sidecar->ctor_proto_shape_registered = true;
    }
    
    ant_shape_retain(ptr->shape);
    if (sidecar->ctor_proto_shape) ant_shape_release(sidecar->ctor_proto_shape);
    
    sidecar->ctor_proto_shape = ptr->shape;
    sidecar->ctor_proto_slot = (uint32_t)found;
  }

  ant_value_t proto = ant_object_prop_get_unchecked(ptr, sidecar->ctor_proto_slot);
  if (__builtin_expect(!is_object_type(proto), 0))
    proto = vtype(proto) == kTypeBuiltin ? js_cfunc_promote(js, proto) : ant_realm_object_proto(js, func->realm);
  *out = proto;
  
  return true;
}

static inline ant_value_t sv_construct_prototype_cached(
  ant_t *js, ant_value_t proto_source, ant_object_t *ptr, sv_func_t *func
) {
  ant_value_t proto;
  if (sv_construct_prototype_data(js, ptr, func, &proto)) return proto;
  return sv_construct_prototype_from_object(js, proto_source, ptr);
}

static inline ant_value_t sv_construct_prototype_from(
  ant_t *js, ant_value_t proto_source
) {
  ant_value_t source_obj = Ant_Value_Undefined;
  uint8_t source_type = vtype(proto_source);

  if (source_type == kTypeFunction) source_obj = js_func_obj(proto_source);
  else if (source_type == kTypeObject) source_obj = proto_source;

  ant_object_t *ptr = is_object_type(source_obj)
    ? js_obj_ptr(source_obj) : NULL;
  return sv_construct_prototype_from_object(js, proto_source, ptr);
}

static inline uint8_t sv_construct_slots_of(ant_value_t callee) {
  return sv_closure_construct_slots(vtype(callee) == kTypeFunction ? js_func_closure(callee) : NULL);
}

static inline ant_value_t sv_prepare_construct_meta(
  ant_t *js, ant_value_t func, ant_value_t requested_new_target, ant_value_t *effective_new_target
) {
  sv_closure_t *closure = vtype(func) == kTypeFunction ? js_func_closure(func) : NULL;
  bool bound = closure && (closure->call_flags & (SV_CALL_HAS_BOUND_THIS | SV_CALL_HAS_BOUND_ARGS));

  if (closure && !bound) {
    if (effective_new_target) *effective_new_target = requested_new_target;
    sv_func_t *source_func = closure->func;

    if (requested_new_target != func) {
      source_func = vtype(requested_new_target) == kTypeFunction ? js_func_closure(requested_new_target)->func : NULL;
      if (!source_func) return sv_construct_prototype_from(js, requested_new_target);
    }

    ant_value_t func_obj = js_func_obj(requested_new_target);
    ant_object_t *ptr = is_object_type(func_obj) ? js_obj_ptr(func_obj) : NULL;
    
    return sv_construct_prototype_cached(js, requested_new_target, ptr, source_func);
  }

  ant_value_t target = bound ? js_resolve_bound_target_known_bound(func) : func;
  ant_value_t new_target = requested_new_target == func ? target : requested_new_target;

  if (effective_new_target) *effective_new_target = new_target;

  if (
    requested_new_target == func &&
    vtype(target) == kTypeObject && is_proxy(target)
  ) return Ant_Value_Undefined;

  ant_value_t proto_source =
    requested_new_target == func
    ? target : requested_new_target;

  uint8_t source_type = vtype(proto_source);

  if (
    source_type != kTypeFunction && source_type != kTypeBuiltin &&
    !is_object_type(proto_source)
  ) return Ant_Value_Undefined;

  return sv_construct_prototype_from(js, proto_source);
}

typedef struct {
  ant_value_t seed;
  ant_value_t dirty;
  uint32_t epoch;
} sv_construct_pending_t;

static inline sv_construct_pending_t sv_construct_pending_enter(ant_t *js, ant_value_t seed, bool settled) {
  sv_construct_pending_t outer = { js->construct_seed, js->construct_dirty_seed, js->prototype_write_epoch };
  if (__builtin_expect(!js->construct_pending_used, 0)) sv_construct_pending_first(js);
  js->construct_seed = seed;
  js->construct_dirty_seed = settled ? 0 : seed;
  return outer;
}

static inline void sv_construct_pending_leave(ant_t *js, const sv_construct_pending_t *outer) {
  bool written = js->prototype_write_epoch != outer->epoch;
  js->construct_seed = outer->seed;
  js->construct_dirty_seed = written && outer->seed ? outer->seed : outer->dirty;
}

typedef enum {
  SV_CONSTRUCT_GENERIC,
  SV_CONSTRUCT_SEEDED,
  SV_CONSTRUCT_SEEDED_PENDING,
} sv_construct_route_t;

__attribute__((always_inline))
static inline bool sv_new_target_plain_prototype(ant_t *js, ant_value_t new_target, ant_value_t *proto) {
  ant_object_t *ptr = (ant_object_t *)vptr(js_func_obj(new_target));
  if (ptr->flags.is_exotic || !ptr->shape) return false;
  bool cached;
  [[clang::always_inline]]
  cached = sv_construct_prototype_data(js, ptr, js_func_closure(new_target)->func, proto);
  if (cached) return true;

  int32_t slot = ant_shape_lookup_interned(ptr->shape, js->intern.prototype);
  const ant_shape_prop_t *prop = slot >= 0 ? ant_shape_prop_at(ptr->shape, (uint32_t)slot) : NULL;
  if (!prop || prop->has_getter || prop->has_setter) return false;

  ant_value_t value = ant_object_prop_get_unchecked(ptr, (uint32_t)slot);
  if (__builtin_expect(!is_object_type(value), 0))
    value = vtype(value) == kTypeBuiltin ? js_cfunc_promote(js, value) : sv_construct_fallback_proto(js, new_target);
  *proto = value;
  return true;
}

__attribute__((always_inline))
static inline sv_construct_route_t sv_construct_route(
  ant_t *js, ant_value_t func, ant_value_t new_target, ant_value_t *proto
) {
  if (vtype(func) != kTypeFunction || vtype(new_target) != kTypeFunction) return SV_CONSTRUCT_GENERIC;
  const sv_closure_t *closure = js_func_closure(func);
  
  const sv_func_t *fn = closure->func;
  uint32_t bound = SV_CALL_HAS_BOUND_THIS | SV_CALL_HAS_BOUND_ARGS;
  
  const sv_closure_t *target = js_func_closure(new_target);
  bool plain = !((closure->call_flags | target->call_flags) & bound) && sv_new_target_plain_prototype(js, new_target, proto);
  
  if (!fn) {
    if (closure->call_flags || !plain) return SV_CONSTRUCT_GENERIC;
    return *proto != sv_construct_fallback_proto(js, new_target) ? SV_CONSTRUCT_SEEDED : SV_CONSTRUCT_GENERIC;
  }
  
  if (!fn->is_derived_ctor && !(closure->call_flags & SV_CALL_IS_DEFAULT_CTOR)) return SV_CONSTRUCT_SEEDED;
  if (closure->call_flags & (SV_CALL_IS_ARROW | SV_CALL_IS_UNCURRY | bound)) return SV_CONSTRUCT_GENERIC;
  
  if (target->call_flags & bound) return SV_CONSTRUCT_GENERIC;
  if ((target->call_flags & SV_CALL_IS_DEFAULT_CTOR) || (target->func && target->func->is_class_ctor)) return SV_CONSTRUCT_SEEDED;

  if (fn->is_generator || fn->is_async) return SV_CONSTRUCT_GENERIC;
  return plain ? SV_CONSTRUCT_SEEDED_PENDING : SV_CONSTRUCT_GENERIC;
}

static inline ant_value_t sv_call_resolve_bound(
  ant_t *js, sv_closure_t *closure,
  sv_call_ctx_t *ctx, sv_call_mode_t mode, ant_value_t *inline_args
) {
  uint32_t flags = closure->call_flags;

  if (flags & SV_CALL_IS_ARROW) ctx->this_val = closure->bound_this;
  else if (!sv_call_mode_is_construct(mode) && (flags & SV_CALL_HAS_BOUND_THIS))
    ctx->this_val = closure->bound_this;

  if ((flags & SV_CALL_HAS_BOUND_ARGS) && closure->bound_argc > 0) {
    int total;
    ant_value_t *combined = sv_prepend_bound_args(
      closure, ctx->args, ctx->argc,
      &total, inline_args
    );
    if (!combined) return Ant_Error_CreateOutOfMemory(js);
    ctx->args  = combined;
    ctx->argc  = total;
    if (combined != inline_args) ctx->alloc = combined;
  }

  if (flags & SV_CALL_HAS_SUPER) ctx->super_val = closure->super_val;
  return Ant_Value_Undefined;
}

static inline void sv_call_cleanup(ant_t *js, sv_call_ctx_t *ctx) {
  if (ctx->alloc) { free(ctx->alloc); ctx->alloc = NULL; }
}

static inline bool sv_super_constructor_fast(ant_value_t constructor, ant_value_t *parent) {
  if (__builtin_expect(vtype(constructor) != kTypeFunction, 0)) return false;
  ant_value_t func_obj = js_func_closure(constructor)->func_obj;
  if (__builtin_expect(func_obj == 0, 0)) return false;
  
  const ant_object_t *object = (const ant_object_t *)vptr(func_obj);
  if (__builtin_expect(!object->shape, 0)) return false;
  
  *parent = ant_shape_proto(object->shape);
  return true;
}

static inline ant_value_t sv_super_construct_parent(
  sv_vm_t *vm, ant_t *js, ant_value_t parent, ant_value_t this_val,
  ant_value_t *args, int argc, ant_value_t new_target
) {
  if (__builtin_expect(this_val == js->construct_dirty_seed, 0))
    return sv_super_construct_unsettled(vm, js, parent, this_val, args, argc, new_target);

  ant_value_t super_this = this_val;
  ant_value_t result = sv_vm_call(vm, js, parent, this_val, args, argc, &super_this, new_target);
  return is_err(result) || sv_is_construct_result(result) ? result : super_this;
}

__attribute__((always_inline))
static inline ant_value_t sv_super_construct(
  sv_vm_t *vm, ant_t *js, ant_value_t constructor, ant_value_t this_val,
  ant_value_t *args, int argc, ant_value_t new_target
) {
  ant_value_t parent;
  if (__builtin_expect(!sv_super_constructor_fast(constructor, &parent), 0))
    return sv_super_construct_slow(vm, js, constructor, this_val, args, argc, new_target);
  return sv_super_construct_parent(vm, js, parent, this_val, args, argc, new_target);
}

static inline ant_value_t sv_native_closure_cfunc(ant_value_t func) {
  if (vtype(func) != kTypeFunction) return 0;
  
  sv_closure_t *closure = js_func_closure(func);
  if (closure->func || closure->call_flags) return 0;
  if (closure->native.cfunc) return closure->native.cfunc;

  ant_extra_slot_t *slot = ant_object_extra_slot((ant_object_t *)vptr(js_func_obj(func)), SLOT_CFUNC);
  const ant_cfunc_meta_t *meta = slot && vtype(slot->value) == kTypeBuiltin ? js_as_cfunc_meta(slot->value) : NULL;
  if (!meta || !meta->fn) return 0;
  
  closure->native.cfunc = slot->value;
  closure->native.fn = meta->fn;
  
  return slot->value;
}

static inline bool sv_native_direct_allowed(const ant_t *js) {
  return vtype(js->exception) == kTypeUndefined && !ant_realm_multiple(js);
}

static inline ant_value_t sv_call_value(ant_t *js, ant_value_t fn, ant_value_t this_val, ant_args_t) {
  if (vtype(fn) == kTypeBuiltin) return sv_invoke_builtin(js, fn, this_val, fn, args, nargs, Ant_Value_Undefined);
  return sv_vm_call(js->vm, js, fn, this_val, args, nargs, NULL, Ant_Value_Undefined);
}

static inline bool sv_closure_is_plain_sync(const sv_closure_t *closure) {
  return 
    closure && closure->call_flags == 0 && closure->func &&
    !closure->func->is_async && !closure->func->is_generator;
}

typedef struct {
  ant_value_t func;
  ant_value_t this_val;
  ant_value_t super_val;
  sv_closure_t *closure;
  bool stack_overflow;
} sv_callback_t;

static constexpr uint32_t SV_CALLBACK_DIRECT_FLAGS = 
  SV_CALL_IS_ARROW        | 
  SV_CALL_HAS_SUPER       | 
  SV_CALL_BORROWED_UPVALS | 
  SV_CALL_HAS_EVAL_ENV;

static inline sv_callback_t sv_callback_prepare(ant_t *js, ant_value_t func, ant_value_t this_val) {
  sv_callback_t cb = { func, this_val, Ant_Value_Undefined, NULL, false };
  if (vtype(func) != kTypeFunction) return cb;

  sv_closure_t *closure = js_func_closure(func);
  if (!closure->func || closure->func->is_async || closure->func->is_generator) return cb;
  if (closure->func->realm != js->realm) return cb;
  if (closure->call_flags & ~SV_CALLBACK_DIRECT_FLAGS) return cb;

  cb.closure = closure;
  cb.stack_overflow = sv_check_c_stack_overflow(js);
  
  if (closure->call_flags & SV_CALL_IS_ARROW) cb.this_val = closure->bound_this;
  if (closure->call_flags & SV_CALL_HAS_SUPER) cb.super_val = closure->super_val;
  
  return cb;
}

static inline ant_value_t sv_callback_call(
  sv_vm_t *vm, ant_t *js, const sv_callback_t *cb, ant_value_t *args, int argc
) {
  if (!cb->closure) 
    return sv_vm_call(vm, js, cb->func, cb->this_val, args, argc, NULL, Ant_Value_Undefined);
  
  if (cb->stack_overflow) 
    return Ant_Error_CreateStackOverflow(js);
  
  if (js_interrupt_pending(js)) return js_interrupt_raise(js);

  sv_call_ctx_t ctx = {
    .this_val = cb->this_val,
    .super_val = cb->super_val,
    .new_target = Ant_Value_Undefined,
    .args = args,
    .argc = argc,
    .alloc = NULL,
  };

  sv_func_t *fn = cb->closure->func;
  ant_value_t result;
  
  if (fn->jit_code) {
    result = sv_jit_invoke_same_realm(js, SV_JIT_FROM_C, fn->jit_code, vm, &ctx, cb->closure);
    if (!sv_is_jit_bailout(result)) goto done;
    sv_jit_on_bailout(fn);
  }
  result = sv_call_closure_after_jit(vm, js, cb->closure, cb->func, &ctx, NULL);

done:
  sv_vm_maybe_checkpoint_microtasks(js);
  return result;
}

ant_value_t sv_call_generator_closure_dispatch(
  sv_vm_t *vm, ant_t *js, sv_closure_t *closure,
  ant_value_t callee_func, ant_value_t super_val,
  ant_value_t new_target, ant_value_t this_val,
  ant_value_t *args, int argc
);

static inline ant_value_t sv_call_async_closure(
  sv_vm_t *vm, ant_t *js, sv_closure_t *closure,
  ant_value_t callee_func, sv_call_ctx_t *ctx
) {
  ant_value_t result = sv_start_async_closure(
    vm, js, closure, callee_func,
    ctx->super_val, ctx->this_val, ctx->args, ctx->argc
  );
  sv_call_cleanup(js, ctx);
  return result;
}

static inline ant_value_t sv_call_generator_closure(
  sv_vm_t *vm, ant_t *js, sv_closure_t *closure,
  ant_value_t callee_func, sv_call_ctx_t *ctx
) {
  ant_value_t result = sv_call_generator_closure_dispatch(
    vm, js, closure, callee_func,
    ctx->super_val, ctx->new_target,
    ctx->this_val, ctx->args, ctx->argc
  );
  sv_call_cleanup(js, ctx);
  return result;
}

static inline ant_value_t sv_call_closure(
  sv_vm_t *vm, ant_t *js, sv_closure_t *closure,
  ant_value_t callee_func, sv_call_ctx_t *ctx, ant_value_t *out_this
) {
  ant_value_t result = sv_execute_closure_entry(
    vm, closure, callee_func, ctx->super_val, ctx->new_target,
    ctx->this_val, ctx->args, ctx->argc, out_this
  );
  sv_call_cleanup(js, ctx);
  return result;
}

static inline ant_value_t sv_call_resolve_closure(
  sv_vm_t *vm, ant_t *js, sv_closure_t *closure,
  ant_value_t callee_func, sv_call_ctx_t *ctx, ant_value_t *out_this
) {
  sv_func_t *fn = closure->func;
  
  if (fn->is_generator || fn->is_async) {
    ant_realm_t *prev_realm = ant_realm_switch(js, fn->realm);
    ant_value_t result = fn->is_generator
      ? sv_call_generator_closure(vm, js, closure, callee_func, ctx)
      : sv_call_async_closure(vm, js, closure, callee_func, ctx);
    ant_realm_restore(js, prev_realm);
    return result;
  }

  if (fn->jit_code) {
    ant_value_t result = sv_jit_invoke(js, SV_JIT_FROM_C, fn->jit_code, vm, ctx, closure);
    
    if (!sv_is_jit_bailout(result)) {
      sv_call_cleanup(js, ctx);
      return result;
    }
    
    sv_jit_on_bailout(fn);
  }

  return sv_call_closure_after_jit(vm, js, closure, callee_func, ctx, out_this);
}

static inline ant_value_t sv_call_closure_after_jit(
  sv_vm_t *vm, ant_t *js, sv_closure_t *closure,
  ant_value_t callee_func, sv_call_ctx_t *ctx, ant_value_t *out_this
) {
  sv_func_t *fn = closure->func;
  uint32_t cc = ++fn->call_count;
  if (__builtin_expect(cc == SV_TFB_ALLOC_THRESHOLD, 0)) sv_tfb_ensure(fn);

  if (!fn->jit_compile_failed && cc > SV_JIT_THRESHOLD) {
    ant_value_t result = sv_jit_try_compile_and_call(vm, js, closure, callee_func, ctx, out_this);
    if (result != SV_JIT_RETRY_INTERP) return result;
  }

  return sv_call_closure(vm, js, closure, callee_func, ctx, out_this);
}

static inline bool sv_closure_fast_callable(const sv_closure_t *closure) {
  return
    closure && closure->func && !closure->func->is_async && !closure->func->is_generator &&
    (closure->call_flags & ~(SV_CALL_IS_ARROW | SV_CALL_HAS_SUPER)) == 0;
}

static inline ant_value_t sv_call_closure_fast(
  ant_t *js, ant_value_t func, sv_closure_t *closure,
  ant_value_t this_val, ant_args_t
) {
  sv_call_ctx_t ctx = {
    .this_val = (closure->call_flags & SV_CALL_IS_ARROW) ? closure->bound_this : this_val,
    .super_val = (closure->call_flags & SV_CALL_HAS_SUPER) ? closure->super_val : Ant_Value_Undefined,
    .new_target = Ant_Value_Undefined,
    .args = args,
    .argc = nargs,
    .alloc = NULL,
  };

  sv_func_t *fn = closure->func;
  if (fn->jit_code) {
    ant_value_t result = sv_jit_invoke(js, SV_JIT_FROM_C, fn->jit_code, js->vm, &ctx, closure);
    if (!sv_is_jit_bailout(result)) return result;
    sv_jit_on_bailout(fn);
  }

  return sv_call_closure_after_jit(js->vm, js, closure, func, &ctx, NULL);
}
