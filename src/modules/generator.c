#include <stdlib.h>
#include <string.h>

#include "ant.h"
#include "cfunc.h"
#include "ptr.h"
#include "errors.h"
#include "internal.h"
#include "interrupt.h"
#include "sugar.h"

#include "gc/roots.h"
#include "silver/call.h"
#include "modules/generator.h"
#include "modules/iterator.h"

static constexpr uint32_t GENERATOR_NATIVE_TAG = Ant_NativeTag("GENR");

typedef enum {
  GEN_SUSPENDED_START = 0,
  GEN_SUSPENDED_YIELD = 1,
  GEN_EXECUTING       = 2,
  GEN_COMPLETED       = 3,
} generator_state_t;

typedef struct generator_request {
  sv_resume_kind_t kind;
  ant_value_t value;
  ant_value_t promise;
  struct generator_request *next;
} generator_request_t;

typedef struct generator_data {
  coroutine_t *coro;
  generator_state_t state;
  generator_request_t *queue_head;
  generator_request_t *queue_tail;
  bool is_async;
  bool awaiting_return;
} generator_data_t;

static void generator_process_queue(ant_t *js, ant_value_t gen);

static ant_value_t generator_resume_kind(
  ant_t *js, ant_value_t gen,
  ant_value_t resume_value, sv_resume_kind_t resume_kind
);

static inline ant_value_t generator_out(ant_t *js, bool *raw_done, bool done, ant_value_t value) {
  if (!raw_done) return Ant_Iterator_CreateResult(js, value, done);
  *raw_done = done;
  return value;
}

static ant_value_t generator_out_raw(ant_t *js, bool *raw_done, ant_value_t result) {
  if (!raw_done) return result;

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, result);
  ant_value_t done = js_getprop_fallback(js, result, "done");

  if (is_err(done)) {
    GC_ROOT_RESTORE(js, root_mark);
    return done;
  }

  *raw_done = js_truthy(js, done);
  ant_value_t value = js_getprop_fallback(js, result, "value");
  GC_ROOT_RESTORE(js, root_mark);

  return value;
}

static generator_data_t *generator_data(ant_value_t gen) {
  return (generator_data_t *)js_get_native(gen, GENERATOR_NATIVE_TAG);
}

static generator_state_t generator_state(ant_value_t gen) {
  generator_data_t *data = generator_data(gen);
  return data ? data->state : GEN_COMPLETED;
}

static void generator_set_state(ant_value_t gen, generator_state_t state) {
  generator_data_t *data = generator_data(gen);
  if (data) data->state = state;
}

static bool generator_is_async(ant_value_t gen) {
  generator_data_t *data = generator_data(gen);
  return data && data->is_async;
}

static ant_value_t generator_async_wrap_result(ant_t *js, ant_value_t result) {
  if (js_terminating_error(js, result)) return result;
  
  ant_value_t promise = js_mkpromise(js);
  if (is_err(promise)) return promise;

  if (is_err(result)) {
    ant_value_t reject_value = js_take_thrown(js, result);
    js_reject_promise(js, promise, reject_value);
  } else js_resolve_promise(js, promise, result);

  return promise;
}

static generator_request_t *generator_dequeue_request(generator_data_t *data) {
  if (!data || !data->queue_head) return NULL;
  generator_request_t *req = data->queue_head;
  data->queue_head = req->next;
  if (!data->queue_head) data->queue_tail = NULL;
  req->next = NULL;
  return req;
}

static void generator_free_queue(generator_data_t *data) {
  if (!data) return;
  generator_request_t *req = data->queue_head;
  
  while (req) {
    generator_request_t *next = req->next;
    free(req);
    req = next;
  }
  
  data->queue_head = NULL;
  data->queue_tail = NULL;
}

