#include "interrupt.h"
#include "errors.h"

ant_value_t js_interrupt_raise(ant_t *js) {
  js->terminating = true;
  
  ant_value_t error = js_take_thrown(js, js->gc.heap_limit_hit
    ? js_mkerr_code(js, JS_ERR_RANGE, "ERR_HEAP_LIMIT_EXCEEDED", "Heap limit exceeded")
    : js_mkerr_code(js, JS_ERR_GENERIC, "ERR_SCRIPT_EXECUTION_INTERRUPTED", "Script execution interrupted"));
  if (is_object_type(error)) js_set_slot(error, SLOT_VM_TERMINATION, Ant_Value_True);
  
  return js_throw(js, error);
}

bool js_is_termination(ant_value_t value) {
  return is_object_type(value) && js_get_slot(value, SLOT_VM_TERMINATION) == Ant_Value_True;
}

bool js_termination_pending(ant_t *js) {
  return Ant_Exception_Pending(js) && js_is_termination(Ant_Exception_Value(js, Ant_Exception_Peek(js)));
}
