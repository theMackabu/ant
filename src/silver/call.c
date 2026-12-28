#include "silver/call.h"
#include "proto.h"
#include "silver/jit.h"

ant_value_t sv_super_constructor(ant_value_t constructor) {
  ant_value_t parent;
  if (sv_super_constructor_fast(constructor, &parent)) return parent;
  if (vtype(constructor) != kTypeFunction) return Ant_Value_Undefined;
  return ant_object_proto(js_obj_ptr(js_func_obj(constructor)));
}

ant_value_t sv_super_construct_slow(
  sv_vm_t *vm, ant_t *js, ant_value_t constructor, ant_value_t this_val,
  ant_value_t *args, int argc, ant_value_t new_target
) {
  return sv_super_construct_parent(vm, js, sv_super_constructor(constructor), this_val, args, argc, new_target);
}

static __attribute__((noinline, cold)) ant_value_t sv_not_constructor_error(
  ant_t *js, ant_value_t func, ant_value_t new_target
) {
  if (new_target == func || vtype(new_target) == kTypeUndefined)
    return js_mkerr_typed(js, JS_ERR_TYPE, "not a constructor");

  char parent_text[64];
  size_t parent_len = same_object_identity(func, js->sym.function_proto)
    ? (size_t)snprintf(parent_text, sizeof(parent_text), "null")
    : tostr(js, func, parent_text, sizeof(parent_text));
  if (parent_len >= sizeof(parent_text)) parent_len = sizeof(parent_text) - 1;

  ant_value_t name = is_object_type(new_target) || vtype(new_target) == kTypeBuiltin
    ? js_getprop_fallback(js, new_target, "name") : Ant_Value_Undefined;
  if (is_err(name)) return name;
  ant_offset_t name_len = 0;
  const char *name_text = vtype(name) == kTypeString ? (const char *)(uintptr_t)vstr(js, name, &name_len) : NULL;

  if (!name_text || name_len == 0) return js_mkerr_typed(
    js, JS_ERR_TYPE, "Super constructor %.*s of anonymous class is not a constructor",
    (int)parent_len, parent_text
  );
  return js_mkerr_typed(
    js, JS_ERR_TYPE, "Super constructor %.*s of %.*s is not a constructor",
    (int)parent_len, parent_text, (int)name_len, name_text
  );
}

static ant_value_t sv_call_default_ctor(
  sv_vm_t *vm, ant_t *js, sv_closure_t *closure,
  sv_call_ctx_t *ctx, ant_value_t *out_this
) {
  if (vtype(ctx->new_target) == kTypeUndefined) {
    sv_call_cleanup(js, ctx);
    return js_mkerr_typed(js, JS_ERR_TYPE, SV_CLASS_CTOR_CALL_ERROR);
  }

  if (!(closure->call_flags & SV_CALL_HAS_SUPER)) {
    sv_call_cleanup(js, ctx);
    return Ant_Value_Undefined;
  }

  ant_value_t parent;
  if (__builtin_expect(!sv_super_constructor_fast(closure->super_val, &parent), 0))
    parent = sv_super_constructor(closure->super_val);
  
  ant_value_t super_this = ctx->this_val;
  ant_value_t result = sv_vm_call(
    vm, js, parent, ctx->this_val,
    ctx->args, ctx->argc, &super_this, ctx->new_target
  );
  if (out_this) *out_this = super_this;
  sv_call_cleanup(js, ctx);

  return result;
}