static ant_value_t generator_enqueue_request(
  ant_t *js, ant_value_t gen, sv_resume_kind_t kind, ant_value_t value
) {
  generator_data_t *data = generator_data(gen);
  if (!data || !data->is_async) return js_mkerr_typed(js, JS_ERR_TYPE, "Generator is already running");

  ant_value_t promise = js_mkpromise(js);
  if (is_err(promise)) return promise;

  generator_request_t *req = (generator_request_t *)calloc(1, sizeof(*req));
  if (!req) return js_mkerr(js, "out of memory for generator request");

  *req = (generator_request_t){
    .kind = kind,
    .value = value,
    .promise = promise,
    .next = NULL,
  };

  if (data->queue_tail) data->queue_tail->next = req;
  else data->queue_head = req;
  data->queue_tail = req;
  
  return promise;
}

static void generator_settle_request_promise(ant_t *js, ant_value_t promise, ant_value_t result) {
  if (is_err(result)) {
    ant_value_t reject_value = js_take_thrown(js, result);
    js_reject_promise(js, promise, reject_value);
  } else js_resolve_promise(js, promise, result);
}


static bool generator_awaiting_return(ant_value_t gen) {
  generator_data_t *data = generator_data(gen);
  return data && data->awaiting_return;
}

static void generator_finish_return(
  ant_t *js, ant_value_t gen, ant_value_t promise, ant_value_t settled, sv_resume_kind_t kind
) {
  generator_data_t *data = generator_data(gen);
  if (!data) return;
  data->awaiting_return = false;

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, gen);
  GC_ROOT_PIN(js, promise);
  GC_ROOT_PIN(js, settled);

  if (data->coro) data->coro->async_promise = promise;
  ant_value_t result = generator_resume_kind(js, gen, settled, kind);
  GC_ROOT_PIN(js, result);

  if (vtype(result) != kTypePromise || result != promise) {
    generator_settle_request_promise(js, promise, result);
    js_maybe_drain_microtasks_after_async_settle(js);
  }

  GC_ROOT_RESTORE(js, root_mark);
}

static ant_value_t generator_await_return_settle(
  ant_t *js, ant_value_t state, ant_value_t settled, sv_resume_kind_t kind
) {
  ant_value_t gen = js_get_slot(state, SLOT_DATA);
  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, gen);

  generator_finish_return(js, gen, js_get_slot(state, SLOT_CTOR), settled, kind);
  generator_process_queue(js, gen);

  GC_ROOT_RESTORE(js, root_mark);
  return Ant_Value_Undefined;
}

static ant_value_t generator_await_return_fulfilled(ant_params_t) {
  return generator_await_return_settle(js, js_get_slot(call_func, SLOT_DATA), nargs > 0 ? args[0] : Ant_Value_Undefined, SV_RESUME_RETURN);
}

static ant_value_t generator_await_return_rejected(ant_params_t) {
  return generator_await_return_settle(js, js_get_slot(call_func, SLOT_DATA), nargs > 0 ? args[0] : Ant_Value_Undefined, SV_RESUME_THROW);
}

static ant_value_t generator_await_return(ant_t *js, ant_value_t gen, ant_value_t value, ant_value_t promise) {
  generator_data_t *data = generator_data(gen);
  if (!data || !data->is_async) return Ant_Value_Undefined;

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, gen);
  GC_ROOT_PIN(js, value);
  data->awaiting_return = true;

  ant_value_t awaited = vtype(value) == kTypePromise
    ? js_promise_assimilate_awaitable(js, value)
    : js_promise_adopt_thenable(js, value);
    
  GC_ROOT_PIN(js, awaited);
  data = generator_data(gen);
  
  if (!data || (!is_err(awaited) && vtype(awaited) != kTypePromise)) {
    if (data) data->awaiting_return = false;
    GC_ROOT_RESTORE(js, root_mark);
    return Ant_Value_Undefined;
  }

  if (vtype(promise) != kTypePromise) promise = js_mkpromise(js);
  GC_ROOT_PIN(js, promise);
  
  if (is_err(promise)) {
    data->awaiting_return = false;
    GC_ROOT_RESTORE(js, root_mark);
    return promise;
  }

  if (is_err(awaited)) {
    ant_value_t thrown = js_take_thrown(js, awaited);
    GC_ROOT_PIN(js, thrown);
    generator_finish_return(js, gen, promise, thrown, SV_RESUME_THROW);
    GC_ROOT_RESTORE(js, root_mark);
    return promise;
  }

  ant_value_t state = Ant_Object_CreateBare(js);
  GC_ROOT_PIN(js, state);
  js_set_slot_wb(js, state, SLOT_DATA, gen);
  js_set_slot_wb(js, state, SLOT_CTOR, promise);

  ant_value_t on_fulfilled = js_heavy_mkfun(js, generator_await_return_fulfilled, state);
  GC_ROOT_PIN(js, on_fulfilled);
  
  ant_value_t on_rejected = js_heavy_mkfun(js, generator_await_return_rejected, state);
  GC_ROOT_PIN(js, on_rejected);

  Ant_Promise_Observe(js, awaited, on_fulfilled, on_rejected);
  GC_ROOT_RESTORE(js, root_mark);

  return promise;
}

