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

ant_value_t child_builtin_exec(ant_params_t) {
  ant_value_t callback = Ant_Value_Undefined;

  if (nargs < 1) return js_mkerr(js, "exec() requires a command");
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "Command must be a string");
  if (nargs >= 2 && is_callable(args[nargs - 1])) callback = args[nargs - 1];
  
  size_t cmd_len;
  char *cmd = js_getstr(js, args[0], &cmd_len);
  
  if (cmd && memchr(cmd, '\0', cmd_len)) 
    return js_mkerr_typed(js, JS_ERR_TYPE, "Child process command cannot contain NUL bytes");
  
  char *cmd_str = strndup(cmd, cmd_len);
  char *cwd = NULL;
  
  char **env = child_parse_env(
    js, nargs >= 2 && is_special_object(args[1]) 
    ? js_get(js, args[1], "env") : Ant_Value_Undefined
  );
  
  if (nargs >= 2 && is_special_object(args[1])) {
    ant_value_t cwd_val = js_get(js, args[1], "cwd");
    if (vtype(cwd_val) == kTypeString) {
      size_t cwd_len;
      char *cwd_s = js_getstr(js, cwd_val, &cwd_len);
      cwd = strndup(cwd_s, cwd_len);
    }
  }
  
  bool threw = Ant_Exception_Pending(js);
  child_process_t *cp = threw ? NULL : calloc(1, sizeof(child_process_t));
  if (!cp) {
    free(cmd_str);
    free(cwd);
    child_free_env(env);
    return threw ? Ant_Exception_Current(js) : Ant_Error_CreateOutOfMemory(js);
  }
  
  cp->js = js;
  cp->use_shell = true;
  cp->cwd = cwd;
  cp->collect_output = true;
  exec_output_encoding(js, nargs >= 2 ? args[1] : Ant_Value_Undefined, cp->output_encoding);
  cp->promise = Ant_Value_Undefined;
  cp->exec_callback = Ant_Value_Undefined;
  cp->exec_command = Ant_Value_Undefined;
  cp->exec_spawn_error = Ant_Value_Undefined;
  cp->spawnargs = Ant_Value_Undefined;
  cp->keep_alive = true;
  
  cp->stdio_modes[CHILD_STREAM_STDIN] = STDIO_IGNORE;
  cp->stdio_modes[CHILD_STREAM_STDOUT] = STDIO_PIPE;
  cp->stdio_modes[CHILD_STREAM_STDERR] = STDIO_PIPE;
  
  uv_pipe_init(js->loop, &cp->stdout_pipe, 0);
  uv_pipe_init(js->loop, &cp->stderr_pipe, 0);
  
  cp->stdout_pipe.data = cp;
  cp->stderr_pipe.data = cp;
  
  ant_process_stage_init(
    &cp->process, cp, 
    child_on_process_exit, child_on_process_close
  );
  
  cp->stdin_closed = true;
  uv_stdio_container_t stdio[3];
  ant_process_stdio_ignore(&stdio[0]);
  
  ant_process_stdio_create_pipe(&stdio[1], (uv_stream_t *)&cp->stdout_pipe, false);
  ant_process_stdio_create_pipe(&stdio[2], (uv_stream_t *)&cp->stderr_pipe, false);
  
  char *shell_args[4];
  shell_args[0] = "/bin/sh";
  shell_args[1] = "-c";
  shell_args[2] = cmd_str;
  shell_args[3] = NULL;
  
  ant_process_spawn_spec_t spec = {
    .loop = js->loop,
    .file = "/bin/sh",
    .args = shell_args,
    .env = env,
    .cwd = cwd,
    .stdio = stdio,
    .stdio_count = 3,
  };
  
  Ant_List_Insert(&js->active_children, cp);
  if (!is_callable(callback)) cp->promise = js_mkpromise(js);
  
  cp->spawnargs = child_spawnargs_value(js, shell_args);
  int r = ant_process_stage_spawn(&cp->process, &spec);
  free(cmd_str);
  child_free_env(env);
  
  if (r < 0) {
    cp->spawn_error = r;
    cp->spawn_file = strdup("/bin/sh");

    for (int i = CHILD_STREAM_STDIN; i <= CHILD_STREAM_STDERR; i++) {
      uv_pipe_t *pipe = child_pipe(cp, i);
      child_mark_closed(cp, i);
      if (child_stdio_is_pipe(cp, i) && pipe) child_close_handle(cp, (uv_handle_t *)pipe);
    }

    ant_value_t child_obj = child_create_object(js, cp);
    if (is_err(child_obj)) return child_obj;
    js_set(js, cp->child_obj, "pid", Ant_Value_Undefined);

    exec_capture_spawn_error(js, cp);
    if (is_callable(callback)) {
      exec_attach_callback(js, cp, callback, args[0]);
      child_schedule_spawn_result(js, cp);
      return cp->child_obj;
    }

    child_schedule_spawn_result(js, cp);
    return cp->promise;
  }
  
  uv_read_start((uv_stream_t *)&cp->stdout_pipe, child_stream_alloc, child_stream_on_stdout_read);
  uv_read_start((uv_stream_t *)&cp->stderr_pipe, child_stream_alloc, child_stream_on_stderr_read);
  
  ant_value_t child_obj = child_create_object(js, cp);
  if (is_err(child_obj)) return child_obj;

  child_schedule_spawn_result(js, cp);
  if (is_callable(callback)) {
    exec_attach_callback(js, cp, callback, args[0]);
    return cp->child_obj;
  }

  return cp->promise;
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
  
  if (!is_settled && (is_err(call_result) || Ant_Exception_Pending(js))) {
    ant_value_t ex = js_take_thrown(js, call_result);
    js_set_slot(state, SLOT_SETTLED, Ant_Value_True);
    js_reject_promise(js, promise, ex);
  }

  return promise;
}

ant_value_t child_builtin_execFile(ant_params_t) {
  ant_value_t argv = Ant_Value_Undefined;
  ant_value_t options = Ant_Value_Undefined;
  ant_value_t callback = Ant_Value_Undefined;
  
  ant_value_t spawn_args[3];
  ant_value_t child;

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

  spawn_args[0] = args[0];
  spawn_args[1] = argv;
  spawn_args[2] = options;

  child = child_builtin_spawn(js, spawn_args, 3, Ant_Value_Undefined, call_this, call_func);
  child_process_t *spawned = vtype(child) == kTypeObject ? get_child_process(child) : NULL;
  if (!spawned) return child;

  exec_capture_spawn_error(js, spawned);
  if (!is_callable(callback)) return child;

  ant_value_t command = child_process_command_value(js, args[0], argv);
  if (vtype(command) != kTypeString) command = args[0];

  spawned->collect_output = true;
  exec_output_encoding(js, options, spawned->output_encoding);
  exec_attach_callback(js, spawned, callback, command);

  return child;
}
