#include <stdlib.h>
#include <string.h>

#include "internal.h"
#include "sugar.h"
#include "realm.h"

#include "gc/roots.h"
#include "gc/weak.h"
#include "gc/modules.h"
#include "silver/vm.h"

#include "modules/microtasks.h"
#include "modules/async_context.h"
#include "modules/collections.h"
#include "modules/process.h"
#include "modules/generator.h"

#ifdef ANT_WASM_EMBED
#include "wasm_embed.h"
#endif

enum {
  MT_CALLBACK = 0,
  MT_THENABLE_JOB,
  MT_GENERATOR_YIELD,
  MT_GENERATOR_RETURN,
  MT_DISPOSE_CONTINUE,
  MT_PROMISE_RESOLVE,
  MT_PROMISE_REACTION_FULFILLED,
  MT_PROMISE_REACTION_REJECTED,
  MT_PROMISE_ALL_FULFILLED,
  MT_PROMISE_ALL_REJECTED,
  MT_PROMISE_TRIGGER,
  MT_AWAIT_RESUME,
  MT_AWAIT_RESUME_THROW,
  MT_AWAIT_DEFER,
  MT_AWAIT_DEFER_THROW,
  MT_AWAIT_FIRST = MT_AWAIT_RESUME,
  MT_CONTEXT_FREE_FIRST = MT_PROMISE_TRIGGER,
};

struct microtask_job {
  ant_value_t callback;
  ant_value_t async_context;
  union {
    ant_value_t promise;
    ant_value_t this_val;
    coroutine_t *coro;
  } u;
  union {
    ant_value_t arg;
    ant_value_t *args;
    uint64_t id;
  } a;
  uint32_t argc;
  uint8_t kind;
};

static constexpr uint32_t MICROTASK_QUEUE_MIN = 64;
static constexpr uint32_t MICROTASK_QUEUE_RETAIN = 1024;

static inline bool microtasks_interrupted(ant_t *js) {
#ifdef ANT_WASM_EMBED
  if (!ant_wasm_should_interrupt(js)) return false;
  ant_microtasks_discard(js);
  return true;
#else
  (void)js;
  return false;
#endif
}

static inline uint32_t microtask_queue_unscanned(const microtask_queue_t *q) {
  uint32_t size = microtask_queue_size(q);
  uint32_t pushed = q->tail - q->scanned_tail;
  return pushed < size ? pushed : size;
}

static __attribute__((noinline)) bool microtask_queue_grow(microtask_queue_t *q) {
  uint32_t capacity = q->capacity ? q->capacity * 2 : MICROTASK_QUEUE_MIN;
  size_t bytes;

  if (capacity <= q->capacity) return false;
  if (__builtin_mul_overflow((size_t)capacity, sizeof(microtask_job_t), &bytes)) return false;

  uint32_t size = microtask_queue_size(q);
  uint32_t unscanned = microtask_queue_unscanned(q);
  uint32_t start = q->capacity ? q->head & (q->capacity - 1) : 0;
  microtask_job_t *jobs;

  if (start == 0) {
    jobs = realloc(q->jobs, bytes);
    if (!jobs) return false;
  } else {
    jobs = malloc(bytes);
    if (!jobs) return false;

    uint32_t first = q->capacity - start;
    memcpy(jobs, q->jobs + start, (size_t)first * sizeof(*jobs));
    memcpy(jobs + first, q->jobs, (size_t)(size - first) * sizeof(*jobs));
    free(q->jobs);
  }

  q->jobs = jobs;
  q->capacity = capacity;
  q->head = 0;
  q->tail = size;
  q->scanned_tail = size - unscanned;

  return true;
}

static inline microtask_job_t *microtask_queue_push(microtask_queue_t *q) {
  if (__builtin_expect(microtask_queue_size(q) == q->capacity, 0) && !microtask_queue_grow(q)) return NULL;
  return &q->jobs[q->tail++ & (q->capacity - 1)];
}

static inline const microtask_job_t *microtask_queue_shift(microtask_queue_t *q) {
  return &q->jobs[q->head++ & (q->capacity - 1)];
}

static inline void microtask_queue_settle(microtask_queue_t *q) {
  if (q->head != q->tail || q->capacity <= MICROTASK_QUEUE_RETAIN) return;
  free(q->jobs);
  *q = (microtask_queue_t){ 0 };
}

static inline microtask_queue_t *job_queue(ant_t *js) {
  ant_realm_t *own = js->microtask_realm;
  return __builtin_expect(own != NULL, 0) ? &own->microtasks : &js->timers.microtasks;
}

