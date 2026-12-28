#include "sugar.h"
#include "internal.h"
#include "silver/vm.h"
#include "silver/engine.h"
#include "silver/ops/async.h"
#include "modules/promise.h"
#include "modules/generator.h"

static constexpr uint32_t CORO_FREE_MAX = 256;
static constexpr size_t CORO_POOLED_ACT_MAX = 4096;

static void coroutine_park_act(ant_t *js, sv_activation_t *act) {
  if (!act) return;
  if (js->act_free_count >= CORO_FREE_MAX) {
    free(act);
    return;
  }

  act->next_free = js->act_free;
  js->act_free = act;
  js->act_free_count++;
}

sv_activation_t *coroutine_take_act(ant_t *js) {
  sv_activation_t *act = js->act_free;
  if (!act) return NULL;

  js->act_free = act->next_free;
  js->act_free_count--;
  act->next_free = NULL;

  return act;
}

coroutine_t *coroutine_alloc_detached(ant_t *js) {
  coroutine_t *coro = coroutine_alloc(js);
  if (!coro) return NULL;

  coroutine_park_act(js, coro->act);
  coro->act = NULL;

  return coro;
}

coroutine_t *coroutine_alloc(ant_t *js) {
  coroutine_t *coro = js->coro_free;
  if (!coro) return calloc(1, sizeof(coroutine_t));
  
  js->coro_free = coro->active_parent;
  js->coro_free_count--;
  
  sv_activation_t *act = coro->act;
  *coro = (coroutine_t){ .act = act };
  
  return coro;
}

bool coroutine_pending(const coroutine_t *coro) {
  return coro->tail_await || (coro->act && coro->act->frame_count > 0);
}

void coroutine_pool_destroy(ant_t *js) {
  while (js->coro_free) {
    coroutine_t *next = js->coro_free->active_parent;
    free(js->coro_free->act);
    free(js->coro_free);
    js->coro_free = next;
  }

  while (js->act_free) {
    sv_activation_t *next = js->act_free->next_free;
    free(js->act_free);
    js->act_free = next;
  }
  
  js->coro_free_count = 0;
  js->act_free_count = 0;
}

static void coroutine_seal_activation(coroutine_t *coro) {
  sv_activation_seal(coro->js, coro->act);
  coro->act->frame_count = 0;
}

static void destroy_coroutine_resources(coroutine_t *coro, bool keep_act) {
  if (!coro) return;
  if (coro->js) gc_forget_coroutine(coro->js, coro);

  if (coro->args) {
    free(coro->args);
    coro->args = NULL;
  }

  if (coro->act) {
    coroutine_seal_activation(coro);
    
    if (!keep_act || coro->act->capacity > CORO_POOLED_ACT_MAX) {
      free(coro->act);
      coro->act = NULL;
    }
  }

  if (coro->module_eval_ctx) {
    free(coro->module_eval_ctx);
    coro->module_eval_ctx = NULL;
  }

  coro->js = NULL;
  coro->active_parent = NULL;
}

void coroutine_release_storage(coroutine_t *coro) {
  if (!coro) return;
  
  ant_t *js = coro->js;
  bool pooled = js && !js->destroying && js->coro_free_count < CORO_FREE_MAX;
  destroy_coroutine_resources(coro, pooled);
  
  if (!pooled) {
    free(coro->act);
    free(coro);
    return;
  }
  
  coro->active_parent = js->coro_free;
  js->coro_free = coro;
  js->coro_free_count++;
}

void coroutine_hold(coroutine_t *coro, uint8_t hold) {
  if (!coro || (coro->hold_bits & hold)) return;
  coro->hold_bits |= hold;
  coroutine_retain(coro);
}

void coroutine_unhold(coroutine_t *coro, uint8_t hold) {
  if (!coro || !(coro->hold_bits & hold)) return;
  coro->hold_bits &= (uint8_t)~hold;
  coroutine_release(coro);
}

bool coroutine_cancel(coroutine_t *coro) {
  if (!coro) return false;

  bool suspended = coro->await_registered ||
    (coro->act && coro->act->frame_count > 0);

  coroutine_clear_await_registration(coro);
  return suspended;
}

