#include <stdlib.h>
#include <string.h>

#include "cfunc.h"
#include "errors.h"
#include "internal.h"
#include "props.h"
#include "sugar.h"
#include "protectors.h"
#include "gc/roots.h"
#include "silver/call.h"
#include "silver/engine.h"
#include "silver/glue.h"
#include "modules/promise.h"
#include "modules/async_context.h"
#include "modules/process.h"

static const UT_icd promise_handler_icd = {
  .sz = sizeof(promise_handler_t),
  .init = NULL,
  .copy = NULL,
  .dtor = NULL,
};

static inline uint32_t promise_handler_count(const ant_promise_state_t *pd) {
  if (!pd) return 0;
  if (pd->has_inline_handler) return 1;
  return pd->handlers ? utarray_len(pd->handlers) : 0;
}

static inline bool promise_has_handlers(const ant_promise_state_t *pd) {
  return promise_handler_count(pd) != 0;
}

static inline void promise_context_barrier(ant_t *js, ant_value_t promise, ant_value_t context) {
  if (__builtin_expect(context == Ant_Value_Undefined, 1)) return;
  gc_write_barrier(js, js_obj_ptr(js_as_obj(promise)), context);
}

static bool promise_handler_append(ant_promise_state_t *pd, const promise_handler_t *handler) {
  if (!pd || !handler) return false;

  uint32_t count = promise_handler_count(pd);
  if (count == 0) {
    pd->inline_handler = *handler;
    pd->has_inline_handler = true;
    return true;
  }

  if (!pd->handlers) {
    promise_handler_list_t *list = calloc(1, sizeof(*list));
    if (!list) return false;
    utarray_init(&list->items, &promise_handler_icd);
    pd->handlers = &list->items;
  }
  
  if (count == 1) {
    utarray_push_back(pd->handlers, &pd->inline_handler);
    pd->inline_handler = (promise_handler_t){ 0 };
    pd->has_inline_handler = false;
  }
  
  utarray_push_back(pd->handlers, handler);
  return true;
}

static inline promise_handler_t *promise_handler_at(ant_promise_state_t *pd, uint32_t index) {
  if (!pd || index >= promise_handler_count(pd)) return NULL;
  if (pd->has_inline_handler) return &pd->inline_handler;
  return (promise_handler_t *)utarray_eltptr(pd->handlers, (unsigned int)index);
}

static void promise_handler_remove(ant_promise_state_t *pd, promise_handler_t *handler) {
  if (pd->has_inline_handler) {
    pd->inline_handler = (promise_handler_t){ 0 };
    pd->has_inline_handler = false;
    return;
  }

  uint32_t index = (uint32_t)utarray_eltidx(pd->handlers, handler);
  uint32_t *traced = ant_promise_handlers_traced(pd->handlers);
  if (index < *traced) (*traced)--;
  utarray_erase(pd->handlers, index, 1);
  if (utarray_len(pd->handlers) != 1) return;

  pd->inline_handler = *(promise_handler_t *)utarray_front(pd->handlers);
  pd->has_inline_handler = true;
  utarray_clear(pd->handlers);
  *traced = 0;
}

static promise_handler_t *promise_find_waiter(ant_promise_state_t *pd, const coroutine_t *coro) {
  if (pd->has_inline_handler) return promise_handler_waiter(&pd->inline_handler) == coro ? &pd->inline_handler : NULL;
  if (!pd->handlers) return NULL;

  for (promise_handler_t *h = utarray_front(pd->handlers); h; h = utarray_next(pd->handlers, h))
    if (promise_handler_waiter(h) == coro) return h;
  return NULL;
}

static inline void promise_handlers_clear(ant_promise_state_t *pd) {
  if (!pd) return;
  pd->has_inline_handler = false;
  pd->inline_handler = (promise_handler_t){ 0 };
  if (!pd->handlers) return;
  utarray_clear(pd->handlers);
  *ant_promise_handlers_traced(pd->handlers) = 0;
}

ant_promise_state_t *js_promise_data(ant_t *js, ant_value_t promise, bool create) {
  if (vtype(promise) != kTypePromise) return NULL;
  ant_object_t *obj = js_obj_ptr(js_as_obj(promise));
  if (!obj) return NULL;
  
  ant_promise_state_t *existing = ant_object_promise_state(obj);
  if (existing) return existing;
  if (!create) return NULL;

  ant_promise_state_t *entry = gc_promise_state_alloc(js);
  if (!entry) return NULL;
  
  entry->promise_id = ++js->last_promise_id;
  entry->trigger_parent = Ant_Value_Undefined;
  entry->inline_handler = (promise_handler_t){ 0 };
  entry->handlers = NULL;
  entry->has_inline_handler = false;
  entry->state = 0;
  entry->value = Ant_Value_Undefined;
  entry->trigger_queued = false;
  entry->is_handled = false;
  entry->unhandled_reported = false;
  entry->handled_report_pending = false;
  ant_object_make_promise(obj, entry);
  
  return entry;
}

js_promise_settlement_t js_promise_get_settlement(
  ant_t *js, ant_value_t promise, ant_value_t *value_out
) {
  if (value_out) *value_out = Ant_Value_Undefined;
  ant_promise_state_t *pd = js_promise_data(js, promise, false);

  if (!pd) return JS_PROMISE_INVALID;
  if (pd->state == 0) return JS_PROMISE_PENDING;
  if (value_out) *value_out = pd->value;

  return pd->state == 1 ? JS_PROMISE_FULFILLED : JS_PROMISE_REJECTED;
}

uint32_t js_promise_id(ant_t *js, ant_value_t p) {
  ant_promise_state_t *pd = js_promise_data(js, p, false);
  return pd ? pd->promise_id : 0;
}

bool js_mark_promise_trigger_queued(ant_t *js, ant_value_t promise) {
  ant_promise_state_t *pd = js_promise_data(js, promise, false);
  if (!pd) return true;
  if (pd->trigger_queued) return false;
  pd->trigger_queued = true;
  return true;
}

void js_mark_promise_trigger_dequeued(ant_t *js, ant_value_t promise) {
  ant_promise_state_t *pd = js_promise_data(js, promise, false);
  if (!pd) return;
  pd->trigger_queued = false;
}

ant_value_t js_mkpromise(ant_t *js) {
  ant_value_t promise_proto = js->sym.promise_proto;
  ant_value_t obj = is_object_type(promise_proto) ? js_mkobj_with_proto(js, promise_proto) : mkobj(js, 0);

  if (is_err(obj)) return obj;
  if (!js_promise_data(js, mkval(kTypePromise, vdata(obj)), true))
    return Ant_Error_CreateOutOfMemory(js);

  return mkval(kTypePromise, vdata(obj));
}

ant_value_t js_mkgenerator(ant_t *js) {
  ant_value_t obj = mkobj(js, 0);
  if (is_err(obj)) return obj;

  ant_object_t *ptr = js_obj_ptr(obj);
  if (!ptr) return js_mkerr(js, "invalid generator object");
  ptr->type_tag = kTypeGenerator;

  ant_value_t gen = mkval(kTypeGenerator, vdata(obj));
  if (is_object_type(js->sym.generator_proto))
    js_set_proto_init(gen, js->sym.generator_proto);

  return gen;
}

void Ant_Promise_Observe(ant_t *js, ant_value_t promise, ant_value_t on_fulfilled, ant_value_t on_rejected) {
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, promise);
  GC_ROOT_PIN(js, on_fulfilled);
  GC_ROOT_PIN(js, on_rejected);

  ant_value_t awaited = is_err(promise) 
    ? promise 
    : js_promise_assimilate_awaitable(js, promise);
  
  GC_ROOT_PIN(js, awaited);
  
  ant_value_t result = is_err(awaited) 
    ? awaited 
    : js_promise_react(js, awaited, on_fulfilled, on_rejected);
  
  if (is_err(result)) {
    ant_value_t reason = Ant_Error_ConsumeMarker(js, result);
    queue_microtask_with_args(js, on_rejected, &reason, 1);
  }
  else js_mark_promise_handled(js, result);
}

static void promise_track_rejection(ant_t *js, ant_value_t promise) {
  if (js->pending_rejections.len >= js->pending_rejections.cap) {
    size_t new_cap = js->pending_rejections.cap ? js->pending_rejections.cap * 2 : 16;
    ant_value_t *ns = realloc(js->pending_rejections.items, new_cap * sizeof(*ns));
    if (ns) { js->pending_rejections.items = ns; js->pending_rejections.cap = new_cap; }
  }

  if (js->pending_rejections.len < js->pending_rejections.cap)
    js->pending_rejections.items[js->pending_rejections.len++] = promise;
}

static __attribute__((noinline)) void promise_capture_rejection_context(ant_t *js, ant_value_t promise) {
  js_set_slot_wb(js, promise, SLOT_ASYNC_CONTEXT, js->async_context);
  js->pending_rejections.contextual = true;
}

static ant_value_t promise_take_rejection_context(ant_t *js, ant_value_t promise) {
  if (__builtin_expect(!js->pending_rejections.contextual, 1)) return Ant_Value_Undefined;

  ant_value_t context = js_get_slot(promise, SLOT_ASYNC_CONTEXT);
  if (context != Ant_Value_Undefined) js_set_slot(promise, SLOT_ASYNC_CONTEXT, Ant_Value_Undefined);
  return context;
}

void js_mark_promise_handled(ant_t *js, ant_value_t promise) {
  ant_promise_state_t *pd = js_promise_data(js, promise, false);
  if (!pd || pd->is_handled) return;

  pd->is_handled = true;
  if (!pd->unhandled_reported) return;

  pd->unhandled_reported = false;
  pd->handled_report_pending = true;
  js->pending_rejections.late_handled = true;
  promise_track_rejection(js, promise);
}

static inline ant_value_t js_get_thenable_then(ant_t *js, ant_value_t value) {
  if (!is_object_type(value) && vtype(value) != kTypeBuiltin) return Ant_Value_Undefined;

  if (
    vtype(value) == kTypePromise &&
    ant_protector_intact(js, ANT_PROTECTOR_PROMISE_THEN) &&
    js_get_slot(value, SLOT_PROTO) == js->sym.promise_proto
  ) return js->sym.promise_then;

  if (vtype(value) == kTypeObject && js_then_known_absent(js, js_obj_ptr(js_as_obj(value)))) return Ant_Value_Undefined;
  return js_get_then_property(js, value);
}

static ant_value_t promise_get_constructor(ant_t *js, ant_value_t promise) {
  ant_value_t cur = js_as_obj(promise);
  for (int depth = 0; depth < 8 && vtype(cur) == kTypeObject; depth++) {
    const ant_object_t *ptr = vptr(cur);
    if (!ptr->shape || ptr->flags.is_exotic) break;

    int32_t slot = ant_shape_lookup_interned(ptr->shape, js->intern.constructor);
    if (slot >= 0) {
      const ant_shape_prop_t *prop = ant_shape_prop_at(ptr->shape, (uint32_t)slot);
      if (prop->has_getter || prop->has_setter) break;
      return ant_object_prop_get_unchecked(ptr, (uint32_t)slot);
    }

    cur = ant_object_proto(ptr);
  }

  return js_getprop_fallback(js, promise, "constructor");
}

