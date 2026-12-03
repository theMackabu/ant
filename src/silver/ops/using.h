#pragma once

#include "silver/call.h"
#include "cfunc.h"
#include "errors.h"
#include "gc/roots.h"
#include "modules/microtasks.h"

typedef enum {
  SV_DISPOSAL_RECORD_DEFER = 0,
  SV_DISPOSAL_RECORD_ADOPT = 1,
  SV_DISPOSAL_RECORD_USE = 2,
  SV_DISPOSAL_RECORD_USE_SYNC = 3,
  SV_DISPOSAL_RECORD_USE_FALLBACK = 4
} sv_disposal_record_kind_t;

static inline void sv_using_array_clear(ant_value_t arr) {
  ant_object_t *ptr = js_obj_ptr(js_as_obj(arr));
  if (ptr && ptr->type_tag == kTypeArray) ptr->u.array.len = 0;
}

static inline ant_value_t sv_make_suppressed_error_value(
  ant_t *js, ant_value_t error, ant_value_t suppressed
) {
  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, error);
  GC_ROOT_PIN(js, suppressed);

  ant_value_t obj = Ant_Object_CreateBare(js);
  GC_ROOT_PIN(js, obj);
  if (is_err(obj)) {
    GC_ROOT_RESTORE(js, root_mark);
    return obj;
  }

  ant_value_t proto = js->builtins.suppressed_error_proto;
  if (is_object_type(proto)) js_set_proto_init(obj, proto);

  js_mkprop_fast(js, obj, "error", 5, error);
  js_mkprop_fast(js, obj, "suppressed", 10, suppressed);
  js_mkprop_fast(js, obj, "message", 7, Ant_String_FromLiteral(js, "An error was suppressed during disposal"));
  js_set_slot(obj, SLOT_ERROR_BRAND, Ant_Value_True);
  js_capture_stack(js, obj);

  GC_ROOT_RESTORE(js, root_mark);
  return obj;
}

ant_value_t sv_suppress_disposal_error(ant_t *js, ant_value_t error, ant_value_t previous, bool has_previous);
ant_value_t sv_disposal_record_call(ant_t *js, ant_value_t record, ant_value_t kind);


static inline ant_value_t sv_disposal_record_create(
  ant_t *js, sv_disposal_record_kind_t kind, ant_value_t value, ant_value_t method
) {
  const ant_value_t fields[] = { Ant_Value_FromNumber((double)kind), value, method };
  return js_mkarr_dense_literal(js, fields, 3);
}

static inline ant_value_t sv_dispose_resource(ant_t *js, ant_value_t resource, bool is_async) {
  if (vtype(resource) == kTypeNull || vtype(resource) == kTypeUndefined) return Ant_Value_Undefined;
  ant_value_t method = js_get_sym(js, resource, is_async ? js->sym.asyncDispose_sym : js->sym.dispose_sym);

  if (is_async && (vtype(method) == kTypeUndefined || vtype(method) == kTypeNull))
    method = js_get_sym(js, resource, js->sym.dispose_sym);
    
  if (is_err(method)) return method;
  if (!is_callable(method)) return js_mkerr_typed(
    js, JS_ERR_TYPE, is_async 
      ? "resource is not async disposable" 
      : "resource is not disposable"
  );

  return sv_call_value(js, method, resource, NULL, 0);
}

static inline ant_value_t sv_using_push(
  ant_t *js, ant_value_t entries, ant_value_t resource, bool is_async
) {
  if (vtype(resource) == kTypeNull || vtype(resource) == kTypeUndefined) {
    if (is_async) js_arr_push(js, entries, Ant_Value_Undefined);
    return resource;
  }
  
  if (vtype(entries) != kTypeArray)
    return js_mkerr_typed(js, JS_ERR_TYPE, "invalid using disposal stack");

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, entries);
  GC_ROOT_PIN(js, resource);

  ant_value_t method = js_get_sym(js, resource, is_async ? js->sym.asyncDispose_sym : js->sym.dispose_sym);
  bool sync_fallback = is_async && (vtype(method) == kTypeUndefined || vtype(method) == kTypeNull);
  if (sync_fallback) method = js_get_sym(js, resource, js->sym.dispose_sym);
  
  GC_ROOT_PIN(js, method);
  if (is_err(method)) {
    GC_ROOT_RESTORE(js, root_mark);
    return method;
  }

  if (!is_callable(method)) {
    GC_ROOT_RESTORE(js, root_mark);
    return js_mkerr_typed(js, JS_ERR_TYPE, "resource is not disposable");
  }

  sv_disposal_record_kind_t kind = !is_async 
    ? SV_DISPOSAL_RECORD_USE_SYNC : sync_fallback 
    ? SV_DISPOSAL_RECORD_USE_FALLBACK : SV_DISPOSAL_RECORD_USE;
  
  ant_value_t record = sv_disposal_record_create(js, kind, resource, method);
  GC_ROOT_PIN(js, record);
  
  if (is_err(record)) {
    GC_ROOT_RESTORE(js, root_mark);
    return record;
  }
  
  js_arr_push(js, entries, record);
  GC_ROOT_RESTORE(js, root_mark);
  
  return resource;
}