static inline const ant_value_t *job_args(const microtask_job_t *job) {
  return job->argc > 1 ? job->a.args : &job->a.arg;
}

static bool job_set_args(microtask_queue_t *q, microtask_job_t *job, ant_args_t) {
  job->argc = (uint32_t)nargs;
  if (nargs == 1) {
    job->a.arg = args[0];
    return true;
  }

  job->a.args = malloc((size_t)nargs * sizeof(ant_value_t));
  if (!job->a.args) {
    q->tail--;
    return false;
  }

  memcpy(job->a.args, args, (size_t)nargs * sizeof(ant_value_t));
  return true;
}

static inline microtask_job_t *queue_callback(ant_t *js, microtask_queue_t *q, ant_value_t callback) {
  microtask_job_t *job = microtask_queue_push(q);
  if (!job) return NULL;

  job->callback = callback;
  job->async_context = js->async_context;
  job->u.promise = Ant_Value_Undefined;
  job->kind = MT_CALLBACK;
  job->argc = 0;

  return job;
}

static void queue_callback_with_args(ant_t *js, microtask_queue_t *q, ant_value_t callback, ant_args_t) {
  microtask_job_t *job = queue_callback(js, q, callback);
  if (job && nargs > 0) job_set_args(q, job, args, nargs);
}

void queue_microtask(ant_t *js, ant_value_t callback) {
  queue_callback(js, job_queue(js), callback);
}

ant_value_t js_queue_microtask(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "queueMicrotask requires 1 argument (callback)");
  queue_microtask(js, args[0]);
  return Ant_Value_Undefined;
}

ant_value_t js_queue_next_tick(ant_params_t) {
  if (nargs < 1 || !is_callable(args[0]))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Ant.queueNextTick requires a callback function");

  if (nargs == 1) queue_next_tick(js, args[0]);
  else queue_next_tick_with_args(js, args[0], args + 1, nargs - 1);

  return Ant_Value_Undefined;
}

void queue_microtask_with_args(ant_t *js, ant_value_t callback, ant_args_t) {
  queue_callback_with_args(js, job_queue(js), callback, args, nargs);
}

void queue_next_tick(ant_t *js, ant_value_t callback) {
  queue_callback(js, &js->timers.next_ticks, callback);
}

void queue_next_tick_with_args(ant_t *js, ant_value_t callback, ant_args_t) {
  queue_callback_with_args(js, &js->timers.next_ticks, callback, args, nargs);
}

static inline microtask_job_t *queue_job(ant_t *js, uint8_t kind) {
  microtask_job_t *job = microtask_queue_push(job_queue(js));
  if (!job) return NULL;

  job->kind = kind;
  job->argc = 0;

  return job;
}

static inline microtask_job_t *queue_context_job(ant_t *js, uint8_t kind) {
  microtask_job_t *job = queue_job(js, kind);
  if (job) job->async_context = js->async_context;
  return job;
}

bool queue_promise_thenable_job(ant_t *js, ant_value_t promise, ant_value_t thenable, ant_value_t then_fn) {
  microtask_job_t *job = queue_context_job(js, MT_THENABLE_JOB);
  if (!job) return false;

  job->callback = then_fn;
  job->u.this_val = thenable;
  job->a.arg = promise;
  job->argc = 1;

  return true;
}

bool queue_generator_yield_job(ant_t *js, ant_value_t gen, ant_value_t value) {
  microtask_job_t *job = queue_context_job(js, MT_GENERATOR_YIELD);
  if (!job) return false;

  job->callback = value;
  job->u.this_val = gen;

  return true;
}

bool queue_generator_return_job(ant_t *js, ant_value_t gen, ant_value_t promise, ant_value_t value) {
  microtask_job_t *job = queue_context_job(js, MT_GENERATOR_RETURN);
  if (!job) return false;

  job->callback = value;
  job->u.this_val = gen;
  job->a.arg = promise;
  job->argc = 1;

  return true;
}

bool queue_dispose_continue_job(ant_t *js, ant_value_t state, bool empty_checkpoint) {
  microtask_job_t *job = queue_context_job(js, MT_DISPOSE_CONTINUE);
  if (!job) return false;

  job->callback = Ant_Value_FromBool(empty_checkpoint);
  job->u.this_val = state;

  return true;
}