static void generator_process_queue(ant_t *js, ant_value_t gen) {
  generator_data_t *data = generator_data(gen);
  if (!data || !data->is_async) return;

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, gen);

  while (data->state != GEN_EXECUTING && !data->awaiting_return && data->queue_head) {
    generator_request_t *req = generator_dequeue_request(data);
    if (!req) break;

    sv_resume_kind_t kind = req->kind;
    ant_value_t value = req->value;
    ant_value_t promise = req->promise;
    free(req);

    GC_ROOT_SAVE(req_mark, js);
    GC_ROOT_PIN(js, value);
    GC_ROOT_PIN(js, promise);

    ant_value_t awaiting = kind == SV_RESUME_RETURN
      ? generator_await_return(js, gen, value, promise)
      : Ant_Value_Undefined;

    if (is_err(awaiting)) generator_settle_request_promise(js, promise, awaiting);
    else if (awaiting == Ant_Value_Undefined) {
      coroutine_t *coro = data->coro;
      if (coro) coro->async_promise = promise;

      ant_value_t result = generator_resume_kind(js, gen, value, kind);
      GC_ROOT_PIN(js, result);

      if (vtype(result) != kTypePromise || result != promise) {
        generator_settle_request_promise(js, promise, result);
        js_maybe_drain_microtasks_after_async_settle(js);
      }
    }

    GC_ROOT_RESTORE(js, req_mark);
    data = generator_data(gen);
    if (!data) break;
  }

  GC_ROOT_RESTORE(js, root_mark);
}

static coroutine_t *generator_coro(ant_value_t gen) {
  generator_data_t *data = generator_data(gen);
  return data ? data->coro : NULL;
}

static void generator_clear_coro(ant_value_t gen, coroutine_t *coro) {
  generator_data_t *data = generator_data(gen);
  if (data && data->coro == coro) data->coro = NULL;
  if (coro) {
    coro->owner_gen = Ant_Value_Undefined;
    coroutine_unhold(coro, CORO_HOLD_GENERATOR);
  }
}

bool generator_object_holds_coroutine(ant_value_t gen) {
  return generator_coro(gen) != NULL;
}

// TODO: collapse
coroutine_t *generator_get_coro_for_gc(ant_value_t gen) {
  return generator_coro(gen);
}

void generator_mark_for_gc(ant_t *js, ant_value_t gen) {
  generator_data_t *data = generator_data(gen);
  if (!data) return;
  for (generator_request_t *req = data->queue_head; req; req = req->next) {
    gc_mark_value(js, req->value);
    gc_mark_value(js, req->promise);
  }
}

void Ant_Generator_SettleYield(ant_t *js, ant_value_t gen, ant_value_t value) {
  coroutine_t *coro = generator_coro(gen);
  if (!coro || vtype(coro->async_promise) != kTypePromise) return;

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, gen);
  ant_value_t pending = coro->async_promise;
  GC_ROOT_PIN(js, pending);
  
  ant_value_t out = Ant_Iterator_CreateResult(js, value, false);
  GC_ROOT_PIN(js, out);

  coro->async_promise = Ant_Value_Undefined;
  generator_set_state(gen, GEN_SUSPENDED_YIELD);
  js_resolve_promise(js, pending, out);
  js_maybe_drain_microtasks_after_async_settle(js);
  generator_process_queue(js, gen);

  GC_ROOT_RESTORE(js, root_mark);
}