static inline ant_value_t sv_using_take_records(ant_t *js, ant_value_t entries) {
  ant_offset_t len = js_arr_len(js, entries);
  ant_value_t records = Ant_Array_Create(js);
  if (is_err(records)) return records;

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, records);
  for (ant_offset_t i = 0; i < len; i++) js_arr_push(js, records, js_arr_get(js, entries, i));
  GC_ROOT_RESTORE(js, root_mark);

  sv_using_array_clear(entries);
  return records;
}

static inline ant_value_t sv_dispose_records_sync(
  ant_t *js, ant_value_t records,
  ant_value_t *completion, bool *has_completion, bool throw_completion
) {
  for (ant_offset_t i = js_arr_len(js, records); i > 0; i--) {
    GC_ROOT_SAVE(iter_mark, js);
    ant_value_t record = js_arr_get(js, records, i - 1);
    GC_ROOT_PIN(js, record);

    ant_value_t result = sv_disposal_record_call(js, record, js_arr_get(js, record, 0));
    if (is_err(result) || Ant_Exception_Pending(js)) {
      ant_value_t error = js_take_thrown(js, result);
      GC_ROOT_PIN(js, error);
      *completion = sv_suppress_disposal_error(js, error, *completion, *has_completion);
      *has_completion = true;
    }

    GC_ROOT_RESTORE(js, iter_mark);
    if (is_err(*completion)) return *completion;
  }

  if (throw_completion && *has_completion) return js_throw(js, *completion);
  return *completion;
}

static inline ant_value_t sv_using_dispose_sync(
  ant_t *js, ant_value_t entries, ant_value_t completion,
  bool has_completion, bool throw_completion
) {
  if (vtype(entries) != kTypeArray)
    return js_mkerr_typed(js, JS_ERR_TYPE, "invalid using disposal stack");

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, completion);

  ant_value_t records = sv_using_take_records(js, entries);
  GC_ROOT_PIN(js, records);

  ant_value_t result = is_err(records) ? records : sv_dispose_records_sync(
    js, records, &completion, &has_completion, throw_completion
  );

  GC_ROOT_RESTORE(js, root_mark);
  return result;
}

typedef enum {
  SV_DISPOSE_SCOPE_ENTRY,
  SV_DISPOSE_STACK_ENTRY,
  SV_DISPOSE_AFTER_AWAIT,
  SV_DISPOSE_AFTER_EMPTY
} sv_dispose_phase_t;

ant_value_t sv_async_dispose_continue(
  ant_t *js, ant_value_t state, bool rejected, ant_value_t reason, sv_dispose_phase_t phase
);

static inline ant_value_t sv_async_dispose_resume(
  ant_t *js, ant_value_t state, bool rejected, ant_value_t reason, sv_dispose_phase_t phase
) {
  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, state);

  ant_value_t result = sv_async_dispose_continue(js, state, rejected, reason, phase);
  GC_ROOT_PIN(js, result);

  bool lexical = is_undefined(js_get_slot(state, SLOT_BRAND));
  if (!is_err(result) && lexical && js_promise_get_settlement(js, result, NULL) != JS_PROMISE_PENDING)
    js_process_promise_handlers(js, result);

  GC_ROOT_RESTORE(js, root_mark);
  return is_err(result) ? result : Ant_Value_Undefined;
}

static inline ant_value_t sv_async_dispose_on_fulfilled(ant_params_t) {
  return sv_async_dispose_resume(js, js_func_data(call_func), false, Ant_Value_Undefined, SV_DISPOSE_AFTER_AWAIT);
}

static inline ant_value_t sv_async_dispose_on_rejected(ant_params_t) {
  ant_value_t reason = nargs > 0 ? args[0] : Ant_Value_Undefined;
  return sv_async_dispose_resume(js, js_func_data(call_func), true, reason, SV_DISPOSE_AFTER_AWAIT);
}