ant_value_t js_promise_assimilate_awaitable(ant_t *js, ant_value_t value) {
  if (
    vtype(value) == kTypePromise &&
    ant_protector_intact(js, ANT_PROTECTOR_PROMISE_CONSTRUCTOR) &&
    js_get_slot(value, SLOT_PROTO) == js->sym.promise_proto
  ) return value;

  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, value);

  bool is_promise = vtype(value) == kTypePromise;
  ant_value_t ctor = is_promise
    ? promise_get_constructor(js, value)
    : Ant_Value_Undefined;

  if (is_err(ctor)) return ctor;

  if (is_promise && strict_eq_values(js, ctor, js->sym.promise_ctor)) return value;

  ant_value_t promise = js_mkpromise(js);
  GC_ROOT_PIN(js, promise);
  if (is_err(promise)) return promise;

  js_resolve_promise(js, promise, value);

  return promise;
}

ant_value_t js_promise_adopt_thenable_slow(ant_t *js, ant_value_t value) {
  ant_value_t then_fn = js_get_then_property(js, value);
  if (!is_err(then_fn) && !is_callable(then_fn)) return value;

  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, value);
  GC_ROOT_PIN(js, then_fn);

  ant_value_t promise = js_mkpromise(js);
  GC_ROOT_PIN(js, promise);
  if (is_err(promise)) return promise;

  if (is_err(then_fn)) js_reject_promise(js, promise, then_fn);
  else if (!queue_promise_thenable_job(js, promise, value, then_fn))
    js_reject_promise(js, promise, js_mkerr(js, "out of memory queuing Promise job"));

  return promise;
}

void Ant_Promise_ClearAwaitCoroutine(ant_t *js, ant_value_t promise, coroutine_t *coro) {
  if (vtype(promise) != kTypePromise || !coro) return;

  ant_promise_state_t *pd = js_promise_data(js, promise, false);
  if (!pd || promise_handler_count(pd) == 0) return;

  if (pd->has_inline_handler) {
    if (promise_handler_waiter(&pd->inline_handler) == coro) pd->inline_handler.await_coro = NULL;
    return;
  }

  if (!pd->handlers) return;
  promise_handler_t *h = NULL;
  
  while ((h = (promise_handler_t *)utarray_next(pd->handlers, h)))
    if (promise_handler_waiter(h) == coro) h->await_coro = NULL;
}

void Ant_Promise_RemoveWaiter(ant_t *js, ant_value_t promise, coroutine_t *coro) {
  if (!js || vtype(promise) != kTypePromise) return;

  ant_promise_state_t *pd = js_promise_data(js, promise, false);
  if (!pd || pd->state != 0) return;

  promise_handler_t *waiter = promise_find_waiter(pd, coro);
  if (!waiter) return;

  promise_handler_remove(pd, waiter);
  gc_promise_waiter_removed(js, js_obj_ptr(js_as_obj(promise)));
}

ant_value_t js_promise_tail_await(ant_t *js, ant_value_t value) {
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, value);
  
  bool primitive = !is_object_type(value) && vtype(value) != kTypeBuiltin;
  if (!primitive) {
    value = js_promise_assimilate_awaitable(js, value);
    if (is_err(value)) return value;
  }

  ant_value_t result = js_mkpromise(js);
  GC_ROOT_PIN(js, result);
  if (is_err(result)) return result;

  if (primitive) {
    bool queued = queue_promise_resolve_job(js, result, value);
    return queued ? result : js_mkerr(js, "out of memory queuing await");
  }

  ant_promise_state_t *pd = js_promise_data(js, value, false);
  bool pending = pd->state == 0;

  promise_handler_t h = {
    Ant_Value_Undefined, Ant_Value_Undefined,
    result, .async_context = js->async_context
  };

  bool queued =
    pending ? promise_handler_append(pd, &h) :
    pd->state == 1 ? queue_promise_resolve_job(js, result, pd->value) :
    queue_promise_reaction_job(js, Ant_Value_Undefined, result, pd->value, false);

  if (!queued) return js_mkerr(js, "out of memory queuing await");

  if (pending) {
    promise_context_barrier(js, value, h.async_context);
    gc_write_barrier(js, js_obj_ptr(js_as_obj(value)), result);
  }

  js_mark_promise_handled(js, value);
  return result;
}

js_await_result_t js_promise_await_coroutine(ant_t *js, ant_value_t promise, coroutine_t *coro, bool deferred) {
  js_await_result_t result = {
    .state = JS_AWAIT_PENDING,
    .value = Ant_Value_Undefined,
  };

  if (vtype(promise) != kTypePromise || !coro) return result;
  ant_promise_state_t *pd = js_promise_data(js, promise, false);
  
  if (!pd) {
    result.state = JS_AWAIT_ERROR;
    result.value = js_mkerr(js, "invalid promise state");
    return result;
  }

  bool pending = pd->state == 0;
  bool rejected = pd->state == 2;

  promise_handler_t h = {
    Ant_Value_Undefined, Ant_Value_Undefined,
    deferred ? PROMISE_AWAIT_DEFER : Ant_Value_Undefined, .await_coro = coro
  };

  bool queued = pending
    ? promise_handler_append(pd, &h) : deferred
    ? queue_await_defer_settle_job(coro, pd->value, rejected)
    : queue_await_settle_job(coro, pd->value, rejected);

  if (!queued) {
    result.state = JS_AWAIT_ERROR;
    result.value = Ant_Error_CreateOutOfMemory(js);
    return result;
  }

  coro->awaited_promise = promise;
  coro->await_registered = true;

  if (pending) {
    coroutine_hold(coro, CORO_HOLD_AWAIT);
    gc_watch_promise_waiter(js, js_obj_ptr(js_as_obj(promise)));
  }

  js_mark_promise_handled(js, promise);

  return result;
}

void Ant_Promise_SettleAllElement(
  ant_t *js, ant_value_t tracker, ant_value_t index, ant_value_t value, bool fulfilled
) {
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, tracker);
  GC_ROOT_PIN(js, value);
  
  ant_value_t result = js_get_slot(tracker, SLOT_DATA);
  if (!fulfilled) {
    js_reject_promise(js, result, value);
    return;
  }

  ant_value_t results = js_get_slot(tracker, SLOT_ENTRIES);
  js_arr_set_index(js, results, (ant_offset_t)Ant_Value_AsNumberUnchecked(index), value);
  
  int remaining = (int)Ant_Value_AsNumberUnchecked(js_get_slot(tracker, SLOT_MAP)) - 1;
  js_set_slot(tracker, SLOT_MAP, Ant_Value_FromNumber((double)remaining));
  if (remaining == 0) js_resolve_promise(js, result, mkval(kTypeArray, vdata(results)));
  
}

__attribute__((always_inline)) 
static inline void promise_run_reaction(
  ant_t *js, ant_value_t callback, ant_value_t next_promise, ant_value_t value, bool fulfilled
) {
  if (!is_callable(callback)) {
    if (fulfilled) js_resolve_promise(js, next_promise, value);
    else js_reject_promise(js, next_promise, value);
    return;
  }

  ant_value_t res = Ant_Value_Undefined;
  if (vtype(callback) == kTypeBuiltin) {
    res = sv_invoke_builtin(js, callback, Ant_Value_Undefined, callback, &value, 1, Ant_Value_Undefined);
  } else {
    ant_value_t call_args[] = { value };
    res = sv_vm_call(js->vm, js, callback, Ant_Value_Undefined, call_args, 1, NULL, Ant_Value_Undefined);
  }

  if (is_err(res)) {
    js_reject_promise(js, next_promise, res);
    return;
  }

  GC_ROOT_PIN(js, res);
  js_resolve_promise(js, next_promise, res);
}

void Ant_Promise_RunReaction(
  ant_t *js, ant_value_t callback, ant_value_t next_promise, ant_value_t value, bool fulfilled
) {
  GC_ROOT_SCOPE(root_mark, js);
  promise_run_reaction(js, callback, next_promise, value, fulfilled);
}

void js_process_promise_handlers(ant_t *js, ant_value_t promise) {
  ant_object_t *pobj = js_obj_ptr(promise);
  ant_promise_state_t *pd = js_promise_data(js, promise, false);
  if (!pd) return;
  
  int state = pd->state;
  ant_value_t val = pd->value;
  
  uint32_t len = promise_handler_count(pd);
  if (len == 0) return;

  bool inline_batch = len == 1;
  promise_handler_t inline_handler = { 0 };
  
  if (inline_batch) {
    inline_handler = pd->inline_handler;
    promise_handlers_clear(pd);
  }
  
  gc_root_pending_promise(js, pobj);

  for (uint32_t i = 0; i < len; i++) {
    promise_handler_t *h = inline_batch
      ? &inline_handler
      : promise_handler_at(pd, i);
    
    if (!h) continue;
    promise_handler_t handler = *h;
    
    if (!promise_handler_has_context(&handler)) {
      coroutine_t *await_coro = handler.await_coro;
      if (!await_coro) continue;
      h->await_coro = NULL;
      
      uint32_t siblings = len - i - 1;
      js->microtask_siblings += siblings;
      js->async_context = await_coro->async_context;
      
      if (handler.nextPromise == PROMISE_AWAIT_DEFER)
        Ant_Coroutine_DeferResume(js, await_coro, val, state != 1);
      else Ant_Coroutine_SettleAndResume(js, await_coro, val, state != 1);
      
      js->microtask_siblings -= siblings;
      continue;
    }
    
    js->async_context = handler.async_context;

    if (handler.nextPromise == PROMISE_ALL_ELEMENT) {
      Ant_Promise_SettleAllElement(js, handler.onFulfilled, handler.onRejected, val, state == 1);
      continue;
    }
    
    ant_value_t callback = state == 1 ? handler.onFulfilled : handler.onRejected;
    GC_ROOT_SCOPE(handler_root_mark, js);
    GC_ROOT_PIN(js, callback);
    GC_ROOT_PIN(js, handler.nextPromise);

    promise_run_reaction(js, callback, handler.nextPromise, val, state == 1);
  }

  if (!inline_batch) promise_handlers_clear(pd);
  gc_unroot_pending_promise(js, js_obj_ptr(promise));
}

void js_resolve_promise(ant_t *js, ant_value_t p, ant_value_t val) {
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, p);
  GC_ROOT_PIN(js, val);

  ant_promise_state_t *pd = js_promise_data(js, p, false);
  if (!pd || pd->state != 0) return;
  
  if (vtype(val) == kTypePromise && vdata(js_as_obj(val)) == vdata(js_as_obj(p))) {
    ant_value_t err = js_mkerr_typed(js, JS_ERR_TYPE, "Chaining cycle detected for promise #<Promise>");
    GC_ROOT_PIN(js, err);
    js_reject_promise(js, p, err);
    return;
  }

  if (is_object_type(val) || vtype(val) == kTypeBuiltin) {
    ant_value_t then_prop = js_get_thenable_then(js, val);
    GC_ROOT_PIN(js, then_prop);

    if (is_err(then_prop)) {
      js_reject_promise(js, p, then_prop);
      return;
    }

    if (is_callable(then_prop)) {
      if (!queue_promise_thenable_job(js, p, val, then_prop)) {
        ant_value_t err = js_mkerr(js, "out of memory queuing Promise job");
        GC_ROOT_PIN(js, err);
        js_reject_promise(js, p, err);
      }
      
      return;
    }
  }

  js_fulfill_promise(js, p, val);
}

