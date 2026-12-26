#include "gc.h"
#include "gc/uv.h"
#include "gc/roots.h"
#include "reactor.h"
#include "readline.h"
#include "modules/fs.h"
#include "modules/timer.h"
#include "modules/fetch.h"
#include "modules/child_process.h"
#include "modules/readline.h"
#include "modules/process.h"
#include "modules/performance.h"
#include "modules/async_context.h"

static inline work_flags_t get_pending_work(ant_t *js) {
  work_flags_t flags = 0;
  if (has_pending_microtasks(js))         flags |= WORK_MICROTASKS;
  if (has_pending_timers(js))             flags |= WORK_TIMERS;
  if (has_pending_immediates(js))         flags |= WORK_IMMEDIATES;
  if (has_pending_fetches(js))            flags |= WORK_FETCHES;
  if (has_pending_fs_ops(js))             flags |= WORK_FS_OPS;
  if (has_pending_child_processes(js))    flags |= WORK_CHILD_PROCS;
  if (has_active_readline_interfaces(js)) flags |= WORK_READLINE;
  if (has_active_stdin(js))               flags |= WORK_STDIN;
  return flags;
}

static inline bool event_loop_alive(ant_t *js) {
  if (get_pending_work(js) & WORK_PENDING) return true;
  return uv_loop_alive(js->loop);
}

bool Ant_Reactor_Alive(ant_t *js) {
  return !js->terminating && event_loop_alive(js);
}

void js_poll_events(ant_t *js) {
  gc_safepoint(js);

  process_microtasks(js);
  process_immediates(js);
  process_microtasks(js);
}

__attribute__((noinline))
int ant_uv_run(uv_loop_t *loop, uv_run_mode mode) {
#if defined(__GNUC__)
  __builtin_unwind_init();
#endif
  uintptr_t prev = gc_uv_run_sp;
  gc_uv_run_sp = gc_native_sp();
  int result = uv_run(loop, mode);
  gc_uv_run_sp = prev;
  __asm__ volatile("" : "+r"(result) :: "memory");
  return result;
}

static bool reactor_idle_gc(ant_t *js) {
  if (!gc_idle_wanted(js)) return false;
  
  size_t marker = gc_alloc_marker(js);
  ant_uv_run(js->loop, UV_RUN_NOWAIT);
  
  if (gc_alloc_marker(js) != marker || (get_pending_work(js) & WORK_BLOCKING)) return true;
  gc_idle(js, uv_backend_timeout(js->loop));
  
  return false;
}

static void reactor_run(ant_t *js) {
drain:
  while (!js->terminating && !js->loop_yield && event_loop_alive(js)) {
    process_report_uncaught_exception_if_pending(js);
    js_poll_events(js);
    work_flags_t work = get_pending_work(js);
  
    if ((work & WORK_BLOCKING) || has_active_immediates(js))
      ant_uv_run(js->loop, UV_RUN_NOWAIT);
    else if ((work & WORK_ASYNC) || uv_loop_alive(js->loop)) {
      if (!reactor_idle_gc(js)) ant_uv_run(js->loop, UV_RUN_ONCE);
    } else break;
  
    process_report_uncaught_exception_if_pending(js);
  }
  
  if (js->terminating || js->loop_yield) return;
  process_report_uncaught_exception_if_pending(js);
  if (has_pending_immediates(js)) process_immediates(js);
  process_microtasks(js);
  
  ant_value_t code = Ant_Value_FromNumber(process_exit_code(js));
  emit_process_event(js, "beforeExit", &code, 1);
  if (!js->terminating && event_loop_alive(js)) goto drain;
}

void js_run_event_loop(ant_t *js) {
  Ant_Performance_MarkLoopStart(js);
  Ant_AsyncContext_EnterLoop(js);
  reactor_run(js);
  Ant_AsyncContext_LeaveLoop(js);
}

void js_reactor_pump_repl_nowait(ant_t *js) {
  Ant_AsyncContext_EnterLoop(js);
  js_poll_events(js);
  ant_uv_run(js->loop, UV_RUN_NOWAIT);
  js_poll_events(js);
  Ant_AsyncContext_LeaveLoop(js);
}