static void generator_queue_yield_tick(ant_t *js, ant_value_t gen, coroutine_t *coro, ant_value_t value) {
  coro->yield_tick = false;
  generator_set_state(gen, GEN_EXECUTING);
  if (!queue_generator_yield_job(js, gen, value)) Ant_Generator_SettleYield(js, gen, value);
}

bool generator_resume_pending_request(ant_t *js, coroutine_t *coro, ant_value_t result) {
  if (!coro || !coro->is_generator || vtype(coro->async_promise) != kTypePromise) return false;

  ant_value_t gen = coro->owner_gen;
  generator_data_t *data = generator_data(gen);
  if (!data || !data->is_async) return false;

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, gen);
  GC_ROOT_PIN(js, result);

  ant_value_t pending = coro->async_promise;
  GC_ROOT_PIN(js, pending);

  if (is_err(result)) {
    ant_value_t reject_value = js_take_thrown(js, result);
    
    GC_ROOT_PIN(js, reject_value);
    coro->async_promise = Ant_Value_Undefined;
    generator_set_state(gen, GEN_COMPLETED);
    generator_clear_coro(gen, coro);
    
    js_reject_promise(js, pending, reject_value);
    js_maybe_drain_microtasks_after_async_settle(js);
    generator_process_queue(js, gen);
    GC_ROOT_RESTORE(js, root_mark);
    
    return true;
  }

  if (coro->act && coro->act->frame_count > 0) {
    if (coro->await_registered) {
      generator_set_state(gen, GEN_EXECUTING);
      GC_ROOT_RESTORE(js, root_mark);
      return true;
    }

    if (coro->yield_tick) {
      generator_queue_yield_tick(js, gen, coro, result);
      GC_ROOT_RESTORE(js, root_mark);
      return true;
    }

    ant_value_t out = Ant_Iterator_CreateResult(js, result, false);
    GC_ROOT_PIN(js, out);
    coro->async_promise = Ant_Value_Undefined;
    generator_set_state(gen, GEN_SUSPENDED_YIELD);
    
    js_resolve_promise(js, pending, out);
    js_maybe_drain_microtasks_after_async_settle(js);
    generator_process_queue(js, gen);
    GC_ROOT_RESTORE(js, root_mark);
    
    return true;
  }

  ant_value_t out = Ant_Iterator_CreateResult(js, result, true);
  GC_ROOT_PIN(js, out);
  coro->async_promise = Ant_Value_Undefined;
  
  generator_set_state(gen, GEN_COMPLETED);
  generator_clear_coro(gen, coro);
  
  js_resolve_promise(js, pending, out);
  js_maybe_drain_microtasks_after_async_settle(js);
  generator_process_queue(js, gen);
  GC_ROOT_RESTORE(js, root_mark);
  
  return true;
}

static void generator_finalize(ant_t *js, ant_object_t *obj) {
  ant_value_t gen = js_obj_from_ptr(obj);
  generator_data_t *data = (generator_data_t *)js_get_native(gen, GENERATOR_NATIVE_TAG);
  
  if (!data) return;
  if (data->coro) generator_clear_coro(gen, data->coro);
  js_clear_native(gen, GENERATOR_NATIVE_TAG);
  
  generator_free_queue(data);
  free(data);
}