void js_fulfill_promise(ant_t *js, ant_value_t p, ant_value_t val) {
  ant_promise_state_t *pd = js_promise_data(js, p, false);
  if (!pd || pd->state != 0) return;

  pd->state = 1;
  pd->value = val;
  
  gc_write_barrier(js, js_obj_ptr(js_as_obj(p)), val);
  if (promise_has_handlers(pd)) queue_promise_trigger(js, p);
}

void js_reject_promise(ant_t *js, ant_value_t p, ant_value_t val) {
  if (is_err(val)) {
    GC_ROOT_SCOPE(root_mark, js);
    GC_ROOT_PIN(js, p);
    val = Ant_Error_ConsumeMarker(js, val);
  }

  ant_promise_state_t *pd = js_promise_data(js, p, false);
  if (!pd || pd->state != 0) return;

  pd->state = 2;
  pd->value = val;
  gc_write_barrier(js, js_obj_ptr(js_as_obj(p)), val);
  pd->unhandled_reported = false;
  promise_track_rejection(js, p);
  if (__builtin_expect(js->async_context != Ant_Value_Undefined, 0)) promise_capture_rejection_context(js, p);

  if (promise_has_handlers(pd)) queue_promise_trigger(js, p);
}

static ant_value_t builtin_resolve_internal(ant_params_t) {
  if (js_get_slot(call_func, SLOT_SETTLED) == Ant_Value_True) return Ant_Value_Undefined;

  js_set_slot(call_func, SLOT_SETTLED, Ant_Value_True);
  ant_value_t p = js_get_slot(call_func, SLOT_DATA);
  js_resolve_promise(js, p, nargs > 0 ? args[0] : Ant_Value_Undefined);
  
  return Ant_Value_Undefined;
}

static ant_value_t builtin_reject_internal(ant_params_t) {
  ant_value_t resolve_fn = js_get_slot(call_func, SLOT_DATA);
  if (js_get_slot(resolve_fn, SLOT_SETTLED) == Ant_Value_True) return Ant_Value_Undefined;

  js_set_slot(resolve_fn, SLOT_SETTLED, Ant_Value_True);
  ant_value_t p = js_get_slot(resolve_fn, SLOT_DATA);
  js_reject_promise(js, p, nargs > 0 ? args[0] : Ant_Value_Undefined);
  
  return Ant_Value_Undefined;
}

static ant_value_t make_promise_resolving_functions(
  ant_t *js,
  ant_value_t promise,
  ant_value_t *resolve_out,
  ant_value_t *reject_out
) {
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, promise);

  *resolve_out = Ant_Value_Undefined;
  *reject_out = Ant_Value_Undefined;

  ant_value_t resolve_fn = js_make_data_cfunc(js, promise, builtin_resolve_internal);
  GC_ROOT_PIN(js, resolve_fn);
  if (is_err(resolve_fn)) return resolve_fn;
  js_set_slot(resolve_fn, SLOT_SETTLED, Ant_Value_False);

  ant_value_t reject_fn = js_make_data_cfunc(js, resolve_fn, builtin_reject_internal);
  GC_ROOT_PIN(js, reject_fn);
  if (is_err(reject_fn)) return reject_fn;

  *resolve_out = resolve_fn;
  *reject_out = reject_fn;
  
  return Ant_Value_Undefined;
}

void js_process_promise_thenable_job(
  ant_t *js, ant_value_t promise, ant_value_t thenable, ant_value_t then_fn
) {
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, promise);
  GC_ROOT_PIN(js, thenable);
  GC_ROOT_PIN(js, then_fn);

  if (
    vtype(thenable) == kTypePromise &&
    then_fn == js->sym.promise_then &&
    ant_protector_intact(js, ANT_PROTECTOR_PROMISE_SPECIES) &&
    js_get_slot(thenable, SLOT_PROTO) == js->sym.promise_proto
  ) {
    ant_promise_state_t *source = js_promise_data(js, thenable, false);
    bool pending = source->state == 0;
    
    promise_handler_t handler = {
      Ant_Value_Undefined, Ant_Value_Undefined,
      promise, .async_context = js->async_context
    };

    bool queued = pending
      ? promise_handler_append(source, &handler)
      : queue_promise_reaction_job(js, Ant_Value_Undefined, promise, source->value, source->state == 1);

    if (!queued) {
      ant_value_t err = js_mkerr(js, "out of memory adopting Promise");
      GC_ROOT_PIN(js, err);
      js_reject_promise(js, promise, err);
      return;
    }

    if (pending) {
      promise_context_barrier(js, thenable, handler.async_context);
      gc_write_barrier(js, js_obj_ptr(js_as_obj(thenable)), promise);
    }

    js_mark_promise_handled(js, thenable);
    return;
  }

  ant_value_t resolve_fn = Ant_Value_Undefined;
  ant_value_t reject_fn = Ant_Value_Undefined;
  
  ant_value_t pair_result = make_promise_resolving_functions(
    js, promise, 
    &resolve_fn, &reject_fn
  );
  
  GC_ROOT_PIN(js, pair_result);
  GC_ROOT_PIN(js, resolve_fn);
  GC_ROOT_PIN(js, reject_fn);
  
  if (is_err(pair_result)) {
    js_reject_promise(js, promise, pair_result);
    return;
  }

  ant_value_t then_args[] = { resolve_fn, reject_fn };
  ant_value_t result = sv_vm_call(
    js->vm, js, then_fn, thenable,
    then_args, 2, NULL, Ant_Value_Undefined
  );
  
  if (is_err(result) || Ant_Exception_Pending(js)) {
    ant_value_t reject_val = js_take_thrown(js, result);
    GC_ROOT_PIN(js, reject_val);
    ant_value_t reject_args[] = { reject_val };
    sv_vm_call(
      js->vm, js, reject_fn, Ant_Value_Undefined, 
      reject_args, 1, NULL, Ant_Value_Undefined
    );
  }

}

static ant_value_t builtin_promise_capability_executor(ant_params_t) {
  if (js_get_slot(call_func, SLOT_SETTLED) == Ant_Value_True)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Promise capability executor called twice");

  js_set_slot(call_func, SLOT_SETTLED, Ant_Value_True);
  js_set_slot_wb(js, call_func, SLOT_DATA, nargs > 0 ? args[0] : Ant_Value_Undefined);
  js_set_slot_wb(js, call_func, SLOT_AUX, nargs > 1 ? args[1] : Ant_Value_Undefined);
  
  return Ant_Value_Undefined;
}

static bool promise_is_unused_capability_executor(ant_value_t executor) {
  if (vtype(executor) != kTypeFunction || js_func_closure(executor)->func) return false;
  ant_value_t entry = js_get_slot(executor, SLOT_CFUNC);
  return
    vtype(entry) == kTypeBuiltin &&
    js_as_cfunc(entry) == builtin_promise_capability_executor &&
    js_get_slot(executor, SLOT_SETTLED) != Ant_Value_True;
}

static ant_value_t promise_new_instance(ant_t *js, ant_value_t new_target) {
  GC_ROOT_SCOPE(root_mark, js);
  ant_value_t p = js_mkpromise(js);
  
  if (is_err(p)) return p;
  GC_ROOT_PIN(js, p);

  ant_value_t p_obj = js_as_obj(p);
  ant_value_t instance_proto = js_instance_proto_from_new_target(js, js->sym.promise_proto, new_target);

  if (vtype(new_target) == kTypeFunction || vtype(new_target) == kTypeBuiltin) js_set_slot(p_obj, SLOT_CTOR, new_target);
  if (is_object_type(instance_proto)) js_set_proto_init(p_obj, instance_proto);

  return p;
}

static ant_value_t builtin_Promise(ant_params_t) {
  if (vtype(call_new_target) == kTypeUndefined) {
    return js_mkerr_typed(js, JS_ERR_TYPE, "Promise constructor cannot be invoked without 'new'");
  }
  
  if (nargs == 0 || !is_callable(args[0])) {
    const char *val_str = nargs == 0 ? "undefined" : js_str(js, args[0]);
    return js_mkerr_typed(js, JS_ERR_TYPE, "Promise resolver %s is not a function", val_str);
  }

  GC_ROOT_SCOPE(root_mark, js);
  ant_value_t executor = args[0];
  GC_ROOT_PIN(js, executor);

  ant_value_t p = promise_new_instance(js, call_new_target);
  if (is_err(p)) return p;
  GC_ROOT_PIN(js, p);

  if (promise_is_unused_capability_executor(executor)) {
    js_set_slot(executor, SLOT_SETTLED, Ant_Value_True);
    js_set_slot_wb(js, executor, SLOT_DATA, p);
    return p;
  }

  ant_value_t res_fn = Ant_Value_Undefined;
  ant_value_t rej_fn = Ant_Value_Undefined;
  ant_value_t pair_result = make_promise_resolving_functions(js, p, &res_fn, &rej_fn);
  
  GC_ROOT_PIN(js, pair_result);
  GC_ROOT_PIN(js, res_fn);
  GC_ROOT_PIN(js, rej_fn);
  
  if (is_err(pair_result)) return pair_result;

  ant_value_t exec_args[] = { res_fn, rej_fn };
  ant_value_t exec_result = sv_vm_call(js->vm, js, executor, Ant_Value_Undefined, exec_args, 2, NULL, Ant_Value_Undefined);
  
  if (js_terminating_error(js, exec_result)) return exec_result;
  
  if (is_err(exec_result) || Ant_Exception_Pending(js)) {
    ant_value_t reject_val = js_take_thrown(js, exec_result);
    ant_value_t reject_args[] = { reject_val };
    sv_vm_call(js->vm, js, rej_fn, Ant_Value_Undefined, reject_args, 1, NULL, Ant_Value_Undefined);
  }

  return p;
}

static inline bool is_same_heap_value(ant_value_t a, ant_value_t b) {
  return vtype(a) == vtype(b) && vdata(a) == vdata(b);
}

static bool promise_ctor_is_default(ant_t *js, ant_value_t ctor) {
  for (int depth = 0; depth < 8 && vtype(ctor) == kTypeFunction; depth++) {
    if (js_func_closure(ctor)->call_flags != (SV_CALL_IS_DEFAULT_CTOR | SV_CALL_HAS_SUPER)) return false;
    ctor = js_get_proto(js, ctor);
    if (is_same_heap_value(ctor, js->sym.promise_ctor)) return true;
  }
  return false;
}

