#include <stdlib.h>
#include <string.h>

#include "errors.h"
#include "interrupt.h"
#include "internal.h"

#include "gc.h"
#include "gc/roots.h"

#include "silver/vm.h"
#include "silver/engine.h"
#include "silver/stack_trace.h"

bool Ant_Exception_Pending(ant_t *js) {
  return js && js->exception != Ant_Value_Undefined;
}

ant_value_t Ant_Exception_Peek(ant_t *js) {
  return Ant_Exception_Pending(js) ? js->exception : Ant_Value_Undefined;
}

ant_value_t Ant_Exception_Current(ant_t *js) {
  if (Ant_Exception_Pending(js)) return js->exception;
  return js && is_err(js->exception_oom) ? js->exception_oom : mkval(kTypeError, 0);
}

static inline void exception_forget_context(ant_t *js, ant_value_t next) {
  if (__builtin_expect(js->uncaught_error == Ant_Value_Undefined, 1) || js->uncaught_error == next) return;
  js->uncaught_context = Ant_Value_Undefined;
  js->uncaught_error = Ant_Value_Undefined;
}

void Ant_Exception_Set(ant_t *js, ant_value_t completion) {
  exception_forget_context(js, completion);
  js->exception = is_err(completion) ? completion : Ant_Value_Undefined;
}

void Ant_Exception_Clear(ant_t *js) {
  exception_forget_context(js, Ant_Value_Undefined);
  js->exception = Ant_Value_Undefined;
}

static ant_object_t *exception_record(ant_t *js, ant_value_t completion) {
  if (!is_err(completion)) return NULL;
  if (!vdata(completion)) completion = js ? js->exception_oom : Ant_Value_Undefined;
  if (!is_err(completion) || vdata(completion) < 2) return NULL;
  ant_object_t *record = js_obj_ptr(js_as_obj(completion));
  return record && record->type_tag == kTypeError ? record : NULL;
}

ant_value_t Ant_Exception_Value(ant_t *js, ant_value_t completion) {
  ant_object_t *record = exception_record(js, completion);
  return record ? record->u.exception.value : is_err(completion) ? Ant_Value_Undefined : completion;
}

ant_value_t Ant_Exception_DiagnosticRecord(ant_t *js, ant_value_t completion) {
  ant_object_t *record = exception_record(js, completion);
  if (record && js_is_error_record(record->u.exception.stack)) return record->u.exception.stack;
  ant_value_t value = Ant_Exception_Value(js, completion);
  if (!is_object_type(value)) return Ant_Value_Undefined;
  ant_value_t saved = js_get_slot(value, SLOT_ERROR_DIAGNOSTICS);
  return js_is_error_record(saved) ? saved : js_get_slot(value, SLOT_ERROR_STACK);
}

ant_value_t Ant_Exception_Stack(ant_t *js, ant_value_t completion) {
  ant_object_t *record = exception_record(js, completion);
  if (!record) return Ant_Value_Undefined;
  
  ant_value_t stack = record->u.exception.stack;
  ant_value_t value = record->u.exception.value;
  bool lazy_record = js_is_error_record(stack);
  
  bool lazy_value = 
    !lazy_record && vtype(stack) != kTypeString && is_object_type(value) && 
    js_is_error_record(js_get_slot(value, SLOT_ERROR_STACK));
    
  if (!lazy_record && !lazy_value) return stack;
  GC_ROOT_SCOPE(root_mark, js);
  
  ant_value_t previous = Ant_Exception_Peek(js);
  GC_ROOT_PIN(js, previous);
  GC_ROOT_PIN(js, completion);
  
  Ant_Exception_Clear(js);
  
  stack = lazy_record
    ? js_error_record_throw_text(js, value, stack)
    : js_error_stack_value(js, value);
  if (vtype(stack) != kTypeString) stack = Ant_Value_Undefined;
  
  if (lazy_record) {
    record->u.exception.stack = stack;
    gc_write_barrier(js, record, stack);
  }
  
  Ant_Exception_Set(js, previous);
  
  return stack;
}

ant_value_t Ant_Exception_Raise(ant_t *js, ant_value_t value, ant_value_t stack) {
  ant_value_t completion = Ant_Exception_CreateRecord(js, value, stack);
  Ant_Exception_Set(js, completion);

  if (js->async_context_dirty && js->async_scopes == 0) {
    js->uncaught_context = js->async_context;
    js->uncaught_error = completion;
  }

  return completion;
}

ant_value_t js_take_thrown(ant_t *js, ant_value_t fallback) {
  ant_value_t completion = is_err(fallback) ? fallback : Ant_Exception_Peek(js);
  if (!is_err(completion)) return fallback;
  ant_value_t value = Ant_Exception_Value(js, completion);
  if (js->exception == completion) Ant_Exception_Clear(js);
  return value;
}

ant_value_t Ant_Error_ConsumeMarker(ant_t *js, ant_value_t value) {
  return is_err(value) ? js_take_thrown(js, value) : value;
}

ant_value_t Ant_Error_CallCallback(ant_t *js, ant_value_t callback, ant_value_t this_value, ant_args_t) {
  if (nargs < 1 || !is_err(args[0]))
    return sv_vm_call(js->vm, js, callback, this_value, args, nargs, NULL, Ant_Value_Undefined);

  ant_value_t inline_args[8];
  ant_value_t *call_args = nargs <= 8 ? inline_args : malloc((size_t)nargs * sizeof(*call_args));

  if (!call_args) return js_mkerr(js, "out of memory invoking error callback");
  memcpy(call_args, args, (size_t)nargs * sizeof(*call_args));

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, callback);
  GC_ROOT_PIN(js, this_value);
  for (int i = 0; i < nargs; i++) GC_ROOT_PIN(js, call_args[i]);

  call_args[0] = Ant_Error_ConsumeMarker(js, call_args[0]);
  ant_value_t result = sv_vm_call(js->vm, js, callback, this_value, call_args, nargs, NULL, Ant_Value_Undefined);

  GC_ROOT_RESTORE(js, root_mark);
  if (call_args != inline_args) free(call_args);

  return result;
}

bool print_uncaught_throw(ant_t *js) {
  if (!Ant_Exception_Pending(js)) return false;
  
  if (js_termination_pending(js)) {
    js_take_thrown(js, Ant_Value_Undefined);
    return true;
  }
  
  print_error_value(js, Ant_Exception_Value(js, Ant_Exception_Peek(js)), Ant_Exception_Stack(js, Ant_Exception_Peek(js)), NULL);
  js_take_thrown(js, Ant_Value_Undefined);
  
  return true;
}

bool print_unhandled_promise_rejection(ant_t *js, ant_value_t value) {
  print_error_value(js, value, Ant_Value_Undefined, "Uncaught (in promise) ");
  return true;
}

ant_value_t Ant_Exception_CreateRecord(ant_t *js, ant_value_t value, ant_value_t stack) {
  GC_ROOT_SCOPE(mark, js);
  GC_ROOT_PIN(js, value);
  GC_ROOT_PIN(js, stack);

  ant_object_t *record = obj_alloc(js, kTypeError, 0);
  if (record) {
    record->u.exception.value = value;
    record->u.exception.stack = stack;
  }

  return record ? mkref(kTypeError, record)
    : is_err(js->exception_oom)
    ? js->exception_oom : mkval(kTypeError, 0);
}