static ant_value_t generator_resume_kind_inner(
  ant_t *js, ant_value_t gen, ant_value_t resume_value,
  sv_resume_kind_t resume_kind, bool *raw_done
) {
  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, gen);
  GC_ROOT_PIN(js, resume_value);
  
  generator_data_t *data = generator_data(gen);
  coroutine_t *coro = data ? data->coro : NULL;
  generator_state_t state = data ? data->state : GEN_COMPLETED;
  
  if ((coro && state == GEN_EXECUTING) || (data && data->awaiting_return)) {
    ant_value_t queued = generator_enqueue_request(js, gen, resume_kind, resume_value);
    GC_ROOT_RESTORE(js, root_mark);
    return queued;
  }

  if (!coro || (!coro->act && state != GEN_SUSPENDED_START)) {
    generator_set_state(gen, GEN_COMPLETED);
    if (resume_kind == SV_RESUME_THROW) {
      GC_ROOT_RESTORE(js, root_mark);
      return js_throw(js, resume_value);
    }
    
    ant_value_t out = generator_out(
      js, raw_done, true, resume_kind == SV_RESUME_RETURN
      ? resume_value : Ant_Value_Undefined
    );
    
    GC_ROOT_RESTORE(js, root_mark);
    return out;
  }

  if (state == GEN_COMPLETED) {
    if (resume_kind == SV_RESUME_THROW) {
      GC_ROOT_RESTORE(js, root_mark);
      return js_throw(js, resume_value);
    }
    
    ant_value_t out = generator_out(
      js, raw_done, true, resume_kind == SV_RESUME_RETURN
      ? resume_value : Ant_Value_Undefined
    );
    
    GC_ROOT_RESTORE(js, root_mark);
    return out;
  }
  
  if (state == GEN_SUSPENDED_START && resume_kind == SV_RESUME_THROW) {
    generator_set_state(gen, GEN_COMPLETED);
    generator_clear_coro(gen, coro);
    GC_ROOT_RESTORE(js, root_mark);
    return js_throw(js, resume_value);
  }
  
  if (state == GEN_SUSPENDED_START && resume_kind == SV_RESUME_RETURN) {
    generator_set_state(gen, GEN_COMPLETED);
    generator_clear_coro(gen, coro);
    
    ant_value_t out = generator_out(js, raw_done, true, resume_value);
    GC_ROOT_RESTORE(js, root_mark);
    
    return out;
  }

  generator_set_state(gen, GEN_EXECUTING);
  coroutine_t *saved_active = js->active_async_coro;
  
  coro->active_parent = saved_active;
  coro->active_prev = NULL;
  
  if (saved_active) saved_active->active_prev = coro;
  js->active_async_coro = coro;
  coroutine_hold(coro, CORO_HOLD_ACTIVE);

  sv_vm_t *exec_vm = js->vm;
  ant_value_t result;
  coro->yield_raw = false;

  if (state == GEN_SUSPENDED_START) {
    sv_closure_t *closure = (vtype(coro->async_func) == kTypeFunction) ? js_func_closure(coro->async_func) : NULL;
    if (!closure || !closure->func) result = js_mkerr(js, "invalid generator function");
    else result = sv_execute_closure_entry(
      exec_vm, closure, coro->async_func,
      coro->super_val, coro->new_target, 
      coro->this_val, coro->args, coro->nargs, NULL
    );
  } else if (coro->act && sv_activation_install(exec_vm, coro->act)) {
    exec_vm->suspend.value = resume_value;
    exec_vm->suspend.is_error = (resume_kind == SV_RESUME_THROW);
    exec_vm->suspend.kind = resume_kind;
    exec_vm->suspend.pending = true;
    result = sv_resume_suspended(exec_vm);
  } else result = js_mkerr(js, "generator activation lost");

  bool suspended_now = true;
  bool yielded_here = exec_vm->suspend.active && exec_vm->suspend.entry_fp >= 0;
  
  if (yielded_here) {
    sv_activation_t *act = sv_activation_capture(exec_vm, exec_vm->suspend.entry_fp, coro->act);
    if (act) {
      coro->act = act;
      gc_remember_coroutine(js, coro);
    } else {
      sv_activation_discard(exec_vm, exec_vm->suspend.entry_fp);
      suspended_now = false;
      result = js_mkerr(js, "out of memory capturing generator activation");
    }
  }
  
  if (suspended_now) suspended_now = coro->act && coro->act->frame_count > 0;
  GC_ROOT_PIN(js, result);
  
  js->active_async_coro = saved_active;
  if (saved_active) saved_active->active_prev = NULL;
  
  coro->active_parent = NULL;
  coro->active_prev = NULL;
  coroutine_unhold(coro, CORO_HOLD_ACTIVE);

  if (is_err(result)) {
    generator_set_state(gen, GEN_COMPLETED);
    generator_clear_coro(gen, coro);
    GC_ROOT_RESTORE(js, root_mark);
    return result;
  }

  if (suspended_now) {
    if (generator_is_async(gen) && (coro->await_registered || coro->yield_tick)) {
      generator_set_state(gen, GEN_EXECUTING);
      
      if (vtype(coro->async_promise) != kTypePromise) {
        coro->async_promise = js_mkpromise(js);
        GC_ROOT_PIN(js, coro->async_promise);
      }
      if (coro->yield_tick) generator_queue_yield_tick(js, gen, coro, result);
      
      ant_value_t out = coro->async_promise;
      GC_ROOT_RESTORE(js, root_mark);
      return out;
    }
    
    generator_set_state(gen, GEN_SUSPENDED_YIELD);
    bool raw = coro->yield_raw;
    coro->yield_raw = false;
    
    ant_value_t out = raw
      ? generator_out_raw(js, raw_done, result)
      : generator_out(js, raw_done, false, result);
    
    GC_ROOT_RESTORE(js, root_mark);
    return out;
  }

  generator_set_state(gen, GEN_COMPLETED);
  generator_clear_coro(gen, coro);
  
  ant_value_t out = generator_out(js, raw_done, true, result);
  GC_ROOT_RESTORE(js, root_mark);
  
  return out;
}