static ant_value_t new_promise_capability_lazy(
  ant_t *js,
  ant_value_t ctor,
  ant_value_t *promise_out,
  ant_value_t *resolve_out,
  ant_value_t *reject_out
) {
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, ctor);

  *promise_out = Ant_Value_Undefined;
  *resolve_out = Ant_Value_Undefined;
  *reject_out = Ant_Value_Undefined;

  if (promise_ctor_is_default(js, ctor)) {
    *promise_out = promise_new_instance(js, ctor);
    return is_err(*promise_out) ? *promise_out : Ant_Value_Undefined;
  }

  ant_value_t executor = js_make_data_cfunc(
    js, Ant_Value_Undefined, 
    builtin_promise_capability_executor
  );
  
  GC_ROOT_PIN(js, executor);
  if (is_err(executor)) return executor;
  
  js_set_slot(executor, SLOT_AUX, Ant_Value_Undefined);
  js_set_slot(executor, SLOT_SETTLED, Ant_Value_False);

  
  ant_value_t ctor_args[] = { executor };
  ant_value_t promise = jit_helper_new(js->vm, js, ctor, ctor, ctor_args, 1);
  if (is_err(promise)) return promise;

  ant_value_t resolve = js_get_slot(executor, SLOT_DATA);
  ant_value_t reject = js_get_slot(executor, SLOT_AUX);

  if (vtype(resolve) == kTypePromise) {
    *promise_out = promise;
    if (is_same_heap_value(resolve, promise)) return Ant_Value_Undefined;
    GC_ROOT_PIN(js, promise);
    return make_promise_resolving_functions(js, resolve, resolve_out, reject_out);
  }
  
  if (!is_callable(resolve) || !is_callable(reject)) {
    ant_value_t err = js_mkerr_typed(
      js, JS_ERR_TYPE, 
      "Promise constructor did not provide callable resolve and reject functions"
    );
    return err;
  }

  *promise_out = promise;
  *resolve_out = resolve;
  *reject_out = reject;
  
  return Ant_Value_Undefined;
}

static ant_value_t new_promise_capability(
  ant_t *js, ant_value_t ctor,
  ant_value_t *promise_out, ant_value_t *resolve_out, ant_value_t *reject_out
) {
  ant_value_t status = new_promise_capability_lazy(js, ctor, promise_out, resolve_out, reject_out);
  if (is_err(status) || vtype(*resolve_out) != kTypeUndefined) return status;
  return make_promise_resolving_functions(js, *promise_out, resolve_out, reject_out);
}

static ant_value_t promise_call_one(
  ant_t *js, ant_value_t fn, ant_value_t this_val, ant_value_t value
) {
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, fn);
  GC_ROOT_PIN(js, this_val);
  GC_ROOT_PIN(js, value);

  ant_value_t args[] = { value };
  ant_value_t result = sv_vm_call(
    js->vm, js, fn, 
    this_val, args, 1, NULL, Ant_Value_Undefined
  );
  
  return result;
}

static ant_value_t promise_resolve_with_ctor(ant_t *js, ant_value_t ctor, ant_value_t val) {
  if (strict_eq_values(js, ctor, js->sym.promise_ctor)) return js_promise_assimilate_awaitable(js, val);
  if (!js_is_constructor(ctor)) return js_mkerr_typed(js, JS_ERR_TYPE, "Promise.resolve receiver is not a constructor");

  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, ctor);
  GC_ROOT_PIN(js, val);

  bool val_is_promise = vtype(val) == kTypePromise;
  ant_value_t val_ctor = val_is_promise
    ? promise_get_constructor(js, val)
    : Ant_Value_Undefined;
  
  if (is_err(val_ctor)) return val_ctor;
  
  if (val_is_promise && strict_eq_values(js, val_ctor, ctor)) return val;

  ant_value_t promise = Ant_Value_Undefined;
  ant_value_t resolve = Ant_Value_Undefined;
  ant_value_t reject = Ant_Value_Undefined;

  ant_value_t capability_result = new_promise_capability_lazy(
    js, ctor, &promise,
    &resolve, &reject
  );

  if (is_err(capability_result)) return capability_result;
  
  GC_ROOT_PIN(js, promise);
  GC_ROOT_PIN(js, resolve);

  if (vtype(resolve) == kTypeUndefined) {
    js_resolve_promise(js, promise, val);
    return promise;
  }

  ant_value_t resolve_args[] = { val };
  ant_value_t resolve_result = sv_vm_call(
    js->vm, js, resolve, Ant_Value_Undefined, 
    resolve_args, 1, NULL, Ant_Value_Undefined
  );
  
  if (is_err(resolve_result)) return resolve_result;

  return promise;
}

static ant_value_t builtin_Promise_resolve(ant_params_t) {
  ant_value_t val = nargs > 0 ? args[0] : Ant_Value_Undefined;
  return promise_resolve_with_ctor(js, call_this, val);
}

ant_value_t js_promise_reject_with_ctor(
  ant_t *js, ant_value_t ctor, ant_value_t val
) {
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, ctor);
  GC_ROOT_PIN(js, val);

  ant_value_t promise = Ant_Value_Undefined;
  ant_value_t resolve = Ant_Value_Undefined;
  ant_value_t reject = Ant_Value_Undefined;
  
  ant_value_t capability_result = new_promise_capability_lazy(
    js, ctor, &promise, 
    &resolve, &reject
  );
  
  if (is_err(capability_result)) return capability_result;

  GC_ROOT_PIN(js, promise);
  GC_ROOT_PIN(js, reject);

  if (vtype(reject) == kTypeUndefined) {
    js_reject_promise(js, promise, val);
    return promise;
  }

  ant_value_t reject_result = promise_call_one(
    js, reject, Ant_Value_Undefined, val
  );

  return is_err(reject_result) ? reject_result : promise;
}

static ant_value_t builtin_Promise_reject(ant_params_t) {
  ant_value_t val = nargs > 0 ? args[0] : Ant_Value_Undefined;
  return js_promise_reject_with_ctor(js, call_this, val);
}

static ant_value_t promise_then_species_ctor(ant_t *js, ant_value_t p_obj, ant_value_t *out) {
  *out = js->sym.promise_ctor;
  
  if (
    ant_protector_intact(js, ANT_PROTECTOR_PROMISE_SPECIES) && 
    js_get_slot(p_obj, SLOT_PROTO) == js->sym.promise_proto
  ) return Ant_Value_Undefined;

  GC_ROOT_SAVE(root_mark, js);
  ant_value_t ctor = promise_get_constructor(js, p_obj);
  
  GC_ROOT_PIN(js, ctor);
  if (is_err(ctor)) {
    GC_ROOT_RESTORE(js, root_mark);
    return ctor;
  }
  
  bool callable = vtype(ctor) == kTypeBuiltin;
  ant_value_t species = vtype(ctor) == kTypeUndefined ? ctor
    : !callable && !is_object_type(ctor) ? js_mkerr_typed(js, JS_ERR_TYPE, "The .constructor property of a promise is not an object")
    : get_ctor_species_value(js, ctor);
  
  GC_ROOT_RESTORE(js, root_mark);
  if (is_err(species)) return species;

  if (vtype(species) == kTypeNull || vtype(species) == kTypeUndefined) return Ant_Value_Undefined;
  if (!js_is_constructor(species)) return js_mkerr_typed(js, JS_ERR_TYPE, "Promise species is not a constructor");
  *out = species;

  return Ant_Value_Undefined;
}

static ant_value_t promise_perform_then(
  ant_t *js, ant_value_t call_this, ant_value_t nextP, ant_value_t onFulfilled, ant_value_t onRejected
) {
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, nextP);
  
  GC_ROOT_PIN(js, onFulfilled);
  GC_ROOT_PIN(js, onRejected);

  ant_promise_state_t *next_pd = js_promise_data(js, nextP, false);
  if (next_pd) next_pd->trigger_parent = call_this;

  ant_promise_state_t *pd = js_promise_data(js, call_this, false);
  if (!pd) return nextP;

  if (pd->state != 0) {
    bool fulfilled = pd->state == 1;
    if (!queue_promise_reaction_job(js, fulfilled ? onFulfilled : onRejected, nextP, pd->value, fulfilled)) return Ant_Error_CreateOutOfMemory(js);
  } else {
    promise_handler_t h = { onFulfilled, onRejected, nextP, .async_context = js->async_context };
    if (!promise_handler_append(pd, &h)) return Ant_Error_CreateOutOfMemory(js);

    promise_context_barrier(js, call_this, h.async_context);
    gc_write_barrier(js, js_obj_ptr(js_as_obj(call_this)), nextP);
    gc_write_barrier(js, js_obj_ptr(js_as_obj(call_this)), onFulfilled);
    gc_write_barrier(js, js_obj_ptr(js_as_obj(call_this)), onRejected);
  }

  js_mark_promise_handled(js, call_this);
  return nextP;
}

static ant_value_t promise_capability_settle(ant_t *js, ant_value_t reaction, ant_value_t value, bool rejected) {
  GC_ROOT_SCOPE(root_mark, js);
  ant_value_t handler = js_get_slot(reaction, SLOT_DATA);
  if (is_callable(handler)) {
    value = promise_call_one(js, handler, Ant_Value_Undefined, value);
    rejected = is_err(value);
    if (rejected) value = js_take_thrown(js, value);
  }
  ant_value_t settled = promise_call_one(js, js_get_slot(reaction, rejected ? SLOT_CTOR : SLOT_AUX), Ant_Value_Undefined, value);
  return is_err(settled) ? settled : Ant_Value_Undefined;
}

static ant_value_t promise_capability_fulfilled(ant_params_t) {
  return promise_capability_settle(js, call_func, nargs > 0 ? args[0] : Ant_Value_Undefined, false);
}

static ant_value_t promise_capability_rejected(ant_params_t) {
  return promise_capability_settle(js, call_func, nargs > 0 ? args[0] : Ant_Value_Undefined, true);
}

static ant_value_t promise_then_with_ctor(
  ant_t *js, ant_value_t call_this, ant_value_t ctor, ant_value_t on_fulfilled, ant_value_t on_rejected
) {
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, on_fulfilled);
  GC_ROOT_PIN(js, on_rejected);

  ant_value_t promise, resolve, reject;
  ant_value_t status = new_promise_capability_lazy(js, ctor, &promise, &resolve, &reject);
  if (is_err(status)) return status;
  if (vtype(resolve) == kTypeUndefined) return promise_perform_then(js, call_this, promise, on_fulfilled, on_rejected);
  
  GC_ROOT_PIN(js, promise);
  GC_ROOT_PIN(js, resolve);
  GC_ROOT_PIN(js, reject);

  ant_value_t reactions[2] = { on_fulfilled, on_rejected };
  static const ant_cfunc_t entries[2] = { promise_capability_fulfilled, promise_capability_rejected };
  for (int i = 0; i < 2; i++) {
    reactions[i] = js_make_data_cfunc(js, reactions[i], entries[i]);
    if (is_err(reactions[i])) return reactions[i];
    js_set_slot_wb(js, reactions[i], SLOT_AUX, resolve);
    js_set_slot_wb(js, reactions[i], SLOT_CTOR, reject);
    if (i == 0) on_fulfilled = reactions[0];
  }

  ant_value_t reacted = promise_perform_then(js, call_this, js_mkpromise(js), reactions[0], reactions[1]);
  return is_err(reacted) ? reacted : promise;
}

static ant_value_t builtin_promise_then(ant_params_t) {
  if (vtype(call_this) != kTypePromise) return js_mkerr(js, "not a promise");

  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, call_this);

  ant_value_t species_ctor = js->sym.promise_ctor;
  GC_ROOT_PIN(js, species_ctor);

  ant_value_t species_err = promise_then_species_ctor(js, js_as_obj(call_this), &species_ctor);
  if (is_err(species_err)) return species_err;

  ant_value_t on_fulfilled = nargs > 0 ? args[0] : Ant_Value_Undefined;
  ant_value_t on_rejected = nargs > 1 ? args[1] : Ant_Value_Undefined;
  
  return is_same_heap_value(species_ctor, js->sym.promise_ctor)
    ? promise_perform_then(js, call_this, js_mkpromise(js), on_fulfilled, on_rejected)
    : promise_then_with_ctor(js, call_this, species_ctor, on_fulfilled, on_rejected);
}