bool queue_promise_resolve_job(ant_t *js, ant_value_t promise, ant_value_t value) {
  microtask_job_t *job = queue_context_job(js, MT_PROMISE_RESOLVE);
  if (!job) return false;

  job->callback = value;
  job->u.promise = promise;

  return true;
}

bool queue_promise_reaction_job(
  ant_t *js, ant_value_t callback, ant_value_t next_promise, ant_value_t value, bool fulfilled
) {
  microtask_job_t *job = queue_context_job(js, fulfilled ? MT_PROMISE_REACTION_FULFILLED : MT_PROMISE_REACTION_REJECTED);
  if (!job) return false;

  job->callback = callback;
  job->u.promise = next_promise;
  job->a.arg = value;
  job->argc = 1;

  return true;
}

bool queue_promise_all_element_job(
  ant_t *js, ant_value_t tracker, ant_value_t index, ant_value_t value, bool fulfilled
) {
  microtask_job_t *job = queue_context_job(js, fulfilled ? MT_PROMISE_ALL_FULFILLED : MT_PROMISE_ALL_REJECTED);
  if (!job) return false;

  job->callback = value;
  job->u.this_val = tracker;
  job->a.arg = index;
  job->argc = 1;

  return true;
}

void queue_promise_trigger(ant_t *js, ant_value_t promise) {
  if (!js_mark_promise_trigger_queued(js, promise)) return;

  microtask_job_t *job = queue_job(js, MT_PROMISE_TRIGGER);
  if (!job) {
    js_mark_promise_trigger_dequeued(js, promise);
    return;
  }

  job->callback = Ant_Value_Undefined;
  job->u.promise = promise;
}

static bool queue_coro_job(coroutine_t *coro, ant_value_t value, uint8_t kind) {
  ant_t *js = coro->js;
  microtask_job_t *job = queue_job(js, kind);
  if (!job) return false;

  job->callback = value;
  job->u.coro = coro;
  job->a.id = ++js->timers.last_job_id;

  coroutine_retain(coro);
  coro->await_resume_job = job->a.id;

  return true;
}

bool queue_await_resume_job(coroutine_t *coro, ant_value_t value) {
  return queue_coro_job(coro, value, MT_AWAIT_RESUME);
}

bool queue_await_settle_job(coroutine_t *coro, ant_value_t value, bool is_error) {
  return queue_coro_job(coro, value, is_error ? MT_AWAIT_RESUME_THROW : MT_AWAIT_RESUME);
}

bool queue_await_defer_job(coroutine_t *coro, ant_value_t value) {
  return queue_coro_job(coro, value, MT_AWAIT_DEFER);
}

bool queue_await_defer_settle_job(coroutine_t *coro, ant_value_t value, bool is_error) {
  return queue_coro_job(coro, value, is_error ? MT_AWAIT_DEFER_THROW : MT_AWAIT_DEFER);
}

