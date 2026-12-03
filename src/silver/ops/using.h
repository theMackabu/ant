#pragma once

#include "silver/call.h"
#include "cfunc.h"
#include "errors.h"
#include "gc/roots.h"

typedef enum {
  SV_DISPOSAL_RECORD_DEFER = 0,
  SV_DISPOSAL_RECORD_ADOPT = 1,
  SV_DISPOSAL_RECORD_USE = 2,
  SV_DISPOSAL_RECORD_USE_SYNC = 3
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

ant_value_t sv_suppress_disposal_error(
  ant_t *js, ant_value_t error, ant_value_t previous, bool has_previous
);

ant_value_t sv_disposal_record_call(ant_t *js, ant_value_t record);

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
  if (vtype(resource) == kTypeNull || vtype(resource) == kTypeUndefined)
    return resource;
  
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

  ant_value_t record = Ant_Array_Create(js);
  GC_ROOT_PIN(js, record);
  if (is_err(record)) {
    GC_ROOT_RESTORE(js, root_mark);
    return record;
  }
  
  bool async_disposer = is_async && !sync_fallback;
  js_arr_push(js, record, Ant_Value_FromNumber((double)(async_disposer ? SV_DISPOSAL_RECORD_USE : SV_DISPOSAL_RECORD_USE_SYNC)));
  js_arr_push(js, record, resource);
  js_arr_push(js, record, method);
  js_arr_push(js, entries, record);
  GC_ROOT_RESTORE(js, root_mark);
  
  return resource;
}

static inline ant_value_t sv_dispose_records_sync(
  ant_t *js, ant_value_t records, ant_offset_t len,
  ant_value_t *completion, bool *has_completion, bool throw_completion
) {
  for (ant_offset_t i = len; i > 0; i--) {
    GC_ROOT_SAVE(iter_mark, js);
    ant_value_t record = js_arr_get(js, records, i - 1);
    
    GC_ROOT_PIN(js, record);
    ant_value_t result = sv_disposal_record_call(js, record);
    
    if (is_err(result) || Ant_Exception_Pending(js)) {
    ant_value_t error = js_take_thrown(js, result);
    
    GC_ROOT_PIN(js, error);
    *completion = sv_suppress_disposal_error(js, error, *completion, *has_completion);
    *has_completion = true;
    
    if (is_err(*completion)) {
      GC_ROOT_RESTORE(js, iter_mark);
      return *completion;
    }}
    
    GC_ROOT_RESTORE(js, iter_mark);
  }

  if (throw_completion && *has_completion) {
    ant_value_t thrown = js_throw(js, *completion);
    return thrown;
  }

  return *completion;
}

static inline ant_value_t sv_using_dispose_sync(
  ant_t *js, ant_value_t entries, ant_value_t completion,
  bool has_completion, bool throw_completion
) {
  if (vtype(entries) != kTypeArray)
    return js_mkerr_typed(js, JS_ERR_TYPE, "invalid using disposal stack");

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, entries);
  GC_ROOT_PIN(js, completion);

  ant_offset_t len = js_arr_len(js, entries);
  ant_value_t work = Ant_Array_Create(js);
  GC_ROOT_PIN(js, work);
  
  if (is_err(work)) {
    GC_ROOT_RESTORE(js, root_mark);
    return work;
  }

  for (ant_offset_t i = 0; i < len; i++) {
    GC_ROOT_SAVE(copy_mark, js);
    ant_value_t record = js_arr_get(js, entries, i);
    GC_ROOT_PIN(js, record);
    js_arr_push(js, work, record);
    GC_ROOT_RESTORE(js, copy_mark);
  }
  
  sv_using_array_clear(entries);
  ant_value_t result = sv_dispose_records_sync(
    js, work, js_arr_len(js, work), &completion,
    &has_completion, throw_completion
  );
  
  GC_ROOT_RESTORE(js, root_mark);
  return result;
}