static inline __attribute__((always_inline)) ant_value_t sv_prepare_call(
  sv_vm_t *vm, ant_t *js, ant_value_t func,
  ant_value_t this_val, ant_value_t *args, int argc,
  ant_value_t *out_this, sv_call_mode_t mode,
  ant_value_t new_target, sv_call_plan_t *plan
) {
  bool is_construct_call = sv_call_mode_is_construct(mode);

  plan->kind = SV_CALL_EXEC_NATIVE;
  plan->func = func;
  plan->closure = NULL;

  plan->ctx = (sv_call_ctx_t){
    .this_val = this_val,
    .super_val = Ant_Value_Undefined,
    .new_target = new_target,
    .args = args,
    .argc = argc,
    .alloc = NULL,
  };

  if (out_this) *out_this = this_val;

  if (is_construct_call && vtype(func) == kTypeObject && is_proxy(func)) {
    plan->kind = SV_CALL_EXEC_PROXY_CONSTRUCT;
    return Ant_Value_Undefined;
  }

  if (is_construct_call && !js_is_constructor(func))
    return sv_not_constructor_error(js, func, new_target);

  if (!is_construct_call && vtype(func) == kTypeObject && is_proxy(func)) {
    plan->kind = SV_CALL_EXEC_PROXY_APPLY;
    return Ant_Value_Undefined;
  }

  if (vtype(func) == kTypeBuiltin) {
    plan->ctx.this_val = sv_call_normalize_this(js, this_val, mode);
    if (out_this) *out_this = plan->ctx.this_val;
    return Ant_Value_Undefined;
  }

  if (vtype(func) != kTypeFunction)
    return js_mkerr_typed(js, JS_ERR_TYPE, "%s is not a function", typestr(vtype(func)));

  sv_closure_t *closure = js_func_closure(func);
  plan->closure = closure;

  ant_value_t err = sv_call_resolve_bound(
    js, closure, &plan->ctx, 
    mode, plan->inline_args
  );
  
  if (is_err(err)) return err;
  if (is_construct_call) plan->ctx.this_val = this_val;
  if (out_this) *out_this = plan->ctx.this_val;

  if (closure->call_flags & SV_CALL_IS_DEFAULT_CTOR) {
    plan->kind = SV_CALL_EXEC_DEFAULT_CTOR;
    return Ant_Value_Undefined;
  }

  if (closure->func != NULL) {
    plan->kind = SV_CALL_EXEC_CLOSURE;
    return Ant_Value_Undefined;
  }

  if (
    !is_construct_call && js->vm_exec_depth != 0 &&
    (closure->call_flags & SV_CALL_IS_UNCURRY) &&
    vtype(closure->bound_this) == kTypeBuiltin
  ) {
    plan->kind = SV_CALL_EXEC_UNCURRIED_NATIVE;
    plan->ctx.this_val = plan->ctx.argc ? plan->ctx.args[0] : Ant_Value_Undefined;
    if (plan->ctx.argc) { plan->ctx.args++; plan->ctx.argc--; }
  }

  return Ant_Value_Undefined;
}

static inline __attribute__((always_inline)) ant_value_t sv_execute_call_plan(
  sv_vm_t *vm, ant_t *js, sv_call_plan_t *plan, ant_value_t *out_this
) {
  switch (plan->kind) {
  case SV_CALL_EXEC_PROXY_APPLY: return js_proxy_apply(
    js, plan->func, plan->ctx.this_val,
    plan->ctx.args, plan->ctx.argc
  );

  case SV_CALL_EXEC_PROXY_CONSTRUCT: return js_proxy_construct(
    js, plan->func, plan->ctx.args,
    plan->ctx.argc, plan->ctx.new_target
  );

  case SV_CALL_EXEC_DEFAULT_CTOR: return sv_call_default_ctor(
    vm, js, plan->closure,
    &plan->ctx, out_this
  );

  case SV_CALL_EXEC_CLOSURE: return sv_call_resolve_closure(
    vm, js, plan->closure,
    plan->func, &plan->ctx, out_this
  );

  case SV_CALL_EXEC_NATIVE: {
    ant_value_t result = sv_call_native(
      js, plan->func, plan->ctx.this_val,
      plan->ctx.args, plan->ctx.argc, plan->ctx.new_target
    );
    sv_call_cleanup(js, &plan->ctx);
    return result;
  }

  case SV_CALL_EXEC_UNCURRIED_NATIVE: {
    ant_value_t result = sv_invoke_builtin(
      js, plan->closure->bound_this, plan->ctx.this_val,
      plan->func, plan->ctx.args, plan->ctx.argc, Ant_Value_Undefined
    );
    sv_call_cleanup(js, &plan->ctx);
    return result;
  }}

  return js_mkerr(js, "invalid call plan");
}