static void process_job(ant_t *js, const microtask_job_t *job) {
  switch (job->kind) {
  case MT_PROMISE_TRIGGER: {
    GC_ROOT_SAVE(root_mark, js);
    ant_value_t promise = job->u.promise;

    GC_ROOT_PIN(js, promise);
    js_mark_promise_trigger_dequeued(js, promise);
    js_process_promise_handlers(js, promise);
    GC_ROOT_RESTORE(js, root_mark);

    return;
  }

  case MT_PROMISE_REACTION_FULFILLED:
  case MT_PROMISE_REACTION_REJECTED: {
    js->async_context = job->async_context;
    GC_ROOT_SAVE(root_mark, js);
    ant_value_t callback = job->callback;
    ant_value_t next_promise = job->u.promise;
    ant_value_t value = job->a.arg;

    GC_ROOT_PIN(js, callback);
    GC_ROOT_PIN(js, next_promise);
    GC_ROOT_PIN(js, value);

    Ant_Promise_RunReaction(js, callback, next_promise, value, job->kind == MT_PROMISE_REACTION_FULFILLED);
    GC_ROOT_RESTORE(js, root_mark);

    return;
  }

  case MT_PROMISE_ALL_FULFILLED:
  case MT_PROMISE_ALL_REJECTED:
    js->async_context = job->async_context;
    Ant_Promise_SettleAllElement(
      js, job->u.this_val, job->a.arg,
      job->callback, job->kind == MT_PROMISE_ALL_FULFILLED
    );
    return;

  case MT_GENERATOR_YIELD:
    js->async_context = job->async_context;
    Ant_Generator_SettleYield(js, job->u.this_val, job->callback);
    return;

  case MT_DISPOSE_CONTINUE:
    js->async_context = job->async_context;
    Ant_Using_ResumeDispose(js, job->u.this_val, job->callback == Ant_Value_True);
    return;

  case MT_GENERATOR_RETURN:
    js->async_context = job->async_context;
    Ant_Generator_FinishReturn(js, job->u.this_val, job->a.arg, job->callback);
    return;

  case MT_THENABLE_JOB:
    js->async_context = job->async_context;
    js_process_promise_thenable_job(js, job->a.arg, job->u.this_val, job->callback);
    return;

  case MT_PROMISE_RESOLVE: {
    js->async_context = job->async_context;
    GC_ROOT_SAVE(root_mark, js);
    ant_value_t promise = job->u.promise;
    ant_value_t value = job->callback;

    GC_ROOT_PIN(js, promise);
    GC_ROOT_PIN(js, value);

    js_resolve_promise(js, promise, value);
    GC_ROOT_RESTORE(js, root_mark);

    return;
  }

  case MT_AWAIT_DEFER:
  case MT_AWAIT_DEFER_THROW: {
    GC_ROOT_SAVE(root_mark, js);

    ant_value_t value = job->callback;
    coroutine_t *coro = job->u.coro;
    bool is_error = job->kind == MT_AWAIT_DEFER_THROW;

    GC_ROOT_PIN(js, value);
    js->async_context = coro->async_context;

    if (
      coro->await_registered && coro->await_resume_job == job->a.id &&
      !queue_await_settle_job(coro, value, is_error)
    ) Ant_Coroutine_ResumeAwaitJob(js, coro, value, is_error);

    coroutine_release(coro);
    GC_ROOT_RESTORE(js, root_mark);

    return;
  }

  case MT_AWAIT_RESUME:
  case MT_AWAIT_RESUME_THROW: {
    GC_ROOT_SAVE(root_mark, js);

    ant_value_t value = job->callback;
    coroutine_t *coro = job->u.coro;

    GC_ROOT_PIN(js, value);
    js->async_context = coro->async_context;

    if (coro->await_registered && coro->await_resume_job == job->a.id)
      Ant_Coroutine_ResumeAwaitJob(js, coro, value, job->kind == MT_AWAIT_RESUME_THROW);

    coroutine_release(coro);
    GC_ROOT_RESTORE(js, root_mark);

    return;
  }

  default: break;
  }

  js->async_context = job->async_context;
  GC_ROOT_SAVE(root_mark, js);

  uint32_t argc = job->argc;
  ant_value_t callback = job->callback;
  ant_value_t arg = job->a.arg;
  ant_value_t *spilled = argc > 1 ? job->a.args : NULL;
  ant_value_t *argv = spilled ? spilled : &arg;

  GC_ROOT_PIN(js, callback);
  for (uint32_t i = 0; i < argc; i++) GC_ROOT_PIN(js, argv[i]);
  sv_vm_call(js->vm, js, callback, Ant_Value_Undefined, argv, argc, NULL, Ant_Value_Undefined);

  GC_ROOT_RESTORE(js, root_mark);
  free(spilled);
  process_report_uncaught_exception_if_pending(js);
}
 
__attribute__((noinline)) 
static bool drain_queue(ant_t *js, microtask_queue_t *q) {
  while (q->head != q->tail) {
    process_job(js, microtask_queue_shift(q));
    if (microtasks_interrupted(js)) return false;
  }
  return true;
}

__attribute__((noinline))
static bool drain_pending(ant_t *js, ant_timer_state_t *t) {
  bool completed = true;
  ant_async_scope_t async_scope;
  Ant_AsyncContext_Enter(js, &async_scope, js->async_context);

  while (completed && has_pending_microtasks(js)) {
    completed = drain_queue(js, &t->next_ticks);
    if (completed) completed = drain_queue(js, &t->microtasks);
  }

  microtask_queue_settle(&t->next_ticks);
  microtask_queue_settle(&t->microtasks);
  Ant_AsyncContext_Leave(js, &async_scope);

  return completed;
}

__attribute__((noinline))
static void process_microtasks_internal(ant_t *js, bool check_unhandled_rejections) {
  if (!js) return;
  if (__builtin_expect(js->checkpoint_gate != 0, 0)) {
    if (js->microtasks_draining) return;
    Ant_AsyncContext_Settle(js);
  }
  if (js->destroying) return;

  bool at_job_boundary = js->vm_exec_depth == 0;
  bool completed = true;
  js->microtasks_draining = true;

  if (has_pending_microtasks(js)) completed = drain_pending(js, &js->timers);
  if (check_unhandled_rejections && completed) js_check_unhandled_rejections(js);

  js->microtasks_draining = false;
  if (!at_job_boundary) return;

  gc_weak_clear_kept_alive(js);
  if (__builtin_expect(js->weak_gc.finalization_pending, 0)) js_finalization_run(js);
}