ant_value_t js_promise_react(ant_t *js, ant_value_t promise, ant_value_t on_fulfilled, ant_value_t on_rejected) {
  if (vtype(promise) != kTypePromise) return js_mkerr_typed(js, JS_ERR_TYPE, "not a promise");
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, promise);
  return promise_perform_then(js, promise, js_mkpromise(js), on_fulfilled, on_rejected);
}

ant_value_t js_promise_then(ant_t *js, ant_value_t promise, ant_value_t on_fulfilled, ant_value_t on_rejected) {
  ant_value_t args_then[2] = { on_fulfilled, on_rejected };
  return sv_call_native_this(js, builtin_promise_then, promise, args_then, 2);
}

static ant_value_t builtin_promise_catch(ant_params_t) {
  ant_value_t args_then[] = { Ant_Value_Undefined, nargs > 0 ? args[0] : Ant_Value_Undefined };
  return builtin_promise_then(js, args_then, 2, Ant_Value_Undefined, call_this, call_func);
}

static ant_value_t finally_value_thunk(ant_params_t) {
  return js_get_slot(call_func, SLOT_DATA);
}

static ant_value_t finally_thrower(ant_params_t) {
  return js_throw(js, js_get_slot(call_func, SLOT_DATA));
}

static ant_value_t finally_chain_result(
  ant_t *js, ant_value_t result, ant_value_t completion, bool rejected
) {
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, result);
  GC_ROOT_PIN(js, completion);

  ant_value_t promise = js_promise_assimilate_awaitable(js, result);
  GC_ROOT_PIN(js, promise);
  if (is_err(promise)) return promise;

  ant_value_t then_fn = js_get_thenable_then(js, promise);
  GC_ROOT_PIN(js, then_fn);
  if (is_err(then_fn)) return then_fn;
  if (!is_callable(then_fn)) {
    ant_value_t err = js_mkerr_typed(js, JS_ERR_TYPE, "Promise then is not callable");
    return err;
  }

  ant_value_t on_fulfilled = js_make_data_cfunc(
    js, completion,
    rejected ? finally_thrower : finally_value_thunk
  );
  
  GC_ROOT_PIN(js, on_fulfilled);
  if (is_err(on_fulfilled)) return on_fulfilled;

  return promise_call_one(js, then_fn, promise, on_fulfilled);
}

static ant_value_t finally_fulfilled_wrapper(ant_params_t) {
  GC_ROOT_SCOPE(root_mark, js);
  ant_value_t callback = js_get_slot(call_func, SLOT_DATA);
  ant_value_t value = nargs > 0 ? args[0] : Ant_Value_Undefined;
  GC_ROOT_PIN(js, callback);
  GC_ROOT_PIN(js, value);

  ant_value_t result = Ant_Value_Undefined;
  if (is_callable(callback)) {
    result = sv_vm_call(js->vm, js, callback, Ant_Value_Undefined, NULL, 0, NULL, Ant_Value_Undefined);
    if (is_err(result)) return result;
  }
  GC_ROOT_PIN(js, result);

  ant_value_t chained = finally_chain_result(js, result, value, false);
  return chained;
}

static ant_value_t finally_rejected_wrapper(ant_params_t) {
  GC_ROOT_SCOPE(root_mark, js);
  
  ant_value_t callback = js_get_slot(call_func, SLOT_DATA);
  ant_value_t reason = nargs > 0 ? args[0] : Ant_Value_Undefined;
  
  GC_ROOT_PIN(js, callback);
  GC_ROOT_PIN(js, reason);

  ant_value_t result = Ant_Value_Undefined;
  if (is_callable(callback)) {
    result = sv_vm_call(js->vm, js, callback, Ant_Value_Undefined, NULL, 0, NULL, Ant_Value_Undefined);
    if (is_err(result)) return result;
  }
  GC_ROOT_PIN(js, result);

  ant_value_t chained = finally_chain_result(js, result, reason, true);
  return chained;
}

static ant_value_t builtin_promise_finally(ant_params_t) {
  GC_ROOT_SCOPE(root_mark, js);
  ant_value_t callback = nargs > 0 ? args[0] : Ant_Value_Undefined;
  GC_ROOT_PIN(js, callback);

  ant_value_t fulfilled_fn = js_make_data_cfunc(js, callback, finally_fulfilled_wrapper);
  GC_ROOT_PIN(js, fulfilled_fn);
  if (is_err(fulfilled_fn)) return fulfilled_fn;

  ant_value_t rejected_fn = js_make_data_cfunc(js, callback, finally_rejected_wrapper);
  GC_ROOT_PIN(js, rejected_fn);
  if (is_err(rejected_fn)) return rejected_fn;

  ant_value_t args_then[] = { fulfilled_fn, rejected_fn };
  ant_value_t ret = builtin_promise_then(js, args_then, 2, Ant_Value_Undefined, call_this, call_func);
  
  return ret;
}

static ant_value_t builtin_Promise_try(ant_params_t) {
  if (nargs == 0) return builtin_Promise_resolve(js, args, 0, Ant_Value_Undefined, call_this, call_func);
  
  ant_value_t fn = args[0];
  ant_value_t *call_args = nargs > 1 ? &args[1] : NULL;
  int call_nargs = nargs > 1 ? nargs - 1 : 0;
  ant_value_t res = sv_vm_call(js->vm, js, fn, Ant_Value_Undefined, call_args, call_nargs, NULL, Ant_Value_Undefined);
  
  if (is_err(res)) {
    ant_value_t reject_val = js_take_thrown(js, res);
    ant_value_t rej_args[] = { reject_val };
    return builtin_Promise_reject(js, rej_args, 1, Ant_Value_Undefined, call_this, call_func);
  }
  
  ant_value_t res_args[] = { res };
  return builtin_Promise_resolve(js, res_args, 1, Ant_Value_Undefined, call_this, call_func);
}

static ant_value_t builtin_Promise_withResolvers(ant_params_t) {
  GC_ROOT_SCOPE(root_mark, js);
  
  bool plain = strict_eq_values(js, call_this, js->sym.promise_ctor);
  if (!plain && !js_is_constructor(call_this))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Promise.withResolvers receiver is not a constructor");

  ant_value_t p = plain ? js_mkpromise(js) : Ant_Value_Undefined;
  ant_value_t res_fn = Ant_Value_Undefined;
  ant_value_t rej_fn = Ant_Value_Undefined;
  
  ant_value_t status = plain
    ? make_promise_resolving_functions(js, p, &res_fn, &rej_fn)
    : new_promise_capability(js, call_this, &p, &res_fn, &rej_fn);

  if (is_err(status)) return status;
  GC_ROOT_PIN(js, p);
  GC_ROOT_PIN(js, res_fn);
  GC_ROOT_PIN(js, rej_fn);

  ant_value_t result = Ant_Object_Create(js);
  GC_ROOT_PIN(js, result);
  
  mkprop_define_data(js, result, "promise", 7, p);
  mkprop_define_data(js, result, "resolve", 7, res_fn);
  mkprop_define_data(js, result, "reject", 6, rej_fn);

  return result;
}

static ant_value_t promise_get_resolve(ant_t *js, ant_value_t ctor) {
  ant_value_t resolve = js_getprop_fallback(js, ctor, "resolve");
  if (is_err(resolve) || is_callable(resolve)) return resolve;
  return js_mkerr_typed(js, JS_ERR_TYPE, "Promise resolve is not callable");
}

static ant_value_t promise_reject_abrupt(
  ant_t *js,
  ant_value_t promise,
  ant_value_t reject,
  ant_value_t abrupt
) {
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, promise);
  GC_ROOT_PIN(js, reject);

  ant_value_t reason = js_take_thrown(js, abrupt);
  GC_ROOT_PIN(js, reason);
  ant_value_t reject_result = promise_call_one(
    js, reject, Ant_Value_Undefined, reason
  );
  return is_err(reject_result) ? reject_result : promise;
}

static ant_value_t builtin_Promise_all_resolve_handler(ant_params_t) {
  if (js_get_slot(call_func, SLOT_SETTLED) == Ant_Value_True) return Ant_Value_Undefined;
  js_set_slot(call_func, SLOT_SETTLED, Ant_Value_True);

  ant_value_t tracker = js_get_slot(call_func, SLOT_DATA);
  ant_value_t index_val = js_get_slot(call_func, SLOT_AUX);
  
  int index = (int)Ant_Value_AsNumberUnchecked(index_val);
  ant_value_t value = nargs > 0 ? args[0] : Ant_Value_Undefined;
  
  ant_value_t results = js_get_slot(tracker, SLOT_ENTRIES);
  js_arr_set_index(js, results, (ant_offset_t)index, value);
  
  ant_value_t remaining_val = js_get_slot(tracker, SLOT_MAP);
  int remaining = (int)Ant_Value_AsNumberUnchecked(remaining_val) - 1;
  js_set_slot(tracker, SLOT_MAP, Ant_Value_FromNumber((double)remaining));
  
  if (remaining == 0) {
    return promise_call_one(
      js,
      js_get_slot(tracker, SLOT_DATA),
      Ant_Value_Undefined,
      mkval(kTypeArray, vdata(results))
    );
  }
  
  return Ant_Value_Undefined;
}

static ant_value_t builtin_Promise_all_reject_handler(ant_params_t) {
  ant_value_t resolve_fn = js_get_slot(call_func, SLOT_DATA);
  if (js_get_slot(resolve_fn, SLOT_SETTLED) == Ant_Value_True) return Ant_Value_Undefined;
  js_set_slot(resolve_fn, SLOT_SETTLED, Ant_Value_True);

  ant_value_t tracker = js_get_slot(resolve_fn, SLOT_DATA);
  ant_value_t reason = nargs > 0 ? args[0] : Ant_Value_Undefined;
  return promise_call_one(
    js, js_get_slot(tracker, SLOT_AUX), Ant_Value_Undefined, reason
  );
}

static ant_value_t promise_all_settled_make_result(ant_t *js, bool fulfilled, ant_value_t value) {
  ant_value_t result = mkobj(js, 0);
  if (is_err(result)) return result;
  
  js_setprop(
    js, result,
    js_mkstr(js, "status", 6),
    js_mkstr(js, fulfilled ? "fulfilled" : "rejected", fulfilled ? 9 : 8)
  );
  
  js_setprop(
    js, result,
    js_mkstr(js, fulfilled ? "value" : "reason", fulfilled ? 5 : 6), value
  );
  
  return result;
}