ant_value_t sv_vm_call_mode(
  sv_vm_t *vm, ant_t *js, ant_value_t func,
  ant_value_t this_val, ant_value_t *args, int argc,
  ant_value_t *out_this, sv_call_mode_t mode, ant_value_t new_target
) {
  sv_call_plan_t plan;
  ant_value_t err = sv_prepare_call(
    vm, js, func, this_val, args, argc,
    out_this, mode, new_target, &plan
  );

  if (is_err(err)) return err;
  return sv_execute_call_plan(vm, js, &plan, out_this);
}

ant_value_t sv_callback_call_slow(sv_vm_t *vm, ant_t *js, const sv_callback_t *cb, ant_value_t *args, int argc, bool bailed_out) {
  if (!cb->closure) return sv_vm_call(vm, js, cb->func, cb->this_val, args, argc, NULL, Ant_Value_Undefined);
  if (cb->stack_overflow) return Ant_Error_CreateStackOverflow(js);
  if (!bailed_out && js_interrupt_pending(js)) return js_interrupt_raise(js);

  sv_call_ctx_t ctx = {
    .this_val = cb->this_val,
    .super_val = cb->super_val,
    .new_target = Ant_Value_Undefined,
    .args = args,
    .argc = argc,
    .alloc = NULL,
  };

  if (bailed_out) sv_jit_on_bailout(cb->closure->func);
  ant_value_t result = sv_call_closure_after_jit(vm, js, cb->closure, cb->func, &ctx, NULL);
  sv_vm_maybe_checkpoint_microtasks(js);
  return result;
}

ant_value_t sv_vm_call(
  sv_vm_t *vm, ant_t *js, ant_value_t func,
  ant_value_t this_val, ant_value_t *args, int argc,
  ant_value_t *out_this, ant_value_t new_target
) {
  if (__builtin_expect(js->destroying, 0)) return Ant_Value_Undefined;
  if (js_interrupt_pending(js)) return js_interrupt_raise(js);
  
  if (sv_check_c_stack_overflow(js))
    return Ant_Error_CreateStackOverflow(js);

  bool is_construct_call = new_target != Ant_Value_Undefined;
  sv_call_mode_t mode = is_construct_call
    ? SV_CALL_MODE_CONSTRUCT
    : SV_CALL_MODE_NORMAL;

  if (!is_construct_call && vtype(func) == kTypeBuiltin) {
    ant_value_t native_this = sv_call_normalize_this(js, this_val, mode);

    if (out_this) *out_this = native_this;
    ant_value_t native_res = sv_invoke_builtin(js, func, native_this, func, args, argc, Ant_Value_Undefined);
    sv_vm_maybe_checkpoint_microtasks(js);
    return native_res;
  }

  if (vtype(func) == kTypeFunction) {
    sv_closure_t *closure = js_func_closure(func);
    if (closure->func == NULL && closure->call_flags == 0) {
      if (is_construct_call && !js_is_constructor(func)) return sv_not_constructor_error(js, func, new_target);
      if (out_this) *out_this = this_val;

      ant_value_t result = sv_call_native(js, func, this_val, args, argc, new_target);
      sv_vm_maybe_checkpoint_microtasks(js);

      return result;
    }
  }

  sv_call_plan_t plan;
  ant_value_t err = sv_prepare_call(
    vm, js, func, this_val, args, argc,
    out_this, mode, new_target, &plan
  );

  if (is_err(err)) return err;
  ant_value_t result = sv_execute_call_plan(vm, js, &plan, out_this);
  sv_vm_maybe_checkpoint_microtasks(js);

  return result;
}