static inline ant_value_t sv_using_dispose_single(ant_t *js, ant_value_t entries) {
  ant_value_t record = js_arr_get(js, entries, 0);
  if (is_undefined(record)) {
    sv_using_array_clear(entries);
    return Ant_Value_Undefined;
  }

  ant_value_t kind = js_arr_get(js, record, 0);
  if (kind != Ant_Value_FromNumber((double)SV_DISPOSAL_RECORD_USE)) return SV_DISPOSE_COMPLETE;

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, record);
  sv_using_array_clear(entries);
  ant_value_t result = sv_disposal_record_call(js, record, kind);
  GC_ROOT_RESTORE(js, root_mark);

  return result;
}

static inline ant_value_t sv_using_dispose_async(
  ant_t *js, ant_value_t entries, ant_value_t completion, bool has_completion
) {
  if (vtype(entries) != kTypeArray)
    return js_mkerr_typed(js, JS_ERR_TYPE, "invalid using disposal stack");

  ant_offset_t len = js_arr_len(js, entries);
  if (len == 0) return has_completion ? js_throw(js, completion) : SV_DISPOSE_COMPLETE;

  if (len == 1 && !has_completion) {
    ant_value_t result = sv_using_dispose_single(js, entries);
    if (result != SV_DISPOSE_COMPLETE) return result;
  }

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, entries);
  GC_ROOT_PIN(js, completion);

  ant_value_t result_promise = js_mkpromise(js);
  GC_ROOT_PIN(js, result_promise);
  ant_value_t records = is_err(result_promise) ? result_promise : sv_using_take_records(js, entries);
  GC_ROOT_PIN(js, records);
  ant_value_t state = is_err(records) ? records : Ant_Object_CreateBare(js);
  GC_ROOT_PIN(js, state);

  if (is_err(state)) {
    GC_ROOT_RESTORE(js, root_mark);
    return state;
  }

  js_set_slot(state, SLOT_ENTRIES, records);
  js_set_slot(state, SLOT_DATA, result_promise);
  js_set_slot(state, SLOT_AUX, completion);
  js_set_slot(state, SLOT_SETTLED, Ant_Value_FromBool(has_completion));
  js_set_slot(state, SLOT_ITER_STATE, Ant_Value_FromNumber((double)len));

  ant_value_t result = sv_async_dispose_continue(js, state, false, Ant_Value_Undefined, SV_DISPOSE_SCOPE_ENTRY);
  GC_ROOT_RESTORE(js, root_mark);
  return result;
}

static inline ant_value_t sv_using_dispose(
  ant_t *js,
  ant_value_t entries,
  ant_value_t completion,
  bool is_async,
  bool suppressed
) {
  ant_value_t actual_completion = suppressed ? completion : Ant_Value_Undefined;
  if (is_async) return sv_using_dispose_async(js, entries, actual_completion, suppressed);
  return sv_using_dispose_sync(js, entries, actual_completion, suppressed, !suppressed);
}

ant_value_t sv_op_using_push(sv_vm_t *vm, ant_t *js, bool is_async);

static inline ant_value_t sv_op_dispose_resource(sv_vm_t *vm, ant_t *js, bool is_async) {
  ant_value_t resource = vm->stack[vm->sp - 1];
  ant_value_t result = sv_dispose_resource(js, resource, is_async);

  vm->sp--;
  if (!is_err(result)) vm->stack[vm->sp++] = result;

  return result;
}

ant_value_t sv_op_using_dispose(
  sv_vm_t *vm, ant_t *js, bool is_async, bool suppressed
);

#ifdef SV_OPS_IMPLEMENTATION

ant_value_t sv_suppress_disposal_error(
  ant_t *js, ant_value_t error, ant_value_t previous, bool has_previous
) {
  if (!has_previous) return error;
  return sv_make_suppressed_error_value(js, error, previous);
}

ant_value_t sv_disposal_record_call(ant_t *js, ant_value_t record, ant_value_t kind_v) {
  ant_value_t value = js_arr_get(js, record, 1);
  ant_value_t method = js_arr_get(js, record, 2);
  
  int kind = vtype(kind_v) == kTypeNumber
    ? (int)Ant_Value_AsNumberUnchecked(kind_v) : -1;

  bool use = kind == SV_DISPOSAL_RECORD_USE || kind == SV_DISPOSAL_RECORD_USE_SYNC || kind == SV_DISPOSAL_RECORD_USE_FALLBACK;
  ant_value_t this_arg = use ? value : Ant_Value_Undefined;
  ant_value_t arg = value;
  
  ant_value_t *args = kind == SV_DISPOSAL_RECORD_ADOPT ? &arg : NULL;
  int nargs = kind == SV_DISPOSAL_RECORD_ADOPT ? 1 : 0;

  if (!is_callable(method))
    return js_mkerr_typed(js, JS_ERR_TYPE, "disposer is not callable");
  
  return sv_call_value(js, method, this_arg, args, nargs);
}

