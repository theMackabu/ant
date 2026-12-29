#include <compat.h> // IWYU pragma: keep

#include <uv.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "list.h"
#include "silver/engine.h"
#include "child_process_internal.h"

static bool child_process_command_append(char **buf, size_t *len, size_t *cap, const char *text, size_t text_len) {
  if (text_len > SIZE_MAX - *len - 1) return false;
  size_t need = *len + text_len + 1;
  
  if (need > *cap) {
    size_t next = *cap > SIZE_MAX / 2 ? need : *cap * 2;
    if (next < need) next = need;
    
    char *grown = realloc(*buf, next);
    if (!grown) return false;
    
    *buf = grown;
    *cap = next;
  }
  
  if (text_len) memcpy(*buf + *len, text, text_len);
  *len += text_len;
  
  return true;
}

ant_value_t child_process_command_value(ant_t *js, ant_value_t file, ant_value_t argv) {
  if (vtype(file) != kTypeString) return Ant_Value_Undefined;

  size_t file_len = 0;
  char *file_text = js_getstr(js, file, &file_len);
  size_t len = 0, cap = file_len + 64;
  
  char *command = malloc(cap);
  bool ok = command && child_process_command_append(&command, &len, &cap, file_text, file_len);

  ant_offset_t argc = js_is_array(argv) ? js_arr_len(js, argv) : 0;
  for (ant_offset_t i = 0; ok && i < argc; i++) {
    ant_value_t arg = js_arr_get(js, argv, i);
    size_t arg_len = 0;
    
    char *arg_text = vtype(arg) == kTypeString ? js_getstr(js, arg, &arg_len) : NULL;
    ok = 
      child_process_command_append(&command, &len, &cap, " ", 1) && 
      child_process_command_append(&command, &len, &cap, arg_text, arg_len);
  }

  ant_value_t result = ok ? js_mkstr(js, command, len) : Ant_Value_Undefined;
  free(command);
  
  return result;
}

static ant_value_t exec_file_close_callback(ant_params_t);
static ant_value_t exec_spawn_error_capture(ant_params_t);

static void exec_output_encoding(ant_t *js, ant_value_t options, char out[SYNC_ENCODING_CAP]) {
  child_sync_output_encoding(js, options, out);
  if (out[0]) return;
  if (is_special_object(options) && !is_undefined(js_get(js, options, "encoding"))) return;
  memcpy(out, "utf8", 5);
}

static void exec_capture_spawn_error(ant_t *js, child_process_t *cp) {
  ant_value_t listener = js_heavy_mkfun(js, exec_spawn_error_capture, cp->child_obj);
  eventemitter_add_listener(js, cp->child_obj, "error", listener, true);
}

static void exec_attach_callback(ant_t *js, child_process_t *cp, ant_value_t callback, ant_value_t command) {
  cp->exec_callback = callback;
  cp->exec_command = command;
  
  eventemitter_add_listener(
    js, cp->child_obj, "close",
    js_heavy_mkfun(js, exec_file_close_callback, cp->child_obj), true
  );
}

static ant_value_t exec_run(
  ant_t *js, ant_value_t command, ant_value_t argv, ant_value_t options,
  ant_value_t callback, const child_spawn_request_t *request
) {
  ant_value_t child = child_spawn(js, command, argv, options, request);
  child_process_t *cp = vtype(child) == kTypeObject ? get_child_process(child) : NULL;
  if (!cp) return child;

  exec_capture_spawn_error(js, cp);
  bool has_callback = is_callable(callback);
  if (!has_callback && request->call == CHILD_CALL_EXEC_FILE) return child;

  cp->collect_output = true;
  exec_output_encoding(js, options, cp->output_encoding);
  if (!has_callback) return cp->promise = js_mkpromise(js);

  ant_value_t shown = child_process_command_value(js, command, argv);
  exec_attach_callback(js, cp, callback, vtype(shown) == kTypeString ? shown : command);
  return child;
}

ant_value_t child_builtin_exec(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "exec() requires a command");
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "Command must be a string");

  ant_value_t stdio = Ant_Array_Create(js);
  js_arr_push(js, stdio, Ant_String_FromLiteral(js, "ignore"));
  js_arr_push(js, stdio, Ant_String_FromLiteral(js, "pipe"));
  js_arr_push(js, stdio, Ant_String_FromLiteral(js, "pipe"));

  return exec_run(
    js, args[0], Ant_Value_Undefined, nargs >= 2 ? args[1] : Ant_Value_Undefined,
    nargs >= 2 ? args[nargs - 1] : Ant_Value_Undefined,
    &(child_spawn_request_t){ .call = CHILD_CALL_EXEC, .stdio = stdio }
  );
}

static ant_value_t exec_spawn_error_capture(ant_params_t) {
  child_process_t *cp = get_child_process(js_func_data(call_func));
  if (cp && nargs > 0) cp->exec_spawn_error = args[0];
  return Ant_Value_Undefined;
}

static ant_value_t exec_command_error(
  ant_t *js, child_process_t *cp, ant_value_t exit_code_val, ant_value_t signal_val
) {
  size_t command_len = 0;
  const char *command = js_getstr(js, cp->exec_command, &command_len);

  ant_value_t error = Ant_Error_CreateFormatted(
    js, JS_ERR_GENERIC, "Command failed: %.*s\n%.*s",
    (int)command_len, command ? command : "", (int)cp->stderr_len, cp->stderr_buf ? cp->stderr_buf : ""
  );
  
  if (!is_object_type(error)) return error;

  js_set(js, error, "code", exit_code_val);
  js_set(js, error, "killed", js_get(js, cp->child_obj, "killed"));
  js_set(js, error, "signal", signal_val);
  js_set(js, error, "cmd", cp->exec_command);

  return error;
}