ant_value_t sv_async_dispose_continue(
  ant_t *js,
  ant_value_t state,
  bool rejected,
  ant_value_t reason
);

static inline ant_value_t sv_async_dispose_on_fulfilled(ant_params_t) {
  ant_value_t state = js_func_data(call_func);
  return sv_async_dispose_continue(js, state, false, Ant_Value_Undefined);
}

static inline ant_value_t sv_async_dispose_on_rejected(ant_params_t) {
  ant_value_t state = js_func_data(call_func);
  return sv_async_dispose_continue(js, state, true, nargs > 0 ? args[0] : Ant_Value_Undefined);
}

ant_value_t sv_async_dispose_continue(
  ant_t *js,
  ant_value_t state,
  bool rejected,
  ant_value_t reason
);

static inline ant_value_t sv_using_dispose_async(
  ant_t *js,
  ant_value_t entries,
  ant_value_t completion,
  bool has_completion
) {
  ant_value_t result_promise = js_mkpromise(js);
  if (is_err(result_promise)) return result_promise;

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, result_promise);
  GC_ROOT_PIN(js, completion);

  if (vtype(entries) != kTypeArray) {
    ant_value_t error = Ant_Error_Create(js, JS_ERR_TYPE, "invalid using disposal stack");
    GC_ROOT_PIN(js, error);
    js_reject_promise(js, result_promise, error);
    GC_ROOT_RESTORE(js, root_mark);
    return result_promise;
  }

  GC_ROOT_PIN(js, entries);

  ant_offset_t len = js_arr_len(js, entries);
  ant_value_t work = Ant_Array_Create(js);
  GC_ROOT_PIN(js, work);
  if (is_err(work)) {
    GC_ROOT_RESTORE(js, root_mark);
    return work;
  }

  for (ant_offset_t i = 0; i < len; i++) {
    GC_ROOT_SAVE(copy_mark, js);
    ant_value_t record = js_arr_get(js, entries, i);
    GC_ROOT_PIN(js, record);
    js_arr_push(js, work, record);
    GC_ROOT_RESTORE(js, copy_mark);
  }
  
  sv_using_array_clear(entries);
  ant_value_t state = Ant_Object_CreateBare(js);
  
  GC_ROOT_PIN(js, state);
  if (is_err(state)) {
    GC_ROOT_RESTORE(js, root_mark);
    return state;
  }

  js_set_slot(state, SLOT_ENTRIES, work);
  js_set_slot(state, SLOT_DATA, result_promise);
  js_set_slot(state, SLOT_AUX, completion);
  js_set_slot(state, SLOT_SETTLED, Ant_Value_FromBool(has_completion));
  js_set_slot(state, SLOT_ITER_STATE, Ant_Value_FromNumber((double)js_arr_len(js, work)));

  ant_value_t result = sv_async_dispose_continue(js, state, false, Ant_Value_Undefined);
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

ant_value_t sv_disposal_record_call(ant_t *js, ant_value_t record) {
  ant_value_t kind_v = js_arr_get(js, record, 0);
  ant_value_t value = js_arr_get(js, record, 1);
  ant_value_t method = js_arr_get(js, record, 2);
  
  int kind = vtype(kind_v) == kTypeNumber
    ? (int)Ant_Value_AsNumberUnchecked(kind_v) : -1;

  bool use = kind == SV_DISPOSAL_RECORD_USE || kind == SV_DISPOSAL_RECORD_USE_SYNC;
  ant_value_t this_arg = use ? value : Ant_Value_Undefined;
  ant_value_t arg = value;
  
  ant_value_t *args = kind == SV_DISPOSAL_RECORD_ADOPT ? &arg : NULL;
  int nargs = kind == SV_DISPOSAL_RECORD_ADOPT ? 1 : 0;

  if (!is_callable(method))
    return js_mkerr_typed(js, JS_ERR_TYPE, "disposer is not callable");
  
  return sv_call_value(js, method, this_arg, args, nargs);
}