void Ant_Using_ResumeDispose(ant_t *js, ant_value_t state, bool empty_checkpoint) {
  sv_async_dispose_resume(js, state, false, Ant_Value_Undefined, empty_checkpoint ? SV_DISPOSE_AFTER_EMPTY : SV_DISPOSE_AFTER_AWAIT);
}

typedef struct {
  ant_value_t state;
  ant_value_t entries;
  ant_value_t result_promise;
  ant_value_t completion;
  ant_offset_t idx;
  bool has_completion;
  bool caller_awaits;
  bool has_awaited;
  bool needs_empty_await;
  bool await_completion;
} sv_dispose_run_t;

typedef enum {
  SV_DISPOSE_NEXT,
  SV_DISPOSE_SUSPENDED
} sv_dispose_step_t;

static void sv_dispose_fail(ant_t *js, sv_dispose_run_t *run, ant_value_t error) {
  run->completion = sv_suppress_disposal_error(js, error, run->completion, run->has_completion);
  run->has_completion = true;
  js_set_slot(run->state, SLOT_SETTLED, Ant_Value_True);
  js_set_slot_wb(js, run->state, SLOT_AUX, run->completion);
}

static void sv_dispose_fail_thrown(ant_t *js, sv_dispose_run_t *run, ant_value_t thrown) {
  GC_ROOT_SAVE(root_mark, js);
  ant_value_t error = js_take_thrown(js, thrown);
  GC_ROOT_PIN(js, error);
  sv_dispose_fail(js, run, error);
  GC_ROOT_RESTORE(js, root_mark);
}

static ant_value_t sv_dispose_fallback_result(ant_t *js, ant_value_t result) {
  if (!is_err(result) && !Ant_Exception_Pending(js)) return Ant_Value_Undefined;

  GC_ROOT_SAVE(root_mark, js);
  ant_value_t error = js_take_thrown(js, result);
  GC_ROOT_PIN(js, error);
  ant_value_t rejected = js_mkpromise(js);
  if (!is_err(rejected)) js_reject_promise(js, rejected, error);
  GC_ROOT_RESTORE(js, root_mark);

  return rejected;
}

static ant_value_t sv_dispose_call(ant_t *js, sv_dispose_run_t *run, ant_value_t record, ant_value_t kind) {
  ant_value_t result = sv_disposal_record_call(js, record, kind);
  if (kind == Ant_Value_FromNumber((double)SV_DISPOSAL_RECORD_USE_FALLBACK))
    result = sv_dispose_fallback_result(js, result);

  if (!is_err(result) && Ant_Exception_Pending(js)) result = Ant_Exception_Peek(js);
  if (is_err(result)) return result;
  if (kind == Ant_Value_FromNumber((double)SV_DISPOSAL_RECORD_USE_SYNC)) return SV_DISPOSE_COMPLETE;

  run->has_awaited = true;
  run->needs_empty_await = false;
  if (kind == Ant_Value_FromNumber((double)SV_DISPOSAL_RECORD_USE_FALLBACK)) return result;

  return vtype(result) == kTypePromise
    ? js_promise_assimilate_awaitable(js, result)
    : js_promise_adopt_thenable(js, result);
}

static sv_dispose_step_t sv_dispose_await(ant_t *js, sv_dispose_run_t *run, ant_value_t value, bool empty) {
  if (vtype(value) != kTypePromise) {
    if (run->caller_awaits && run->idx == 0) {
      run->await_completion = true;
      return SV_DISPOSE_NEXT;
    }
    if (queue_dispose_continue_job(js, run->state, empty)) return SV_DISPOSE_SUSPENDED;
    sv_dispose_fail_thrown(js, run, Ant_Error_CreateOutOfMemory(js));
    return SV_DISPOSE_NEXT;
  }

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, value);
  ant_value_t on_fulfilled = js_heavy_mkfun(js, sv_async_dispose_on_fulfilled, run->state);
  GC_ROOT_PIN(js, on_fulfilled);
  ant_value_t on_rejected = js_heavy_mkfun(js, sv_async_dispose_on_rejected, run->state);
  GC_ROOT_PIN(js, on_rejected);

  ant_value_t chained = js_promise_react(js, value, on_fulfilled, on_rejected);
  if (is_err(chained)) sv_dispose_fail_thrown(js, run, chained);
  GC_ROOT_RESTORE(js, root_mark);

  return is_err(chained) ? SV_DISPOSE_NEXT : SV_DISPOSE_SUSPENDED;
}

