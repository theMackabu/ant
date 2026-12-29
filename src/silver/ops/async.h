#pragma once

#include "gc.h"
#include "gc/roots.h"
#include "sugar.h"
#include "interrupt.h"
#include "silver/vm.h"
#include "silver/engine.h"
#include "modules/promise.h"

typedef enum {
  SV_AWAIT_READY = 0,
  SV_AWAIT_ERROR,
  SV_AWAIT_SUSPENDED,
} sv_await_state_t;

typedef struct {
  sv_await_state_t state;
  ant_value_t value;
} sv_await_result_t;

static inline bool sv_await_type_is_primitive(ant_value_type_t type) {
  return type == kTypeUndefined || type == kTypeNull ||
    ((T_FLAG_FIND(type) & T_BOXABLE_PRIMITIVE_MASK) != 0);
}

static inline ant_value_t sv_adopt_thenable(ant_t *js, ant_value_t value) {
  if (vtype(value) == kTypeObject && js_then_known_absent(js, js_obj_ptr(js_as_obj(value)))) return value;
  return js_promise_adopt_thenable(js, value);
}

static inline void sv_async_link_activation(ant_t *js, coroutine_t *coro) {
  if (!js || !coro) return;
  coro->active_parent = js->active_async_coro;
  coro->active_prev = NULL;
  
  if (js->active_async_coro) js->active_async_coro->active_prev = coro;
  js->active_async_coro = coro;
  
  if (coro->module_eval_ctx) js_module_eval_ctx_push(js, coro->module_eval_ctx);
  coroutine_hold(coro, CORO_HOLD_ACTIVE);
}

static inline void sv_async_unlink_activation(ant_t *js, coroutine_t *coro) {
  if (!js || !coro) return;
  
  if (coro->module_eval_ctx) js_module_eval_ctx_pop(js, coro->module_eval_ctx);
  if (coro->active_prev) coro->active_prev->active_parent = coro->active_parent;
  else if (js->active_async_coro == coro) js->active_async_coro = coro->active_parent;
  if (coro->active_parent) coro->active_parent->active_prev = coro->active_prev;
  
  coro->active_parent = NULL;
  coro->active_prev = NULL;
  coroutine_unhold(coro, CORO_HOLD_ACTIVE);
}

static inline void sv_async_init_activation(
  coroutine_t *coro, ant_t *js, ant_value_t promise,
  ant_value_t this_val, ant_value_t super_val, ant_value_t new_target,
  ant_value_t async_func, int nargs
) {
  if (!coro) return;
  struct sv_activation *act = coro->act;
  *coro = (coroutine_t){
    .js = js,
    .act = act,
    .this_val = this_val,
    .super_val = super_val,
    .new_target = new_target,
    .async_func = async_func,
    .owner_gen = Ant_Value_Undefined,
    .args = NULL,
    .awaited_promise = Ant_Value_Undefined,
    .async_promise = promise,
    .active_parent = NULL,
    .is_generator = false,
    .nargs = nargs,
    .refcount = 1,
    .hold_bits = 0,
    .await_registered = false,
  };
}

static inline ant_value_t sv_capture_tla_module_ctx(ant_t *js, coroutine_t *coro) {
  if (!js || !coro || !js->modules.module_stack || vtype(js->modules.module_stack->module_ns) != kTypeObject)
    return Ant_Value_Undefined;

  ant_module_t *ctx = (ant_module_t *)calloc(1, sizeof(ant_module_t));
  if (!ctx) return js_mkerr(js, "out of memory for TLA module context");

  *ctx = *js->modules.module_stack;
  ctx->prev = NULL;
  ctx->prev_import_meta_prop = Ant_Value_Undefined;
  coro->module_eval_ctx = ctx;
  
  return Ant_Value_Undefined;
}

static inline ant_value_t sv_start_tla(
  ant_t *js, sv_func_t *func, ant_value_t this_val,
  coroutine_t **async_coro_out
) {
  if (async_coro_out) *async_coro_out = NULL;
  ant_value_t promise = js_mkpromise(js);
  
  if (func) {
    GC_ROOT_SAVE(root_mark, js);
    GC_ROOT_PIN(js, this_val);
    GC_ROOT_PIN(js, promise);
    
    coroutine_t *coro = (coroutine_t *)calloc(1, sizeof(coroutine_t));
    if (!coro) {
      GC_ROOT_RESTORE(js, root_mark);
      return js_mkerr(js, "out of memory for TLA coroutine");
    }
    
    sv_async_init_activation(
      coro, js, promise, this_val,
      Ant_Value_Undefined, Ant_Value_Undefined, Ant_Value_Undefined, 0
    );
    
    ant_value_t module_res = sv_capture_tla_module_ctx(js, coro);
    if (is_err(module_res)) {
      coroutine_release(coro);
      GC_ROOT_RESTORE(js, root_mark);
      return module_res;
    }
    
    if (async_coro_out) coroutine_retain(coro);
    sv_async_link_activation(js, coro);
    
    ant_value_t result = sv_execute_entry(js->vm, func, this_val, NULL, 0);
    sv_async_unlink_activation(js, coro);
    
    if (coro->act && coro->act->frame_count > 0) {
      if (async_coro_out) *async_coro_out = coro;
      coroutine_release(coro);
      GC_ROOT_RESTORE(js, root_mark);
      return promise;
    }
    
    if (async_coro_out) coroutine_release(coro);
    
    if (js_terminating_error(js, result)) {
      coroutine_release(coro);
      GC_ROOT_RESTORE(js, root_mark);
      return result;
    }
    
    if (is_err(result)) {
      ant_value_t reject_value = js_take_thrown(js, result);
      js_reject_promise(js, promise, reject_value);
    } else js_resolve_promise(js, promise, result);

    coroutine_release(coro);
    GC_ROOT_RESTORE(js, root_mark);
    
    return promise;
  }

  return js_mkerr(js, "top-level await module cannot start");
}