static ant_value_t promise_all_settled_store_result(
  ant_t *js,
  ant_value_t tracker,
  int index,
  bool fulfilled,
  ant_value_t value
) {
  ant_value_t results = js_get_slot(tracker, SLOT_ENTRIES);
  ant_value_t result = promise_all_settled_make_result(js, fulfilled, value);
  ant_value_t remaining_val = 0;
  int remaining = 0;

  if (is_err(result)) return result;
  js_arr_set_index(js, results, (ant_offset_t)index, result);

  remaining_val = js_get_slot(tracker, SLOT_MAP);
  remaining = (int)Ant_Value_AsNumberUnchecked(remaining_val) - 1;
  js_set_slot(tracker, SLOT_MAP, Ant_Value_FromNumber((double)remaining));

  if (remaining == 0) {
    return promise_call_one(
      js,
      js_get_slot(tracker, SLOT_DATA),
      Ant_Value_Undefined,
      mkval(kTypeArray, vdata(results))
    );
  }

  return Ant_Value_Undefined;
}

static ant_value_t builtin_Promise_allSettled_resolve_handler(ant_params_t) {
  if (js_get_slot(call_func, SLOT_SETTLED) == Ant_Value_True) return Ant_Value_Undefined;
  js_set_slot(call_func, SLOT_SETTLED, Ant_Value_True);

  ant_value_t tracker = js_get_slot(call_func, SLOT_DATA);
  ant_value_t index_val = js_get_slot(call_func, SLOT_AUX);
  int index = (int)Ant_Value_AsNumberUnchecked(index_val);
  ant_value_t value = nargs > 0 ? args[0] : Ant_Value_Undefined;

  return promise_all_settled_store_result(js, tracker, index, true, value);
}

static ant_value_t builtin_Promise_allSettled_reject_handler(ant_params_t) {
  ant_value_t resolve_fn = js_get_slot(call_func, SLOT_DATA);
  if (js_get_slot(resolve_fn, SLOT_SETTLED) == Ant_Value_True) return Ant_Value_Undefined;
  js_set_slot(resolve_fn, SLOT_SETTLED, Ant_Value_True);

  ant_value_t tracker = js_get_slot(resolve_fn, SLOT_DATA);
  ant_value_t index_val = js_get_slot(resolve_fn, SLOT_AUX);
  int index = (int)Ant_Value_AsNumberUnchecked(index_val);
  ant_value_t reason = nargs > 0 ? args[0] : Ant_Value_Undefined;

  return promise_all_settled_store_result(js, tracker, index, false, reason);
}

typedef struct {
  ant_value_t tracker;
  ant_value_t ctor;
  ant_value_t promise_resolve;
  int index;
} promise_all_iter_ctx_t;

static ant_value_t promise_invoke_then(
  ant_t *js,
  ant_value_t promise,
  ant_value_t on_fulfilled,
  ant_value_t on_rejected
) {
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, promise);
  GC_ROOT_PIN(js, on_fulfilled);
  GC_ROOT_PIN(js, on_rejected);

  ant_value_t then = js_get_thenable_then(js, promise);
  GC_ROOT_PIN(js, then);
  if (is_err(then)) return then;
  if (!is_callable(then)) {
    ant_value_t err = js_mkerr_typed(js, JS_ERR_TYPE, "Promise then is not callable");
    return err;
  }

  ant_value_t then_args[] = { on_fulfilled, on_rejected };
  ant_value_t result = sv_vm_call(
    js->vm, js, then, promise, 
    then_args, 2, NULL, Ant_Value_Undefined
  );
  
  return result;
}

static iter_action_t promise_all_iter_cb(ant_t *js, ant_value_t value, void *ctx, ant_value_t *out) {
  GC_ROOT_SCOPE(root_mark, js);
  promise_all_iter_ctx_t *pctx = (promise_all_iter_ctx_t *)ctx;
  ant_value_t item = promise_call_one(
    js, pctx->promise_resolve, pctx->ctor, value
  );
  GC_ROOT_PIN(js, item);
  if (is_err(item)) {
    *out = item;
    return ITER_ERROR;
  }

  ant_value_t resolve_obj = mkobj(js, 0);
  if (is_err(resolve_obj)) {
    *out = resolve_obj;
    return ITER_ERROR;
  }
  GC_ROOT_PIN(js, resolve_obj);
  js_obj_extra_reserve(js_obj_ptr(resolve_obj), 4);
  js_set_slot(resolve_obj, SLOT_CFUNC, Ant_Function_Create(builtin_Promise_all_resolve_handler));
  js_set_slot(resolve_obj, SLOT_DATA, pctx->tracker);
  js_set_slot(resolve_obj, SLOT_AUX, Ant_Value_FromNumber((double)pctx->index));
  
  ant_value_t resolve_fn = js_obj_to_func(js, resolve_obj);
  GC_ROOT_PIN(js, resolve_fn);
  js_set_slot(resolve_fn, SLOT_SETTLED, Ant_Value_False);

  ant_value_t reject_obj = mkobj(js, 0);
  if (is_err(reject_obj)) {
    *out = reject_obj;
    return ITER_ERROR;
  }
  
  GC_ROOT_PIN(js, reject_obj);
  js_obj_extra_reserve(js_obj_ptr(reject_obj), 2);
  js_set_slot(reject_obj, SLOT_CFUNC, Ant_Function_Create(builtin_Promise_all_reject_handler));
  js_set_slot(reject_obj, SLOT_DATA, resolve_fn);
  ant_value_t reject_fn = js_obj_to_func(js, reject_obj);
  GC_ROOT_PIN(js, reject_fn);

  int remaining = (int)Ant_Value_AsNumberUnchecked(js_get_slot(pctx->tracker, SLOT_MAP)) + 1;
  js_set_slot(pctx->tracker, SLOT_MAP, Ant_Value_FromNumber((double)remaining));

  ant_value_t then_result = promise_invoke_then(js, item, resolve_fn, reject_fn);
  if (is_err(then_result)) {
    *out = then_result;
    return ITER_ERROR;
  }

  pctx->index++;
  return ITER_CONTINUE;
}

static iter_action_t promise_all_settled_iter_cb(ant_t *js, ant_value_t value, void *ctx, ant_value_t *out) {
  GC_ROOT_SCOPE(root_mark, js);
  promise_all_iter_ctx_t *pctx = (promise_all_iter_ctx_t *)ctx;
  
  ant_value_t item = promise_call_one(
    js, pctx->promise_resolve, 
    pctx->ctor, value
  );
  
  GC_ROOT_PIN(js, item);
  if (is_err(item)) {
    *out = item;
    return ITER_ERROR;
  }

  ant_value_t resolve_obj = mkobj(js, 0);
  if (is_err(resolve_obj)) {
    *out = resolve_obj;
    return ITER_ERROR;
  }
  
  GC_ROOT_PIN(js, resolve_obj);
  js_obj_extra_reserve(js_obj_ptr(resolve_obj), 4);
  
  js_set_slot(resolve_obj, SLOT_CFUNC, Ant_Function_Create(builtin_Promise_allSettled_resolve_handler));
  js_set_slot(resolve_obj, SLOT_DATA, pctx->tracker);
  js_set_slot(resolve_obj, SLOT_AUX, Ant_Value_FromNumber((double)pctx->index));
  
  ant_value_t resolve_fn = js_obj_to_func(js, resolve_obj);
  GC_ROOT_PIN(js, resolve_fn);
  js_set_slot(resolve_fn, SLOT_SETTLED, Ant_Value_False);

  ant_value_t reject_obj = mkobj(js, 0);
  if (is_err(reject_obj)) {
    *out = reject_obj;
    return ITER_ERROR;
  }
  
  GC_ROOT_PIN(js, reject_obj);
  js_obj_extra_reserve(js_obj_ptr(reject_obj), 2);
  
  js_set_slot(reject_obj, SLOT_CFUNC, Ant_Function_Create(builtin_Promise_allSettled_reject_handler));
  js_set_slot(reject_obj, SLOT_DATA, resolve_fn);
  ant_value_t reject_fn = js_obj_to_func(js, reject_obj);
  GC_ROOT_PIN(js, reject_fn);

  int remaining = (int)Ant_Value_AsNumberUnchecked(js_get_slot(pctx->tracker, SLOT_MAP)) + 1;
  js_set_slot(pctx->tracker, SLOT_MAP, Ant_Value_FromNumber((double)remaining));

  ant_value_t then_result = promise_invoke_then(js, item, resolve_fn, reject_fn);
  if (is_err(then_result)) {
    *out = then_result;
    return ITER_ERROR;
  }

  pctx->index++;
  return ITER_CONTINUE;
}

static bool promise_all_fast_eligible(ant_t *js, ant_value_t ctor, ant_value_t iterable) {
  if (ctor != js->sym.promise_ctor) return false;
  
  if (!ant_protector_intact(js,
    ANT_PROTECTOR_PROMISE_CONSTRUCTOR | ANT_PROTECTOR_PROMISE_RESOLVE_LOOKUP |
    ANT_PROTECTOR_PROMISE_SPECIES | ANT_PROTECTOR_PROMISE_THEN
  )) return false;

  if (vtype(iterable) != kTypeArray || !js_array_iteration_default(js, iterable)) return false;

  ant_object_t *arr = js_dense_array_obj(iterable);
  if (!arr) return false;

  for (ant_offset_t i = 0; i < arr->u.array.len; i++) {
    ant_value_t v = arr->u.array.data[i];
    if (is_empty_slot(v)) return false;
    
    if (vtype(v) == kTypePromise) {
      if (js_get_slot(v, SLOT_PROTO) != js->sym.promise_proto) return false;
      continue;
    }
    
    if (is_object_type(v) || vtype(v) == kTypeBuiltin) return false;
  }
  
  return true;
}

static ant_value_t promise_all_fast(ant_t *js, ant_value_t iterable) {
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, iterable);
  
  ant_object_t *arr = js_dense_array_obj(iterable);
  uint32_t len = (uint32_t)arr->u.array.len;

  ant_value_t result = js_mkpromise(js);
  GC_ROOT_PIN(js, result);
  
  ant_value_t results = js_mkarr_dense_literal(js, arr->u.array.data, len);
  GC_ROOT_PIN(js, results);
  
  ant_value_t tracker = mkobj(js, 0);
  GC_ROOT_PIN(js, tracker);
  
  if (is_err(result) || is_err(results) || is_err(tracker)) {
    return is_err(result) ? result : is_err(results) ? results : tracker;
  }

  js_obj_extra_reserve(js_obj_ptr(tracker), 3);
  js_set_slot_wb(js, tracker, SLOT_DATA, result);
  js_set_slot_wb(js, tracker, SLOT_ENTRIES, results);
  js_set_slot(tracker, SLOT_MAP, Ant_Value_FromNumber((double)len));

  if (len == 0) {
    js_resolve_promise(js, result, mkval(kTypeArray, vdata(results)));
    return result;
  }

  ant_value_t context = js->async_context;
  for (uint32_t i = 0; i < len; i++) {
    ant_value_t item = js_dense_array_obj(iterable)->u.array.data[i];
    GC_ROOT_SCOPE(item_mark, js);
    
    if (vtype(item) != kTypePromise) {
      GC_ROOT_PIN(js, item);
      ant_value_t wrapped = js_mkpromise(js);
      if (is_err(wrapped)) return wrapped;
      js_resolve_promise(js, wrapped, item);
      item = wrapped;
    }

    ant_promise_state_t *pd = js_promise_data(js, item, false);
    if (!pd) return Ant_Error_CreateOutOfMemory(js);

    ant_value_t index = Ant_Value_FromNumber((double)i);
    if (pd->state != 0) {
      if (!queue_promise_all_element_job(js, tracker, index, pd->value, pd->state == 1)) return Ant_Error_CreateOutOfMemory(js);
    } else {
      promise_handler_t handler = { tracker, index, PROMISE_ALL_ELEMENT, .async_context = context };
      if (!promise_handler_append(pd, &handler)) return Ant_Error_CreateOutOfMemory(js);
      promise_context_barrier(js, item, handler.async_context);
      gc_write_barrier(js, js_obj_ptr(js_as_obj(item)), tracker);
    }

    js_mark_promise_handled(js, item);
  }

  return result;
}