static sv_dispose_step_t sv_dispose_step(ant_t *js, sv_dispose_run_t *run) {
  ant_value_t record = run->idx ? js_arr_get(js, run->entries, run->idx - 1) : Ant_Value_Undefined;
  ant_value_t kind = js_arr_get(js, record, 0);
  bool sync_kind = kind == Ant_Value_FromNumber((double)SV_DISPOSAL_RECORD_USE_SYNC);

  if (run->needs_empty_await && (!run->idx || sync_kind)) {
    run->needs_empty_await = false;
    return sv_dispose_await(js, run, Ant_Value_Undefined, true);
  }

  js_set_slot(run->state, SLOT_ITER_STATE, Ant_Value_FromNumber((double)--run->idx));
  if (is_undefined(record)) {
    run->needs_empty_await = !run->has_awaited;
    return SV_DISPOSE_NEXT;
  }

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, record);
  ant_value_t result = sv_dispose_call(js, run, record, kind);
  GC_ROOT_PIN(js, result);

  sv_dispose_step_t step = SV_DISPOSE_NEXT;
  if (is_err(result)) sv_dispose_fail_thrown(js, run, result);
  else if (result != SV_DISPOSE_COMPLETE) step = sv_dispose_await(js, run, result, false);

  GC_ROOT_RESTORE(js, root_mark);
  return step;
}

static ant_value_t sv_dispose_finish(ant_t *js, sv_dispose_run_t *run) {
  if (run->caller_awaits && !run->await_completion)
    return run->has_completion ? js_throw(js, run->completion) : SV_DISPOSE_COMPLETE;

  if (run->has_completion) js_reject_promise(js, run->result_promise, run->completion);
  else js_resolve_promise(js, run->result_promise, Ant_Value_Undefined);
  return run->result_promise;
}

ant_value_t sv_async_dispose_continue(
  ant_t *js, ant_value_t state, bool rejected, ant_value_t reason, sv_dispose_phase_t phase
) {
  ant_value_t idx = js_get_slot(state, SLOT_ITER_STATE);
  sv_dispose_run_t run = {
    .state = state,
    .entries = js_get_slot(state, SLOT_ENTRIES),
    .result_promise = js_get_slot(state, SLOT_DATA),
    .completion = js_get_slot(state, SLOT_AUX),
    .idx = vtype(idx) == kTypeNumber ? (ant_offset_t)Ant_Value_AsNumberUnchecked(idx) : 0,
    .has_completion = js_get_slot(state, SLOT_SETTLED) == Ant_Value_True,
    .caller_awaits = phase == SV_DISPOSE_SCOPE_ENTRY,
    .has_awaited = phase == SV_DISPOSE_AFTER_AWAIT,
  };

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, state);
  GC_ROOT_PIN(js, reason);

  if (rejected) sv_dispose_fail(js, &run, reason);

  ant_value_t result = run.result_promise;
  while (run.idx > 0 || run.needs_empty_await)
    if (sv_dispose_step(js, &run) == SV_DISPOSE_SUSPENDED) goto done;

  result = sv_dispose_finish(js, &run);

done:
  GC_ROOT_RESTORE(js, root_mark);
  return result;
}

ant_value_t sv_op_using_push(sv_vm_t *vm, ant_t *js, bool is_async) {
  ant_value_t resource = vm->stack[--vm->sp];
  ant_value_t entries = vm->stack[--vm->sp];
  ant_value_t result = sv_using_push(js, entries, resource, is_async);
  if (!is_err(result)) vm->stack[vm->sp++] = result;
  return result;
}

ant_value_t sv_op_using_dispose(
  sv_vm_t *vm, ant_t *js, bool is_async, bool suppressed
) {
  int n_operands = suppressed ? 2 : 1;
  
  ant_value_t completion = suppressed ? vm->stack[vm->sp - 1] : Ant_Value_Undefined;
  ant_value_t entries = vm->stack[vm->sp - n_operands];
  ant_value_t result = sv_using_dispose(js, entries, completion, is_async, suppressed);
  
  vm->sp -= n_operands;
  if (!is_err(result)) vm->stack[vm->sp++] = result;
  
  return result;
}

#endif