static inline ant_value_t sv_start_async_closure(
  sv_vm_t *caller_vm, ant_t *js, sv_closure_t *closure, 
  ant_value_t callee_func, ant_value_t super_val,
  ant_value_t this_val, ant_value_t *args, int argc
) {
  if (caller_vm && closure && closure->func) return sv_async_call_lazy(
    caller_vm, closure, callee_func, 
    super_val, this_val, args, argc, 0
  );
  return js_mkerr(js, "async function cannot start (unsupported form)");
}

static inline sv_await_result_t sv_await_register(
  ant_t *js, ant_value_t value, coroutine_t **coro_out, bool deferred
) {
  sv_await_result_t out = {
    .state = SV_AWAIT_READY,
    .value = Ant_Value_Undefined,
  };

  coroutine_t *coro = js->active_async_coro;
  ant_value_type_t value_type = vtype(value);
  
  if (value_type != kTypePromise && sv_await_type_is_primitive(value_type)) {
    if (!coro) {
      out.state = SV_AWAIT_ERROR;
      out.value = js_mkerr(js, "await can only be used inside async functions");
      return out;
    }

    coro->async_context = js->async_context;

    if (!(deferred ? queue_await_defer_job(coro, value) : queue_await_resume_job(coro, value))) {
      out.state = SV_AWAIT_ERROR;
      out.value = js_mkerr(js, "out of memory queuing await resume");
      return out;
    }

    coro->awaited_promise = Ant_Value_Undefined;
    coro->await_registered = true;
    
    out.state = SV_AWAIT_SUSPENDED;
    *coro_out = coro;
    
    return out;
  }

  value = js_promise_assimilate_awaitable(js, value);
  if (is_err(value)) {
    out.state = SV_AWAIT_ERROR;
    out.value = value;
    return out;
  }
  
  if (vtype(value) != kTypePromise) {
    out.value = value;
    return out;
  }

  if (!coro) {
    out.state = SV_AWAIT_ERROR;
    out.value = js_mkerr(js, "await can only be used inside async functions");
    return out;
  }

  coro->async_context = js->async_context;
  js_await_result_t await_result = js_promise_await_coroutine(js, value, coro, deferred);

  if (await_result.state == JS_AWAIT_ERROR) {
    out.state = SV_AWAIT_ERROR;
    out.value = js_throw(js, await_result.value);
    return out;
  }

  out.state = SV_AWAIT_SUSPENDED;
  *coro_out = coro;
  
  return out;
}

static inline bool sv_await_capture(sv_vm_t *vm, ant_t *js, coroutine_t *coro, int entry_fp, sv_await_result_t *out) {
  sv_activation_t *act = sv_activation_capture(vm, entry_fp, coro->act);
  if (!act) {
    coroutine_clear_await_registration(coro);
    out->state = SV_AWAIT_ERROR;
    out->value = js_mkerr(js, "out of memory capturing async activation");
    return false;
  }

  coro->act = act;
  
  // minor collections reach a suspended coroutine only through this set; the
  // promise it waits on may be old, and old handlers are not rescanned
  gc_remember_coroutine(js, coro);
  return true;
}

static inline __attribute__((always_inline)) sv_await_result_t sv_await_value(sv_vm_t *vm, ant_t *js, ant_value_t value, bool deferred) {
  coroutine_t *coro = NULL;
  sv_await_result_t out = sv_await_register(js, value, &coro, deferred);
  
  if (out.state != SV_AWAIT_SUSPENDED) return out;
  int entry_fp = vm->suspend.entry_fp;
  
  if (entry_fp < 0 || entry_fp > vm->fp) {
    coroutine_clear_await_registration(coro);
    out.state = SV_AWAIT_ERROR;
    out.value = js_mkerr(js, "await suspended without a valid entry frame");
    return out;
  }

  sv_await_capture(vm, js, coro, entry_fp, &out);
  return out;
}

static inline sv_await_result_t sv_await_tail(ant_t *js, ant_value_t value) {
  coroutine_t *coro = NULL;
  
  sv_await_result_t out = sv_await_register(js, value, &coro, false);
  if (out.state != SV_AWAIT_SUSPENDED) return out;

  coro->tail_await = true;
  gc_remember_coroutine(js, coro);
  
  return out;
}