static ant_value_t generator_resume_kind_raw(
  ant_t *js, ant_value_t gen, ant_value_t resume_value,
  sv_resume_kind_t resume_kind, bool *raw_done
) {
  coroutine_t *coro = generator_coro(gen);
  if (coro) coroutine_retain(coro);
  
  ant_value_t result = generator_resume_kind_inner(js, gen, resume_value, resume_kind, raw_done);
  if (coro) coroutine_release(coro);

  return result;
}

static ant_value_t generator_resume_kind(
  ant_t *js, ant_value_t gen, ant_value_t resume_value, sv_resume_kind_t resume_kind
) {
  return generator_resume_kind_raw(js, gen, resume_value, resume_kind, NULL);
}

static ant_value_t generator_resume(ant_t *js, ant_value_t gen, ant_value_t resume_value) {
  return generator_resume_kind(js, gen, resume_value, SV_RESUME_NEXT);
}

static ant_value_t generator_next(ant_params_t) {
  if (vtype(call_this) != kTypeGenerator)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Generator.prototype.next called on incompatible receiver");

  if (generator_state(call_this) == GEN_EXECUTING && !generator_is_async(call_this))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Generator is already running");
    
  ant_value_t resume_value = nargs > 0 ? args[0] : Ant_Value_Undefined;
  ant_value_t result = generator_resume(js, call_this, resume_value);
  
  if (generator_is_async(call_this) && vtype(result) == kTypePromise) return result;
  return generator_is_async(call_this) ? generator_async_wrap_result(js, result) : result;
}