static ant_value_t builtin_Promise_all(ant_params_t) {
  if (nargs > 0 && promise_all_fast_eligible(js, call_this, args[0]))
    return promise_all_fast(js, args[0]);

  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, call_this);

  ant_value_t result_promise = Ant_Value_Undefined;
  ant_value_t result_resolve = Ant_Value_Undefined;
  ant_value_t result_reject = Ant_Value_Undefined;
  
  ant_value_t capability_result = new_promise_capability(
    js, call_this, &result_promise, 
    &result_resolve, &result_reject
  );
  
  GC_ROOT_PIN(js, result_promise);
  GC_ROOT_PIN(js, result_resolve);
  GC_ROOT_PIN(js, result_reject);
  if (is_err(capability_result)) return capability_result;

  ant_value_t promise_resolve = promise_get_resolve(js, call_this);
  GC_ROOT_PIN(js, promise_resolve);
  if (is_err(promise_resolve)) {
    ant_value_t result = promise_reject_abrupt(
      js, result_promise, result_reject, promise_resolve
    );
    return result;
  }

  ant_value_t iterable = nargs > 0 ? args[0] : Ant_Value_Undefined;
  GC_ROOT_PIN(js, iterable);

  ant_value_t tracker = mkobj(js, 0);
  GC_ROOT_PIN(js, tracker);
  ant_value_t results = Ant_Array_Create(js);
  GC_ROOT_PIN(js, results);

  js_set_slot_wb(js, tracker, SLOT_DATA, result_resolve);
  js_set_slot_wb(js, tracker, SLOT_AUX, result_reject);
  js_set_slot_wb(js, tracker, SLOT_ENTRIES, results);
  js_set_slot(tracker, SLOT_MAP, Ant_Value_FromNumber(1.0));

  promise_all_iter_ctx_t ctx = {
    .tracker = tracker,
    .ctor = call_this,
    .promise_resolve = promise_resolve,
    .index = 0
  };
  ant_value_t iter_result = js_iter_foreach(js, iterable, promise_all_iter_cb, &ctx);

  if (is_err(iter_result)) {
    ant_value_t result = promise_reject_abrupt(
      js, result_promise, 
      result_reject, iter_result
    );
    return result;
  }

  int len = ctx.index;
  js_arr_set_dense_length(js, results, (ant_offset_t)len);

  int remaining = (int)Ant_Value_AsNumberUnchecked(js_get_slot(tracker, SLOT_MAP)) - 1;
  js_set_slot(tracker, SLOT_MAP, Ant_Value_FromNumber((double)remaining));
  if (remaining == 0) {
    ant_value_t resolve_result = promise_call_one(
      js, result_resolve, Ant_Value_Undefined, 
      mkval(kTypeArray, vdata(results))
    );
    if (is_err(resolve_result)) {
      ant_value_t result = promise_reject_abrupt(
        js, result_promise, 
        result_reject, resolve_result
      );
      return result;
    }
  }
  return result_promise;
}

static ant_value_t builtin_Promise_allSettled(ant_params_t) {
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, call_this);

  ant_value_t result_promise = Ant_Value_Undefined;
  ant_value_t result_resolve = Ant_Value_Undefined;
  ant_value_t result_reject = Ant_Value_Undefined;
  
  ant_value_t capability_result = new_promise_capability(
    js, call_this, &result_promise, 
    &result_resolve, &result_reject
  );
  
  GC_ROOT_PIN(js, result_promise);
  GC_ROOT_PIN(js, result_resolve);
  GC_ROOT_PIN(js, result_reject);
  
  if (is_err(capability_result)) return capability_result;

  ant_value_t promise_resolve = promise_get_resolve(js, call_this);
  GC_ROOT_PIN(js, promise_resolve);
  if (is_err(promise_resolve)) {
    ant_value_t result = promise_reject_abrupt(
      js, result_promise, 
      result_reject, promise_resolve
    );
    return result;
  }

  ant_value_t iterable = nargs > 0 ? args[0] : Ant_Value_Undefined;
  GC_ROOT_PIN(js, iterable);

  ant_value_t tracker = mkobj(js, 0);
  GC_ROOT_PIN(js, tracker);
  ant_value_t results = Ant_Array_Create(js);
  GC_ROOT_PIN(js, results);

  js_set_slot_wb(js, tracker, SLOT_DATA, result_resolve);
  js_set_slot_wb(js, tracker, SLOT_AUX, result_reject);
  js_set_slot_wb(js, tracker, SLOT_ENTRIES, results);
  js_set_slot(tracker, SLOT_MAP, Ant_Value_FromNumber(1.0));

  promise_all_iter_ctx_t ctx = {
    .tracker = tracker,
    .ctor = call_this,
    .promise_resolve = promise_resolve,
    .index = 0
  };
  ant_value_t iter_result = js_iter_foreach(js, iterable, promise_all_settled_iter_cb, &ctx);

  if (is_err(iter_result)) {
    ant_value_t result = promise_reject_abrupt(
      js, result_promise, result_reject, iter_result
    );
    return result;
  }

  int len = ctx.index;
  js_arr_set_dense_length(js, results, (ant_offset_t)len);

  int remaining = (int)Ant_Value_AsNumberUnchecked(js_get_slot(tracker, SLOT_MAP)) - 1;
  js_set_slot(tracker, SLOT_MAP, Ant_Value_FromNumber((double)remaining));
  if (remaining == 0) {
    ant_value_t resolve_result = promise_call_one(
      js, result_resolve, Ant_Value_Undefined, 
      mkval(kTypeArray, vdata(results))
    );
    if (is_err(resolve_result)) {
      ant_value_t result = promise_reject_abrupt(
        js, result_promise, 
        result_reject, resolve_result
      );
      return result;
    }
  }
  return result_promise;
}

typedef struct {
  ant_value_t ctor;
  ant_value_t promise_resolve;
  ant_value_t resolve_fn;
  ant_value_t reject_fn;
} promise_race_iter_ctx_t;

static iter_action_t promise_race_iter_cb(ant_t *js, ant_value_t value, void *ctx, ant_value_t *out) {
  GC_ROOT_SCOPE(root_mark, js);
  promise_race_iter_ctx_t *pctx = (promise_race_iter_ctx_t *)ctx;
  ant_value_t item = promise_call_one(
    js, pctx->promise_resolve, pctx->ctor, value
  );
  GC_ROOT_PIN(js, item);
  if (is_err(item)) {
    *out = item;
    return ITER_ERROR;
  }

  ant_value_t then_result = promise_invoke_then(
    js, item, pctx->resolve_fn, pctx->reject_fn
  );
  if (is_err(then_result)) {
    *out = then_result;
    return ITER_ERROR;
  }

  return ITER_CONTINUE;
}

static ant_value_t builtin_Promise_race(ant_params_t) {
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, call_this);

  ant_value_t result_promise = Ant_Value_Undefined;
  ant_value_t resolve_fn = Ant_Value_Undefined;
  ant_value_t reject_fn = Ant_Value_Undefined;
  ant_value_t capability_result = new_promise_capability(
    js, call_this, &result_promise, 
    &resolve_fn, &reject_fn
  );
  
  GC_ROOT_PIN(js, result_promise);
  GC_ROOT_PIN(js, resolve_fn);
  GC_ROOT_PIN(js, reject_fn);
  if (is_err(capability_result)) return capability_result;

  ant_value_t promise_resolve = promise_get_resolve(js, call_this);
  GC_ROOT_PIN(js, promise_resolve);
  if (is_err(promise_resolve)) {
    ant_value_t result = promise_reject_abrupt(
      js, result_promise, 
      reject_fn, promise_resolve
    );
    return result;
  }

  ant_value_t iterable = nargs > 0 ? args[0] : Ant_Value_Undefined;
  GC_ROOT_PIN(js, iterable);

  promise_race_iter_ctx_t ctx = {
    .ctor = call_this,
    .promise_resolve = promise_resolve,
    .resolve_fn = resolve_fn,
    .reject_fn = reject_fn
  };

  ant_value_t iter_result = js_iter_foreach(js, iterable, promise_race_iter_cb, &ctx);
  if (is_err(iter_result)) {
    ant_value_t result = promise_reject_abrupt(
      js, result_promise, 
      reject_fn, iter_result
    );
    return result;
  }

  return result_promise;
}

static ant_value_t mk_aggregate_error(ant_t *js, ant_value_t errors) {
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, errors);
  
  ant_value_t args[] = { errors, js_mkstr(js, "All promises were rejected", 26) };
  ant_prop_loc_t off = lkp(js, js_glob(js), "AggregateError", 14);
  
  ant_value_t ctor = off.obj ? js_prop_load(off) : Ant_Value_Undefined;
  GC_ROOT_PIN(js, ctor);
  
  ant_value_t ret = sv_vm_call(js->vm, js, ctor, Ant_Value_Undefined, args, 2, NULL, Ant_Value_Undefined);
  
  return ret;
}

static ant_value_t promise_any_try_resolve(
  ant_t *js, ant_value_t tracker, ant_value_t value
) {
  if (js_get_slot(tracker, SLOT_SETTLED) == Ant_Value_True) return Ant_Value_Undefined;
  js_set_slot(tracker, SLOT_SETTLED, Ant_Value_True);
  return promise_call_one(
    js, js_get_slot(tracker, SLOT_DATA), Ant_Value_Undefined, value
  );
}

static ant_value_t promise_any_record_rejection(
  ant_t *js, ant_value_t tracker, int index, ant_value_t reason
) {
  ant_value_t errors = js_get_slot(tracker, SLOT_ENTRIES);
  js_arr_set_index(js, errors, (ant_offset_t)index, reason);
  
  int remaining = (int)Ant_Value_AsNumberUnchecked(js_get_slot(tracker, SLOT_MAP)) - 1;
  js_set_slot(tracker, SLOT_MAP, Ant_Value_FromNumber((double)remaining));
  
  if (remaining != 0) return Ant_Value_Undefined;
  js_set_slot(tracker, SLOT_SETTLED, Ant_Value_True);
  return promise_call_one(
    js,
    js_get_slot(tracker, SLOT_AUX),
    Ant_Value_Undefined,
    mk_aggregate_error(js, errors)
  );
}

static ant_value_t builtin_Promise_any_resolve_handler(ant_params_t) {
  if (js_get_slot(call_func, SLOT_SETTLED) == Ant_Value_True) return Ant_Value_Undefined;
  js_set_slot(call_func, SLOT_SETTLED, Ant_Value_True);

  ant_value_t tracker = js_get_slot(call_func, SLOT_DATA);
  return promise_any_try_resolve(
    js, tracker, nargs > 0 ? args[0] : Ant_Value_Undefined
  );
}