static bool coroutine_detach_await_registration(coroutine_t *coro) {
  if (!coro || !coro->await_registered) return false;

  ant_t *js = coro->js;
  ant_value_t promise = coro->awaited_promise;
  bool direct_resume = coro->await_resume_job != 0;
  
  coro->await_registered = false;
  coro->awaited_promise = Ant_Value_Undefined;
  coro->await_resume_job = 0;

  if (!direct_resume && js && vtype(promise) == kTypePromise)
    Ant_Promise_ClearAwaitCoroutine(js, promise, coro);

  bool held = (coro->hold_bits & CORO_HOLD_AWAIT) != 0;
  coro->hold_bits &= (uint8_t)~CORO_HOLD_AWAIT;
  
  return held;
}

void coroutine_clear_await_registration(coroutine_t *coro) {
  if (coro && coro->await_registered && !coro->await_resume_job)
    Ant_Promise_RemoveWaiter(coro->js, coro->awaited_promise, coro);
  if (coroutine_detach_await_registration(coro)) coroutine_release(coro);
}

void coroutine_abandon_await(coroutine_t *coro) {
  if (!coro) return;
  
  coro->await_registered = false;
  coro->awaited_promise = Ant_Value_Undefined;
  
  bool held = (coro->hold_bits & CORO_HOLD_AWAIT) != 0;
  coro->hold_bits &= (uint8_t)~CORO_HOLD_AWAIT;
  
  if (!held) return;

  if (
    coro->refcount > 1 && coro->act &&
    !(coro->hold_bits & CORO_HOLD_ACTIVE)
  ) coroutine_seal_activation(coro);

  coroutine_release(coro);
}

static void coroutine_activate(ant_t *js, coroutine_t *coro) {
  if (!js || !coro) return;

  coro->active_parent = js->active_async_coro;
  coro->active_prev = NULL;

  if (js->active_async_coro) js->active_async_coro->active_prev = coro;
  js->active_async_coro = coro;

  if (coro->module_eval_ctx) js_module_eval_ctx_push(js, coro->module_eval_ctx);
  coroutine_hold(coro, CORO_HOLD_ACTIVE);
}

static void coroutine_deactivate(ant_t *js, coroutine_t *coro) {
  if (!js || !coro) return;

  if (coro->module_eval_ctx) js_module_eval_ctx_pop(js, coro->module_eval_ctx);
  if (coro->active_prev) coro->active_prev->active_parent = coro->active_parent;
  else if (js->active_async_coro == coro) js->active_async_coro = coro->active_parent;
  if (coro->active_parent) coro->active_parent->active_prev = coro->active_prev;

  coro->active_parent = NULL;
  coro->active_prev = NULL;
  coroutine_unhold(coro, CORO_HOLD_ACTIVE);
}

static ant_value_t coroutine_capture(ant_t *js, sv_vm_t *vm, coroutine_t *coro, ant_value_t result) {
  if (!vm->suspend.active || vm->suspend.entry_fp < 0) return result;

  sv_activation_t *act = sv_activation_capture(vm, vm->suspend.entry_fp, coro->act);
  if (act) {
    coro->act = act;
    gc_remember_coroutine(js, coro);
    return result;
  }

  sv_activation_discard(vm, vm->suspend.entry_fp);
  return js_mkerr(js, "out of memory capturing activation");
}

static ant_value_t coroutine_resume_and_recapture(
  ant_t *js, sv_vm_t *vm, coroutine_t *coro, ant_value_t value, bool is_error
) {
  vm->suspend.value = value;
  vm->suspend.is_error = is_error;
  vm->suspend.kind = is_error ? SV_RESUME_THROW : SV_RESUME_NEXT;
  vm->suspend.pending = true;

  return coroutine_capture(js, vm, coro, sv_resume_suspended(vm));
}

static ant_value_t coroutine_install_and_resume(ant_t *js, coroutine_t *coro, ant_value_t value, bool is_error) {
  if (sv_activation_install(js->vm, coro->act)) return coroutine_resume_and_recapture(js, js->vm, coro, value, is_error);
  coroutine_seal_activation(coro);
  return js_mkerr(js, "failed to install async activation");
}