static bool sv_new_target_is_class(ant_value_t new_target) {
  if (vtype(new_target) != kTypeFunction) return false;
  const sv_closure_t *closure = js_func_closure(new_target);
  if (closure->call_flags & (SV_CALL_HAS_BOUND_THIS | SV_CALL_HAS_BOUND_ARGS)) return false;
  return (closure->call_flags & SV_CALL_IS_DEFAULT_CTOR) || (closure->func && closure->func->is_class_ctor);
}

__attribute__((noinline)) ant_value_t sv_construct_fallback_proto_slow(ant_t *js, ant_value_t source) {
  ant_realm_t *realm = ant_realm_of_function(js, source);
  if (!realm) return js_mkerr_typed(js, JS_ERR_TYPE, "Cannot construct with a revoked proxy as new.target");
  return ant_realm_object_proto(js, realm);
}

static __attribute__((noinline)) ant_value_t sv_construct_default_prototype(
  ant_t *js, ant_value_t func, ant_value_t new_target, ant_value_t proto
) {
  bool native = vtype(func) == kTypeBuiltin || (
    vtype(func) == kTypeFunction && !js_func_closure(func)->func &&
    !(js_func_closure(func)->call_flags & SV_CALL_IS_DEFAULT_CTOR));
  if (is_object_type(proto)) {
    uint8_t type = vtype(new_target);
    ant_value_t raw = type == kTypeFunction || type == kTypeBuiltin
      ? lkp_interned_val(js, js_as_obj(new_target), js->intern.prototype) : proto;
    if (is_object_type(raw) || vtype(raw) == kTypeBuiltin) return proto;
  }
  ant_value_t own = native ? js_getprop_fallback(js, func, "prototype") : Ant_Value_Undefined;
  if (vtype(own) == kTypeBuiltin) own = js_cfunc_promote(js, own);
  if (!is_object_type(own)) return sv_construct_fallback_proto(js, new_target);
  if (__builtin_expect(!ant_realm_multiple(js) && !(vtype(new_target) == kTypeObject && is_proxy(new_target)), 1)) return own;

  ant_realm_t *home = ant_realm_of_function(js, func);
  return home ? ant_realm_default_proto(js, home, new_target, own) : own;
}

static ant_value_t sv_construct_surrogate_target(ant_t *js, ant_value_t proto) {
  ant_value_t holder = Ant_Object_CreateBare(js);
  if (is_err(holder)) return holder;
  js_mkprop_fast(js, holder, "prototype", 9, proto);

  ant_value_t target = js_obj_to_func(js, holder);
  if (!is_err(target)) js_mark_constructor(target, true);
  return target;
}

static bool sv_construct_carries_prototype(ant_t *js, ant_value_t func, ant_value_t new_target) {
  if (new_target == func || vtype(new_target) != kTypeFunction) return false;
  if (vtype(func) == kTypeFunction && (js_func_closure(func)->func || js_func_closure(func)->call_flags)) return false;
  ant_value_t proto;
  return !sv_new_target_plain_prototype(js, new_target, &proto);
}