static ant_value_t generator_return(ant_params_t) {
  if (vtype(call_this) != kTypeGenerator)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Generator.prototype.return called on incompatible receiver");

  generator_state_t state = generator_state(call_this);
  if (state == GEN_EXECUTING && !generator_is_async(call_this))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Generator is already running");
  
  ant_value_t value = nargs > 0 ? args[0] : Ant_Value_Undefined;
  bool awaitable = is_object_type(value) || vtype(value) == kTypeBuiltin;
  
  if (awaitable && generator_is_async(call_this) && state != GEN_EXECUTING && !generator_awaiting_return(call_this)) {
    ant_value_t awaiting = generator_await_return(js, call_this, value, Ant_Value_Undefined);
    if (is_err(awaiting)) return generator_async_wrap_result(js, awaiting);
    
    if (awaiting != Ant_Value_Undefined) {
      GC_ROOT_SAVE(awaiting_mark, js);
      GC_ROOT_PIN(js, awaiting);
      generator_process_queue(js, call_this);
      GC_ROOT_RESTORE(js, awaiting_mark);
      return awaiting;
    }
  }

  ant_value_t result = generator_resume_kind(js, call_this, value, SV_RESUME_RETURN);
  if (!generator_is_async(call_this)) return result;

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, result);
  
  if (vtype(result) != kTypePromise) result = generator_async_wrap_result(js, result);
  GC_ROOT_PIN(js, result);
  
  generator_process_queue(js, call_this);
  GC_ROOT_RESTORE(js, root_mark);

  return result;
}

static ant_value_t generator_throw(ant_params_t) {
  if (vtype(call_this) != kTypeGenerator)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Generator.prototype.throw called on incompatible receiver");
    
  generator_state_t state = generator_state(call_this);
  if (state == GEN_EXECUTING && !generator_is_async(call_this))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Generator is already running");
    
  ant_value_t value = nargs > 0 ? args[0] : Ant_Value_Undefined;
  ant_value_t result = generator_resume_kind(js, call_this, value, SV_RESUME_THROW);
  
  if (generator_is_async(call_this) && vtype(result) == kTypePromise) return result;
  return generator_is_async(call_this) ? generator_async_wrap_result(js, result) : result;
}

bool js_generator_can_resume_sync(ant_value_t gen, ant_value_t method, sv_resume_kind_t kind) {
  if (vtype(gen) != kTypeGenerator || vtype(method) != kTypeBuiltin) return false;

  generator_data_t *data = generator_data(gen);
  if (!data || data->is_async || data->state == GEN_EXECUTING) return false;

  switch (kind) {
    case SV_RESUME_NEXT: return js_cfunc_same_entrypoint(method, generator_next);
    case SV_RESUME_RETURN: return js_cfunc_same_entrypoint(method, generator_return);
    case SV_RESUME_THROW: return js_cfunc_same_entrypoint(method, generator_throw);
  }

  return false;
}

ant_value_t js_generator_resume_sync(
  ant_t *js, ant_value_t gen, ant_value_t value,
  sv_resume_kind_t kind, bool *out_done
) {
  if (js_interrupt_pending(js)) return js_interrupt_raise(js);
  if (sv_check_c_stack_overflow(js)) return Ant_Error_CreateStackOverflow(js);
  return Ant_Silver_FinishNativeCall(js, generator_resume_kind_raw(js, gen, value, kind, out_done));
}

static bool generator_iter_advance(ant_t *js, iterator_t *it, ant_value_t *out) {
  bool done = true;
  ant_value_t value = js_generator_resume_sync(js, it->iterator, Ant_Value_Undefined, SV_RESUME_NEXT, &done);
  
  if (is_err(value) || done) return false;
  *out = value;
  
  return true;
}

js_iter_advance_fn Ant_Generator_IterAdvance(ant_value_t iterator, ant_value_t next_method) {
  return js_generator_can_resume_sync(iterator, next_method, SV_RESUME_NEXT) ? generator_iter_advance : NULL;
}