ant_value_t Ant_Coroutine_StartModule(ant_t *js, sv_func_t *func, coroutine_t **out) {
  GC_ROOT_SCOPE(root_mark, js);
  ant_value_t promise = func->is_tla ? js_mkpromise(js) : Ant_Value_Undefined;
  GC_ROOT_PIN(js, promise);

  coroutine_t *coro = coroutine_alloc(js);
  if (!coro) return js_mkerr(js, "out of memory for module coroutine");
  sv_async_init_activation(coro, js, promise, Ant_Value_Undefined, Ant_Value_Undefined, Ant_Value_Undefined, Ant_Value_Undefined, 0);

  ant_value_t result = sv_capture_tla_module_ctx(js, coro);
  if (!is_err(result)) {
    coroutine_activate(js, coro);
    result = coroutine_capture(js, js->vm, coro, sv_execute_entry(js->vm, func, Ant_Value_Undefined, NULL, 0));
    coroutine_deactivate(js, coro);
  }

  if (!is_err(result) && coroutine_pending(coro)) {
    *out = coro;
    return Ant_Value_Undefined;
  }
  coroutine_release(coro);
  return is_err(result) ? result : js_mkerr(js, "module did not pause");
}

ant_value_t Ant_Coroutine_ResumeModule(ant_t *js, coroutine_t *coro) {
  GC_ROOT_SCOPE(root_mark, js);
  ant_value_t promise = coro->async_promise;
  GC_ROOT_PIN(js, promise);

  coroutine_activate(js, coro);
  ant_value_t result = coroutine_install_and_resume(js, coro, Ant_Value_Undefined, false);
  bool pending = coroutine_pending(coro);
  coroutine_deactivate(js, coro);
  coroutine_release(coro);

  if (vtype(promise) != kTypePromise || (!pending && js_terminating_error(js, result))) return result;
  if (pending) return promise;
  if (is_err(result)) js_reject_promise(js, promise, js_take_thrown(js, result));
  else js_resolve_promise(js, promise, result);
  return promise;
}

static void settle_tail_await(ant_t *js, coroutine_t *coro, ant_value_t value, bool is_error) {
  coro->tail_await = false;
  gc_forget_coroutine(js, coro);
  
  if (is_error) js_reject_promise(js, coro->async_promise, value);
  else js_resolve_promise(js, coro->async_promise, value);
  
  js_maybe_drain_microtasks_after_async_settle(js);
}

static void resume_coroutine_if_suspended(
  ant_t *js, coroutine_t *coro, ant_value_t value, bool is_error
) {
  if (!coro) return;
  
  if (coro->tail_await) {
    settle_tail_await(js, coro, value, is_error);
    return;
  }

  if (coro->act && coro->act->frame_count > 0) {
    coroutine_activate(js, coro);
    ant_value_t result = coroutine_install_and_resume(js, coro, value, is_error);

    bool suspended_again = coroutine_pending(coro);
    coroutine_deactivate(js, coro);

    if (suspended_again) {
      generator_resume_pending_request(js, coro, result);
      return;
    }

    if (generator_resume_pending_request(js, coro, result)) return;

    if (is_err(result)) {
      ant_value_t reject_value = js_take_thrown(js, result);
      js_reject_promise(js, coro->async_promise, reject_value);
    } else js_resolve_promise(js, coro->async_promise, result);
    
    js_maybe_drain_microtasks_after_async_settle(js);
    
    return;
  }
}

void Ant_Coroutine_ResumeAwaitJob(ant_t *js, coroutine_t *coro, ant_value_t value, bool is_error) {
  coro->await_registered = false;
  coro->awaited_promise = Ant_Value_Undefined;
  coro->await_resume_job = 0;
  resume_coroutine_if_suspended(js, coro, value, is_error);
}

void Ant_Coroutine_DeferResume(ant_t *js, coroutine_t *coro, ant_value_t value, bool is_error) {
  if (!coro) return;
  bool held = coroutine_detach_await_registration(coro);
  
  if (queue_await_settle_job(coro, value, is_error)) coro->await_registered = true;
  else resume_coroutine_if_suspended(js, coro, value, is_error);
  
  if (held) coroutine_release(coro);
}

void Ant_Coroutine_SettleAndResume(ant_t *js, coroutine_t *coro, ant_value_t value, bool is_error) {
  if (!coro) return;
  if (!coroutine_detach_await_registration(coro)) coroutine_retain(coro);
  resume_coroutine_if_suspended(js, coro, value, is_error);
  coroutine_release(coro);
}