static ant_value_t sv_construct_ordinary(
  sv_vm_t *vm, ant_t *js, ant_value_t func,
  ant_value_t *args, int argc, ant_value_t new_target, bool pending
) {
  ant_value_t effective_new_target = new_target;
  bool carried = sv_construct_carries_prototype(js, func, new_target);
  bool proxied = carried || (vtype(new_target) == kTypeObject && is_proxy(new_target));
  ant_value_t proto = !proxied ? sv_prepare_construct_meta(js, func, new_target, &effective_new_target)
    : carried ? js_getprop_fallback(js, new_target, "prototype")
    : js_proxy_get_prototype(js, new_target);
  if (is_err(proto)) return proto;
  if (proxied && vtype(proto) == kTypeBuiltin) proto = js_cfunc_promote(js, proto);
  if (proxied && !is_object_type(proto)) proto = Ant_Value_Undefined;

  ant_value_t seed_proto = proto;
  if (new_target != func && (proxied ? !is_object_type(proto) : proto == sv_construct_fallback_proto(js, new_target))) {
    seed_proto = sv_construct_default_prototype(js, func, new_target, proto);
    if (is_err(seed_proto)) return seed_proto;
  }

  ant_value_t seed = Ant_Object_CreateBare(js);
  if (is_err(seed)) return seed;
  if (is_object_type(seed_proto)) js_set_proto_init(seed, seed_proto);

  ant_value_t ctor_this = seed;
  ant_value_t result;

  if (carried && is_object_type(proto)) {
    effective_new_target = sv_construct_surrogate_target(js, proto);
    if (is_err(effective_new_target)) return effective_new_target;
  }

  if (__builtin_expect(vtype(effective_new_target) == kTypeObject && is_proxy(effective_new_target), 0)) {
    ant_value_t outer_target = js->construct_proxy_target;
    ant_value_t outer_proto = js->construct_proxy_proto;
    js->construct_proxy_target = effective_new_target;
    js->construct_proxy_proto = proto;
    result = sv_vm_call(vm, js, func, seed, args, argc, &ctor_this, effective_new_target);
    js->construct_proxy_target = outer_target;
    js->construct_proxy_proto = outer_proto;
  } else if (pending) {
    sv_construct_pending_t outer = sv_construct_pending_enter(js, seed, true);
    result = sv_vm_call(vm, js, func, seed, args, argc, &ctor_this, effective_new_target);
    sv_construct_pending_leave(js, &outer);
  } else result = sv_vm_call(vm, js, func, seed, args, argc, &ctor_this, effective_new_target);

  if (is_err(result)) return result;
  return sv_construct_result(result, ctor_this, seed);
}

static bool sv_construct_runs_super(ant_value_t func) {
  const sv_closure_t *closure = js_func_closure(func);
  uint32_t flags = closure->call_flags;

  const sv_func_t *fn = closure->func;
  bool forwards = (flags & SV_CALL_IS_DEFAULT_CTOR) && (flags & SV_CALL_HAS_SUPER);
  bool derived = fn && fn->is_derived_ctor && !fn->is_generator && !fn->is_async;

  return !(flags & (SV_CALL_IS_ARROW | SV_CALL_IS_UNCURRY)) && (forwards || derived);
}

static bool sv_new_target_prototype_is_plain(ant_t *js, ant_value_t new_target) {
  if (vtype(new_target) != kTypeFunction) return false;
  if (js_func_closure(new_target)->call_flags & (SV_CALL_HAS_BOUND_THIS | SV_CALL_HAS_BOUND_ARGS)) return false;
  ant_value_t proto;
  return sv_new_target_plain_prototype(js, new_target, &proto);
}