void init_generator_module(ant_t *js) {  
  ant_value_t generator_func_proto = js_get_slot(js->global, SLOT_GENERATOR_PROTO);
  ant_value_t async_generator_func_proto = js_get_slot(js->global, SLOT_ASYNC_GENERATOR_PROTO);
  
  mkprop(
    js, generator_func_proto, js->sym.toStringTag_sym,
    Ant_String_FromLiteral(js, "GeneratorFunction"), ANT_PROP_ATTR_CONFIGURABLE);
  
  mkprop(
    js, async_generator_func_proto, js->sym.toStringTag_sym,
    Ant_String_FromLiteral(js, "AsyncGeneratorFunction"), ANT_PROP_ATTR_CONFIGURABLE);

  ant_value_t proto = js->sym.generator_proto;
  js_set_proto_wb(js, proto, js->sym.iterator_proto);
  
  defmethod(js, proto, "next", 4, Ant_Function_CreateWithArity(generator_next, 1));
  defmethod(js, proto, "return", 6, Ant_Function_CreateWithArity(generator_return, 1));
  defmethod(js, proto, "throw", 5, Ant_Function_CreateWithArity(generator_throw, 1));
  mkprop(js, proto, js->sym.toStringTag_sym, Ant_String_FromLiteral(js, "Generator"), ANT_PROP_ATTR_CONFIGURABLE);

  ant_value_t async_proto = js->sym.async_generator_proto;
  js_set_proto_wb(js, async_proto, js->sym.async_iterator_proto);
  
  defmethod(js, async_proto, "next", 4, Ant_Function_CreateWithArity(generator_next, 1));
  defmethod(js, async_proto, "return", 6, Ant_Function_CreateWithArity(generator_return, 1));
  defmethod(js, async_proto, "throw", 5, Ant_Function_CreateWithArity(generator_throw, 1));
  
  mkprop(js, async_proto, js->sym.toStringTag_sym, Ant_String_FromLiteral(js, "AsyncGenerator"), ANT_PROP_ATTR_CONFIGURABLE);
}

ant_value_t sv_call_generator_closure_dispatch(
  sv_vm_t *caller_vm, ant_t *js, sv_closure_t *closure,
  ant_value_t callee_func, ant_value_t super_val, ant_value_t new_target,
  ant_value_t this_val, ant_value_t *args, int argc
) {
  if (!closure || !closure->func) return js_mkerr(js, "invalid generator function");
  
  coroutine_t *coro = (coroutine_t *)calloc(1, sizeof(coroutine_t));
  if (!coro) return js_mkerr(js, "out of memory for generator");

  ant_value_t *copied_args = NULL;
  if (argc > 0 && args) {
    copied_args = (ant_value_t *)calloc(1, sizeof(ant_value_t) * (size_t)argc);
    if (!copied_args) {
      free(coro);
      return js_mkerr(js, "out of memory for generator args");
    }
    memcpy(copied_args, args, sizeof(ant_value_t) * (size_t)argc);
  }

  ant_value_t gen = js_mkgenerator(js);
  if (is_err(gen)) {
    if (copied_args) free(copied_args);
    free(coro);
    return gen;
  }

  generator_data_t *data = (generator_data_t *)calloc(1, sizeof(*data));
  if (!data) {
    if (copied_args) free(copied_args);
    free(coro);
    return js_mkerr(js, "out of memory for generator data");
  }

  *coro = (coroutine_t){
    .js = js,
    .is_generator = true,
    .this_val = this_val,
    .super_val = super_val,
    .new_target = new_target,
    .awaited_promise = Ant_Value_Undefined,
    .async_func = callee_func,
    .owner_gen = gen,
    .args = copied_args,
    .nargs = argc,
    .active_parent = NULL,
    .async_promise = Ant_Value_Undefined,
    .refcount = 1,
    .hold_bits = 0,
    .await_registered = false,
  };

  *data = (generator_data_t){
    .coro = coro,
    .state = GEN_SUSPENDED_START,
    .is_async = closure->func->is_async,
  };
  
  coroutine_hold(coro, CORO_HOLD_GENERATOR);
  coroutine_release(coro);

  js_set_native(gen, data, GENERATOR_NATIVE_TAG);
  js_set_finalizer(gen, generator_finalize);
  fixed_arena_note_finalizer(js_obj_ptr(gen));

  ant_value_t prototype_target = js_resolve_bound_target(callee_func);
  ant_value_t instance_proto = js_get(js, prototype_target, "prototype");
  
  if (is_object_type(instance_proto)) js_set_proto_wb(js, gen, instance_proto);
  else if (data->is_async && is_object_type(js->sym.async_generator_proto))
    js_set_proto_wb(js, gen, js->sym.async_generator_proto);

  return gen;
}