static ant_value_t exec_file_close_callback(ant_params_t) {
  child_process_t *cp = get_child_process(js_func_data(call_func));
  if (!cp || !is_callable(cp->exec_callback)) return Ant_Value_Undefined;

  ant_value_t exit_code_val = nargs > 0 ? args[0] : Ant_Value_Null;
  ant_value_t signal_val = nargs > 1 ? args[1] : Ant_Value_Null;
  
  ant_value_t cb_args[3] = {
    cp->exec_spawn_error,
    child_sync_make_output(js, cp->stdout_buf, cp->stdout_len, cp->output_encoding),
    child_sync_make_output(js, cp->stderr_buf, cp->stderr_len, cp->output_encoding),
  };

  bool failed =
    (vtype(exit_code_val) == kTypeNumber && Ant_Value_AsNumberUnchecked(exit_code_val) != 0) ||
    vtype(signal_val) == kTypeString;

  if (is_object_type(cb_args[0])) js_set(js, cb_args[0], "cmd", cp->exec_command);
  else cb_args[0] = failed ? exec_command_error(js, cp, exit_code_val, signal_val) : Ant_Value_Null;

  ant_value_t result = sv_vm_call(js->vm, js, cp->exec_callback, Ant_Value_Undefined, cb_args, 3, NULL, Ant_Value_Undefined);
  return is_err(result) ? result : Ant_Value_Undefined;
}

static ant_value_t exec_file_promisify_callback(ant_params_t) {
  ant_value_t state = js_func_data(call_func);
  if (!is_object_type(state)) return Ant_Value_Undefined;

  ant_value_t settled = js_get_slot(state, SLOT_SETTLED);
  if (vtype(settled) == kTypeBool && settled == Ant_Value_True) return Ant_Value_Undefined;
  js_set_slot(state, SLOT_SETTLED, Ant_Value_True);

  ant_value_t promise = js_get_slot(state, SLOT_DATA);
  if (vtype(promise) != kTypePromise) return Ant_Value_Undefined;

  ant_value_t stdout_val = nargs > 1 ? args[1] : js_mkstr(js, "", 0);
  ant_value_t stderr_val = nargs > 2 ? args[2] : js_mkstr(js, "", 0);

  if (nargs > 0 && !is_null(args[0]) && !is_undefined(args[0])) {
    if (is_object_type(args[0])) {
      js_set(js, args[0], "stdout", stdout_val);
      js_set(js, args[0], "stderr", stderr_val);
    }
    js_reject_promise(js, promise, args[0]);
    return Ant_Value_Undefined;
  }

  ant_value_t result = Ant_Object_Create(js);
  js_set(js, result, "stdout", stdout_val);
  js_set(js, result, "stderr", stderr_val);
  js_resolve_promise(js, promise, result);
  
  return Ant_Value_Undefined;
}

ant_value_t child_exec_promisified_call(ant_params_t) {
  ant_value_t original = js_func_data(call_func);
  if (!is_callable(original)) return js_mkerr(js, "exec promisify target is not callable");

  ant_value_t promise = js_mkpromise(js);
  ant_value_t state = Ant_Object_CreateBare(js);
  
  js_set_slot(state, SLOT_DATA, promise);
  js_set_slot(state, SLOT_SETTLED, Ant_Value_False);
  
  ant_value_t callback = js_heavy_mkfun(js, exec_file_promisify_callback, state);
  ant_value_t *call_args = malloc((size_t)(nargs + 1) * sizeof(ant_value_t));
  
  if (!call_args) {
    js_reject_promise(js, promise, Ant_Error_CreateOutOfMemory(js));
    return promise;
  }

  for (int i = 0; i < nargs; i++) call_args[i] = args[i];
  call_args[nargs] = callback;

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, callback);
  GC_ROOT_PIN(js, state);
  
  ant_value_t call_result = sv_vm_call(
    js->vm, js, original, call_this, 
    call_args, nargs + 1, NULL, Ant_Value_Undefined
  );
  
  free(call_args);
  GC_ROOT_RESTORE(js, root_mark);

  ant_value_t settled = js_get_slot(state, SLOT_SETTLED);
  bool is_settled = (vtype(settled) == kTypeBool && settled == Ant_Value_True);
  
  if (!is_settled && is_err(call_result)) return call_result;
  js_set(js, js_as_obj(promise), "child", call_result);
  return promise;
}

ant_value_t child_builtin_execFile(ant_params_t) {
  ant_value_t argv = Ant_Value_Undefined;
  ant_value_t options = Ant_Value_Undefined;
  ant_value_t callback = Ant_Value_Undefined;

  if (nargs < 1) return js_mkerr(js, "execFile() requires a file");
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "File must be a string");

  if (nargs >= 2 && is_callable(args[nargs - 1])) {
    callback = args[nargs - 1];
    nargs--;
  }

  if (nargs >= 2) {
    if (js_is_array(args[1])) {
      argv = args[1];
      if (nargs >= 3 && is_special_object(args[2])) options = args[2];
    } else if (is_special_object(args[1])) options = args[1];
  }

  return exec_run(
    js, args[0], argv, options, callback,
    &(child_spawn_request_t){ .call = CHILD_CALL_EXEC_FILE, .stdio = Ant_Value_Undefined }
  );
}