static __attribute__((noinline)) ant_value_t sv_construct_unsettled(
  sv_vm_t *vm, ant_t *js, ant_value_t func,
  ant_value_t *args, int argc, ant_value_t new_target
) {
  if (js_interrupt_pending(js)) return js_interrupt_raise(js);
  if (sv_check_c_stack_overflow(js)) return Ant_Error_CreateStackOverflow(js);

  ant_value_t seed = Ant_Object_CreateBare(js);
  if (is_err(seed)) return seed;

  sv_call_plan_t plan;
  ant_value_t ctor_this = seed;
  ant_value_t err = sv_prepare_call(
    vm, js, func, seed, args, argc,
    &ctor_this, SV_CALL_MODE_CONSTRUCT, new_target, &plan
  );

  if (is_err(err)) return err;
  if (plan.kind == SV_CALL_EXEC_DEFAULT_CTOR) {
    ant_value_t parent = sv_super_constructor(plan.closure->super_val);
    ant_value_t result = sv_construct(vm, js, parent, plan.ctx.args, plan.ctx.argc, new_target);
    sv_call_cleanup(js, &plan.ctx);
    return result;
  }
  if (plan.kind != SV_CALL_EXEC_CLOSURE) {
    sv_call_cleanup(js, &plan.ctx);
    return sv_construct_ordinary(vm, js, func, args, argc, new_target, false);
  }

  sv_construct_pending_t outer = sv_construct_pending_enter(js, seed, false);
  ant_value_t result = sv_call_resolve_closure(vm, js, plan.closure, plan.func, &plan.ctx, &ctor_this);
  sv_construct_pending_leave(js, &outer);
  sv_vm_maybe_checkpoint_microtasks(js);

  if (is_err(result)) return result;
  return sv_construct_result(result, ctor_this, seed);
}

static __attribute__((noinline)) ant_value_t sv_construct_foreign(
  sv_vm_t *vm, ant_t *js, ant_value_t func,
  ant_value_t *args, int argc, ant_value_t new_target
) {
  if (sv_new_target_is_class(new_target)) return sv_construct_ordinary(vm, js, func, args, argc, new_target, false);
  if (sv_new_target_prototype_is_plain(js, new_target)) return sv_construct_ordinary(vm, js, func, args, argc, new_target, true);
  return sv_construct_unsettled(vm, js, func, args, argc, new_target);
}

ant_value_t sv_construct(
  sv_vm_t *vm, ant_t *js, ant_value_t func,
  ant_value_t *args, int argc, ant_value_t new_target
) {
  if (vtype(func) == kTypeObject && is_proxy(func))
    return js_proxy_construct(js, func, args, argc, new_target);

  if (vtype(func) == kTypeFunction && new_target != func && sv_construct_runs_super(func))
    return sv_construct_foreign(vm, js, func, args, argc, new_target);

  return sv_construct_ordinary(vm, js, func, args, argc, new_target, false);
}

ant_value_t sv_construct_proxied(
  sv_vm_t *vm, ant_t *js, ant_value_t func,
  ant_value_t *args, int argc, ant_value_t new_target
) {
  const sv_closure_t *closure = vtype(func) == kTypeFunction ? js_func_closure(func) : NULL;
  uint32_t odd = SV_CALL_IS_ARROW | SV_CALL_IS_UNCURRY | SV_CALL_HAS_BOUND_THIS | SV_CALL_HAS_BOUND_ARGS | SV_CALL_IS_DEFAULT_CTOR;
  const sv_func_t *fn = closure && !(closure->call_flags & odd) ? closure->func : NULL;
  
  if (!fn || fn->is_generator || fn->is_async)
    return sv_construct(vm, js, func, args, argc, new_target);
  if (fn->is_derived_ctor) return sv_construct_unsettled(vm, js, func, args, argc, new_target);

  ant_value_t proto = js_proxy_get_prototype(js, new_target);
  if (is_err(proto)) return proto;
  if (vtype(proto) == kTypeBuiltin) proto = js_cfunc_promote(js, proto);
  if (!is_object_type(proto)) proto = sv_construct_fallback_proto(js, new_target);
  if (is_err(proto)) return proto;

  ant_value_t seed = js_mkobj_with_proto_slots(js, proto, sv_construct_slots_of(func));
  if (is_err(seed)) return seed;

  ant_value_t ctor_this = seed;
  ant_value_t result = sv_vm_call(vm, js, func, seed, args, argc, &ctor_this, new_target);
  
  if (is_err(result)) return result;
  return sv_construct_result(result, ctor_this, seed);
}

__attribute__((noinline, cold)) void sv_construct_pending_first(ant_t *js) {
  js->construct_pending_used = true;
  sv_jit_drop_unsettled_receiver_code(js);
}