static void reactor_blocking_await_fallback_wake_cb(uv_timer_t *timer) {
  (void)timer;
}

static void reactor_blocking_await_signal_cb(
  uv_poll_t *poll, int status, int events
) {
  (void)poll;
  (void)status;
  (void)events;
  ant_readline_drain_interrupt_wake();
}

static void reactor_await_close_cb(uv_handle_t *handle) {
  bool *closed = (bool *)handle->data;
  if (closed) *closed = true;
}

js_reactor_await_status_t js_reactor_blocking_await_promise(
  ant_t *js, ant_value_t promise, ant_value_t *value_out,
  js_reactor_interrupt_fn interrupted, void *interrupt_ctx
) {
  if (value_out) *value_out = Ant_Value_Undefined;
  ant_value_t settled = Ant_Value_Undefined;
  
  js_promise_settlement_t promise_state = js_promise_get_settlement(js, promise, &settled);
  if (promise_state == JS_PROMISE_INVALID) return JS_REACTOR_AWAIT_INVALID;
  
  if (promise_state != JS_PROMISE_PENDING) {
    js_mark_promise_handled(js, promise);
    if (value_out) *value_out = settled;
    
    return promise_state == JS_PROMISE_FULFILLED
      ? JS_REACTOR_AWAIT_FULFILLED
      : JS_REACTOR_AWAIT_REJECTED;
  }

  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, promise);
  GC_ROOT_PIN(js, settled);
  js_mark_promise_handled(js, promise);

  uv_loop_t *loop = js->loop;
  uv_poll_t signal_poll;
  
  int signal_fd = ant_readline_interrupt_fd();
  bool signal_poll_initialized = signal_fd >= 0 &&
    uv_poll_init(loop, &signal_poll, signal_fd) == 0;
    
  bool signal_poll_started = signal_poll_initialized &&
    uv_poll_start(&signal_poll, UV_READABLE, reactor_blocking_await_signal_cb) == 0;
  
  uv_timer_t wake_timer;
  bool wake_timer_initialized = uv_timer_init(loop, &wake_timer) == 0;
  
  bool wake_timer_started = wake_timer_initialized &&
    uv_timer_start(&wake_timer, reactor_blocking_await_fallback_wake_cb, 16, 16) == 0;

  js_reactor_await_status_t status = JS_REACTOR_AWAIT_INVALID;
  Ant_AsyncContext_EnterLoop(js);
  
  for (;;) {
    js_poll_events(js);

    promise_state = js_promise_get_settlement(js, promise, &settled);
    if (promise_state == JS_PROMISE_FULFILLED) {
      status = JS_REACTOR_AWAIT_FULFILLED;
      break;
    }
    
    if (promise_state == JS_PROMISE_REJECTED) {
      status = JS_REACTOR_AWAIT_REJECTED;
      break;
    }
    
    if (promise_state == JS_PROMISE_INVALID) break;
    if (interrupted && interrupted(interrupt_ctx)) {
      status = JS_REACTOR_AWAIT_INTERRUPTED;
      break;
    }

    ant_uv_run(loop, UV_RUN_ONCE);
  }
  Ant_AsyncContext_LeaveLoop(js);

  if (wake_timer_initialized) {
    if (wake_timer_started) uv_timer_stop(&wake_timer);
    bool wake_timer_closed = false;
    wake_timer.data = &wake_timer_closed;
    uv_close((uv_handle_t *)&wake_timer, reactor_await_close_cb);
    while (!wake_timer_closed) ant_uv_run(loop, UV_RUN_ONCE);
  }
  
  if (signal_poll_initialized) {
    if (signal_poll_started) uv_poll_stop(&signal_poll);
    bool signal_poll_closed = false;
    signal_poll.data = &signal_poll_closed;
    uv_close((uv_handle_t *)&signal_poll, reactor_await_close_cb);
    while (!signal_poll_closed) ant_uv_run(loop, UV_RUN_ONCE);
  }

  if (
    value_out &&
    (status == JS_REACTOR_AWAIT_FULFILLED || status == JS_REACTOR_AWAIT_REJECTED)
  ) *value_out = settled;

  return status;
}