void ant_realm_run_microtasks(ant_t *js, ant_realm_t *realm) {
  if (realm->microtasks_draining) return;
  realm->microtasks_draining = true;

  ant_async_scope_t async_scope;
  Ant_AsyncContext_EnterHost(js, &async_scope, js->async_context);

  microtask_queue_t *q = &realm->microtasks;
  while (q->head != q->tail) process_job(js, microtask_queue_shift(q));

  microtask_queue_settle(q);
  Ant_AsyncContext_LeaveHost(js, &async_scope);
  realm->microtasks_draining = false;
}

void process_microtasks(ant_t *js) {
  process_microtasks_internal(js, true);
}

__attribute__((noinline))
static bool drain_microtasks_settled(ant_t *js) {
  if (js->microtasks_draining) return false;
  if (js->vm_exec_depth != 0 || js->jit_active_depth != 0) return false;

  Ant_AsyncContext_Settle(js);
  if (!has_pending_microtasks(js)) return false;
  process_microtasks_internal(js, false);

  return true;
}

bool js_maybe_drain_microtasks(ant_t *js) {
  if (!js) return false;
  if (__builtin_expect(js->checkpoint_gate != 0, 0)) return drain_microtasks_settled(js);
  if (js->vm_exec_depth != 0 || js->jit_active_depth != 0) return false;
  
  if (!has_pending_microtasks(js)) return false;
  process_microtasks_internal(js, false);
  
  return true;
}

bool js_maybe_drain_microtasks_after_async_settle(ant_t *js) {
  if (!js) return false;

  if (js->microtasks_draining) return false;
  if (!has_pending_microtasks(js)) return false;

  process_microtasks_internal(js, false);
  return true;
}

int has_pending_microtasks(ant_t *js) {
  const ant_timer_state_t *t = &js->timers;
  return (t->next_ticks.head != t->next_ticks.tail || t->microtasks.head != t->microtasks.tail) ? 1 : 0;
}

static void discard_queue(ant_t *js, microtask_queue_t *q) {
  while (q->head != q->tail) {
    microtask_job_t job = *microtask_queue_shift(q);

    if (job.kind >= MT_AWAIT_FIRST) {
      coroutine_clear_await_registration(job.u.coro);
      coroutine_release(job.u.coro);
      continue;
    }

    if (job.kind == MT_PROMISE_TRIGGER) js_mark_promise_trigger_dequeued(js, job.u.promise);
    if (job.argc > 1) free(job.a.args);
  }

  free(q->jobs);
  *q = (microtask_queue_t){ 0 };
}

void ant_microtasks_discard(ant_t *js) {
  discard_queue(js, &js->timers.microtasks);
  discard_queue(js, &js->timers.next_ticks);
  for (ant_realm_t *realm = js->realms; realm; realm = realm->next) discard_queue(js, &realm->microtasks);
}

static void gc_mark_queue(ant_t *js, microtask_queue_t *q, gc_mark_fn mark) {
  uint32_t size = microtask_queue_size(q);
  uint32_t count = js->gc.minor ? microtask_queue_unscanned(q) : size;

  for (uint32_t i = q->tail - count; i != q->tail; i++) {
    const microtask_job_t *job = &q->jobs[i & (q->capacity - 1)];
    mark(js, job->callback);
    if (job->kind >= MT_AWAIT_FIRST) {
      gc_mark_coroutine(js, job->u.coro);
      continue;
    }

    if (job->kind < MT_CONTEXT_FREE_FIRST && vtype(job->async_context) == kTypeArray) mark(js, job->async_context);

    const ant_value_t *argv = job_args(job);
    mark(js, job->u.promise);
    for (uint32_t k = 0; k < job->argc; k++) mark(js, argv[k]);
  }

  q->scanned_tail = q->tail;
}

void gc_mark_microtasks(ant_t *js, gc_mark_fn mark) {
  gc_mark_queue(js, &js->timers.microtasks, mark);
  for (ant_realm_t *realm = js->realms; realm; realm = realm->next) gc_mark_queue(js, &realm->microtasks, mark);
  gc_mark_queue(js, &js->timers.next_ticks, mark);
}