static ant_value_t builtin_Promise_any_reject_handler(ant_params_t) {
  ant_value_t resolve_fn = js_get_slot(call_func, SLOT_DATA);
  if (js_get_slot(resolve_fn, SLOT_SETTLED) == Ant_Value_True) return Ant_Value_Undefined;
  js_set_slot(resolve_fn, SLOT_SETTLED, Ant_Value_True);

  ant_value_t tracker = js_get_slot(resolve_fn, SLOT_DATA);
  if (js_get_slot(tracker, SLOT_SETTLED) == Ant_Value_True) return Ant_Value_Undefined;
  
  int index = (int)Ant_Value_AsNumberUnchecked(js_get_slot(resolve_fn, SLOT_AUX));
  return promise_any_record_rejection(
    js, tracker, index, nargs > 0 ? args[0] : Ant_Value_Undefined
  );
}

typedef struct {
  ant_value_t tracker;
  ant_value_t ctor;
  ant_value_t promise_resolve;
  int index;
} promise_any_iter_ctx_t;

static iter_action_t promise_any_iter_cb(
  ant_t *js, ant_value_t value, void *ctx, ant_value_t *out
) {
  GC_ROOT_SCOPE(root_mark, js);
  promise_any_iter_ctx_t *pctx = (promise_any_iter_ctx_t *)ctx;
  ant_value_t item = promise_call_one(
    js, pctx->promise_resolve,
    pctx->ctor, value
  );

  GC_ROOT_PIN(js, item);
  if (is_err(item)) {
    *out = item;
    return ITER_ERROR;
  }

  ant_value_t resolve_obj = mkobj(js, 0);
  if (is_err(resolve_obj)) {
    *out = resolve_obj;
    return ITER_ERROR;
  }

  GC_ROOT_PIN(js, resolve_obj);
  js_set_slot(resolve_obj, SLOT_CFUNC, Ant_Function_Create(builtin_Promise_any_resolve_handler));
  js_set_slot(resolve_obj, SLOT_SETTLED, Ant_Value_False);
  js_set_slot(resolve_obj, SLOT_DATA, pctx->tracker);
  js_set_slot(resolve_obj, SLOT_AUX, Ant_Value_FromNumber((double)pctx->index));

  ant_value_t resolve_fn = js_obj_to_func(js, resolve_obj);
  GC_ROOT_PIN(js, resolve_fn);

  ant_value_t reject_obj = mkobj(js, 0);
  if (is_err(reject_obj)) {
    *out = reject_obj;
    return ITER_ERROR;
  }

  GC_ROOT_PIN(js, reject_obj);
  js_set_slot(reject_obj, SLOT_CFUNC, Ant_Function_Create(builtin_Promise_any_reject_handler));
  js_set_slot(reject_obj, SLOT_DATA, resolve_fn);

  ant_value_t reject_fn = js_obj_to_func(js, reject_obj);
  GC_ROOT_PIN(js, reject_fn);

  int remaining = (int)Ant_Value_AsNumberUnchecked(js_get_slot(pctx->tracker, SLOT_MAP)) + 1;
  js_set_slot(pctx->tracker, SLOT_MAP, Ant_Value_FromNumber((double)remaining));

  ant_value_t then_result = promise_invoke_then(
    js, item, resolve_fn, reject_fn
  );
  if (is_err(then_result)) {
    *out = then_result;
    return ITER_ERROR;
  }

  pctx->index++;

  return ITER_CONTINUE;
}

static ant_value_t builtin_Promise_any(ant_params_t) {
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, call_this);

  ant_value_t result_promise = Ant_Value_Undefined;
  ant_value_t result_resolve = Ant_Value_Undefined;
  ant_value_t result_reject = Ant_Value_Undefined;

  ant_value_t capability_result = new_promise_capability(
    js, call_this, &result_promise,
    &result_resolve, &result_reject
  );

  GC_ROOT_PIN(js, result_promise);
  GC_ROOT_PIN(js, result_resolve);
  GC_ROOT_PIN(js, result_reject);
  if (is_err(capability_result)) return capability_result;

  ant_value_t promise_resolve = promise_get_resolve(js, call_this);
  GC_ROOT_PIN(js, promise_resolve);
  if (is_err(promise_resolve)) {
    ant_value_t result = promise_reject_abrupt(
      js, result_promise,
      result_reject, promise_resolve
    );
    return result;
  }

  ant_value_t iterable = nargs > 0 ? args[0] : Ant_Value_Undefined;
  GC_ROOT_PIN(js, iterable);

  ant_value_t tracker = mkobj(js, 0);
  GC_ROOT_PIN(js, tracker);
  ant_value_t errors = Ant_Array_Create(js);
  GC_ROOT_PIN(js, errors);

  js_set_slot_wb(js, tracker, SLOT_DATA, result_resolve);
  js_set_slot_wb(js, tracker, SLOT_AUX, result_reject);
  js_set_slot_wb(js, tracker, SLOT_ENTRIES, errors);
  js_set_slot(tracker, SLOT_MAP, Ant_Value_FromNumber(1.0));
  js_set_slot(tracker, SLOT_SETTLED, Ant_Value_False);

  promise_any_iter_ctx_t ctx = {
    .tracker = tracker,
    .ctor = call_this,
    .promise_resolve = promise_resolve,
    .index = 0
  };
  ant_value_t iter_result = js_iter_foreach(
    js, iterable,
    promise_any_iter_cb, &ctx
  );

  if (is_err(iter_result)) {
    ant_value_t result = promise_reject_abrupt(
      js, result_promise,
      result_reject, iter_result
    );
    return result;
  }

  int len = ctx.index;
  js_arr_set_dense_length(js, errors, (ant_offset_t)len);

  int remaining = (int)Ant_Value_AsNumberUnchecked(js_get_slot(tracker, SLOT_MAP)) - 1;
  js_set_slot(tracker, SLOT_MAP, Ant_Value_FromNumber((double)remaining));

  if (remaining == 0) {
    js_set_slot(tracker, SLOT_SETTLED, Ant_Value_True);
    ant_value_t reject_result = promise_call_one(
      js, result_reject, Ant_Value_Undefined,
      mk_aggregate_error(js, errors)
    );

    if (is_err(reject_result)) return reject_result;
  }

  return result_promise;
}


bool js_is_promise_ctor_cfunc(ant_cfunc_t fn) {
  return fn == builtin_Promise;
}

void js_promise_init_prototype(ant_t *js, ant_value_t promise_proto) {
  js->sym.promise_then = defmethod(js, promise_proto, "then", 4, Ant_Function_CreateWithArity(builtin_promise_then, 2));
  defmethod(js, promise_proto, "catch", 5, Ant_Function_CreateWithArity(builtin_promise_catch, 1));
  defmethod(js, promise_proto, "finally", 7, Ant_Function_CreateWithArity(builtin_promise_finally, 1));
}

void js_promise_init_constructor(ant_t *js, ant_value_t ctor_obj) {
  js_set_slot(ctor_obj, SLOT_CFUNC, Ant_Function_CreateWithArity(builtin_Promise, 1));
  
  js->sym.promise_resolve = defmethod(js, ctor_obj, "resolve", 7, Ant_Function_CreateWithArity(builtin_Promise_resolve, 1));
  defmethod(js, ctor_obj, "reject", 6, Ant_Function_CreateWithArity(builtin_Promise_reject, 1));
  defmethod(js, ctor_obj, "try", 3, Ant_Function_CreateWithArity(builtin_Promise_try, 1));
  defmethod(js, ctor_obj, "withResolvers", 13, Ant_Function_Create(builtin_Promise_withResolvers));
  defmethod(js, ctor_obj, "all", 3, Ant_Function_CreateWithArity(builtin_Promise_all, 1));
  defmethod(js, ctor_obj, "allSettled", 10, Ant_Function_CreateWithArity(builtin_Promise_allSettled, 1));
  defmethod(js, ctor_obj, "race", 4, Ant_Function_CreateWithArity(builtin_Promise_race, 1));
  defmethod(js, ctor_obj, "any", 3, Ant_Function_CreateWithArity(builtin_Promise_any, 1));
}

static void report_unhandled_rejection(ant_t *js, ant_value_t promise, ant_value_t reason) {
  if (process_report_unhandled_rejection(js, promise, reason)) return;
  if (js->uncaught_hook && js->uncaught_hook(js, promise, reason)) return;
  print_unhandled_promise_rejection(js, reason);
  if (!js->uncaught_nonfatal) process_exit_with(js, EXIT_FAILURE);
}

static void promise_report_late_handled(ant_t *js) {
  js->pending_rejections.late_handled = false;

  for (size_t i = 0; i < js->pending_rejections.len; i++) {
    ant_value_t p = js->pending_rejections.items[i];
    ant_promise_state_t *pd = js_promise_data(js, p, false);
    if (!pd || !pd->handled_report_pending) continue;

    GC_ROOT_SCOPE(root_mark, js);
    ant_value_t reason = pd->value;
    GC_ROOT_PIN(js, p); GC_ROOT_PIN(js, reason);

    ant_async_scope_t async_scope;
    Ant_AsyncContext_Enter(js, &async_scope, Ant_Value_Undefined);
    pd->handled_report_pending = false;
    process_report_rejection_handled(js, p, reason);
    Ant_AsyncContext_Leave(js, &async_scope);
  }
}

static size_t promise_keep_late_handled(ant_t *js) {
  size_t keep = 0;

  for (size_t i = 0; i < js->pending_rejections.len; i++) {
    ant_value_t p = js->pending_rejections.items[i];
    ant_promise_state_t *pd = js_promise_data(js, p, false);
    if (pd && pd->handled_report_pending) js->pending_rejections.items[keep++] = p;
  }

  return keep;
}

void js_check_unhandled_rejections(ant_t *js) {
  if (__builtin_expect(js->pending_rejections.late_handled, 0)) promise_report_late_handled(js);

  for (size_t i = 0; i < js->pending_rejections.len; i++) {
    ant_value_t p = js->pending_rejections.items[i];
    ant_value_t context = promise_take_rejection_context(js, p);
    ant_promise_state_t *pd = js_promise_data(js, p, false);
    if (!pd || pd->is_handled || pd->unhandled_reported) continue;
    
    if (js->fatal_error) {
      js_throw(js, pd->value);
      print_uncaught_throw(js);
      int status = process_run_exit_handlers(js, EXIT_FAILURE);
      js->process_exiting = true;
      Ant_Destroy(js); exit(status);
    }

    if (js_is_termination(pd->value)) continue;

    GC_ROOT_SCOPE(root_mark, js);
    ant_value_t reason = pd->value;
    GC_ROOT_PIN(js, p); GC_ROOT_PIN(js, reason); GC_ROOT_PIN(js, context);

    ant_async_scope_t async_scope;
    Ant_AsyncContext_Enter(js, &async_scope, context);
    pd->unhandled_reported = true;
    report_unhandled_rejection(js, p, reason);
    Ant_AsyncContext_Leave(js, &async_scope);
  }

  js->pending_rejections.len = js->pending_rejections.late_handled ? promise_keep_late_handled(js) : 0;
  js->pending_rejections.traced = 0;
  js->pending_rejections.contextual = false;
}