ant_value_t sv_async_dispose_continue(
  ant_t *js,
  ant_value_t state,
  bool rejected,
  ant_value_t reason
) {
  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, state);
  GC_ROOT_PIN(js, reason);

  ant_value_t entries = js_get_slot(state, SLOT_ENTRIES);
  ant_value_t result_promise = js_get_slot(state, SLOT_DATA);
  ant_value_t completion = js_get_slot(state, SLOT_AUX);

  bool has_completion = js_get_slot(state, SLOT_SETTLED) == Ant_Value_True;
  GC_ROOT_PIN(js, entries);
  GC_ROOT_PIN(js, result_promise);
  GC_ROOT_PIN(js, completion);

  if (rejected) {
    completion = sv_suppress_disposal_error(js, reason, completion, has_completion);
    has_completion = true;
    js_set_slot(state, SLOT_SETTLED, Ant_Value_True);
    GC_ROOT_PIN(js, completion);
    js_set_slot(state, SLOT_AUX, completion);
  }

  ant_value_t idx_v = js_get_slot(state, SLOT_ITER_STATE);
  ant_offset_t idx = vtype(idx_v) == kTypeNumber ? (ant_offset_t)Ant_Value_AsNumberUnchecked(idx_v) : 0;

  while (idx > 0) {
    GC_ROOT_SAVE(iter_mark, js);
    idx--;
    js_set_slot(state, SLOT_ITER_STATE, Ant_Value_FromNumber((double)idx));
    
    ant_value_t record = js_arr_get(js, entries, idx);
    GC_ROOT_PIN(js, record);
    ant_value_t result = sv_disposal_record_call(js, record);
    GC_ROOT_PIN(js, result);
    
    if (is_err(result) || Ant_Exception_Pending(js)) {
      ant_value_t error = js_take_thrown(js, result);
      GC_ROOT_PIN(js, error);

      completion = sv_suppress_disposal_error(js, error, completion, has_completion);
      has_completion = true;

      js_set_slot(state, SLOT_SETTLED, Ant_Value_True);
      js_set_slot(state, SLOT_AUX, completion);
      GC_ROOT_RESTORE(js, iter_mark);

      continue;
    }
    
    bool sync_disposer = js_arr_get(js, record, 0) == Ant_Value_FromNumber((double)SV_DISPOSAL_RECORD_USE_SYNC);
    result = sync_disposer ? Ant_Value_Undefined : js_promise_adopt_thenable(js, result);

    if (vtype(result) == kTypePromise) {
      ant_value_t on_fulfilled = js_heavy_mkfun(js, sv_async_dispose_on_fulfilled, state);
      GC_ROOT_PIN(js, on_fulfilled);

      ant_value_t on_rejected = js_heavy_mkfun(js, sv_async_dispose_on_rejected, state);
      GC_ROOT_PIN(js, on_rejected);

      ant_value_t chained = js_promise_then(js, result, on_fulfilled, on_rejected);
      if (is_err(chained)) {
        ant_value_t error = js_take_thrown(js, chained);
        GC_ROOT_PIN(js, error);
        completion = sv_suppress_disposal_error(js, error, completion, has_completion);
        has_completion = true;

        js_set_slot(state, SLOT_SETTLED, Ant_Value_True);
        js_set_slot(state, SLOT_AUX, completion);
        GC_ROOT_RESTORE(js, iter_mark);

        continue;
      }

      GC_ROOT_RESTORE(js, iter_mark);
      GC_ROOT_RESTORE(js, root_mark);

      return result_promise;
    }

    GC_ROOT_RESTORE(js, iter_mark);
  }

  if (has_completion) js_reject_promise(js, result_promise, completion);
  else js_resolve_promise(js, result_promise, Ant_Value_Undefined);
  GC_ROOT_RESTORE(js, root_mark);

  return result_promise;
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