ant_value_t sv_construct_settle(ant_t *js, ant_value_t seed, ant_value_t new_target) {
  js->construct_seed = 0;
  js->construct_dirty_seed = 0;

  ant_value_t proto;
  if (vtype(new_target) == kTypeObject && is_proxy(new_target)) {
    proto = js_proxy_get_prototype(js, new_target);
    if (is_err(proto)) return proto;
    if (vtype(proto) == kTypeBuiltin) proto = js_cfunc_promote(js, proto);
    if (!is_object_type(proto)) proto = sv_construct_fallback_proto(js, new_target);
  } else proto = sv_construct_prototype_from(js, new_target);

  if (is_err(proto)) return proto;
  js_set_proto_init(seed, proto);
  return seed;
}

typedef enum {
  SV_SUPER_BASE_PLAIN,
  SV_SUPER_BASE_DERIVED,
  SV_SUPER_BASE_OTHER,
} sv_super_base_t;

static sv_super_base_t sv_super_base_kind(ant_value_t parent) {
  for (int depth = 0; depth < 4096; depth++) {
    if (vtype(parent) != kTypeFunction) return SV_SUPER_BASE_OTHER;
    const sv_closure_t *closure = js_func_closure(parent);
    uint32_t flags = closure->call_flags;
    
    if (closure->func) {
      uint32_t odd = SV_CALL_IS_ARROW | SV_CALL_IS_UNCURRY | SV_CALL_HAS_BOUND_THIS | SV_CALL_HAS_BOUND_ARGS;
      if ((flags & odd) || closure->func->is_generator || closure->func->is_async) return SV_SUPER_BASE_OTHER;
      return closure->func->is_derived_ctor ? SV_SUPER_BASE_DERIVED : SV_SUPER_BASE_PLAIN;
    }
    if (flags == SV_CALL_IS_DEFAULT_CTOR) return SV_SUPER_BASE_PLAIN;
    if (flags != (SV_CALL_IS_DEFAULT_CTOR | SV_CALL_HAS_SUPER)) return SV_SUPER_BASE_OTHER;
    parent = sv_super_constructor(closure->super_val);
  }
  return SV_SUPER_BASE_OTHER;
}

__attribute__((noinline)) ant_value_t sv_super_construct_unsettled(
  sv_vm_t *vm, ant_t *js, ant_value_t parent, ant_value_t this_val,
  ant_value_t *args, int argc, ant_value_t new_target
) {
  sv_super_base_t base = sv_super_base_kind(parent);
  if (base == SV_SUPER_BASE_OTHER) {
    js->construct_seed = 0;
    js->construct_dirty_seed = 0;
    return sv_construct(vm, js, parent, args, argc, new_target);
  }

  if (base == SV_SUPER_BASE_PLAIN) {
    ant_value_t settled = sv_construct_settle(js, this_val, new_target);
    if (is_err(settled)) return settled;
  }

  ant_value_t super_this = this_val;
  ant_value_t result = sv_vm_call(vm, js, parent, this_val, args, argc, &super_this, new_target);
  return is_err(result) || sv_is_construct_result(result) ? result : super_this;
}

ant_value_t sv_vm_call_explicit_this(
  sv_vm_t *vm, ant_t *js, ant_value_t func,
  ant_value_t this_val, ant_value_t *args, int argc
) {
  if (sv_check_c_stack_overflow(js))
    return Ant_Error_CreateStackOverflow(js);

  sv_call_plan_t plan;
  ant_value_t err = sv_prepare_call(
    vm, js, func, this_val, args, argc, NULL,
    SV_CALL_MODE_EXPLICIT_THIS, Ant_Value_Undefined, &plan
  );

  if (is_err(err)) return err;
  ant_value_t result = sv_execute_call_plan(vm, js, &plan, NULL);
  sv_vm_maybe_checkpoint_microtasks(js);

  return result;
}
