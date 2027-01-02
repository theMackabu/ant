#include <compat.h> // IWYU pragma: keep

#include <uv.h>
#include <stdio.h>
#include <stdlib.h>
#include <stddefer.h>
#include <string.h>

#include "list.h"
#include "gc/roots.h"
#include "utils.h"

#include "modules/fs.h"
#include "modules/ipc.h"
#include "modules/microtasks.h"
#include "modules/process.h"
#include "silver/engine.h"
#include "child_process_internal.h"

ant_value_t child_spawnargs_value(ant_t *js, char *const *argv) {
  ant_value_t spawnargs = Ant_Array_Create(js);
  for (int i = 0; argv[i]; i++) js_arr_push(js, spawnargs, js_mkstr(js, argv[i], strlen(argv[i])));
  return spawnargs;
}

static void child_emit_spawn_failure(ant_t *js, child_process_t *cp) {
  const char *file = cp->spawn_file ? cp->spawn_file : "";

  char syscall[224];
  snprintf(syscall, sizeof(syscall), "spawn %s", file);
  ant_value_t error = child_syscall_error(js, cp->spawn_error, syscall, file);
  if (is_object_type(error) && is_object_type(cp->spawnargs)) {
    ant_value_t spawnargs = Ant_Array_Create(js);
    ant_offset_t len = js_arr_len(js, cp->spawnargs);
    for (ant_offset_t i = 1; i < len; i++) js_arr_push(js, spawnargs, js_arr_get(js, cp->spawnargs, i));
    js_set(js, error, "spawnargs", spawnargs);
  }

  eventemitter_report_error(js, cp->child_obj, error);

  cp->exited = true;
  cp->exit_code = cp->spawn_error;
  cp->term_signal = 0;

  if (cp->pending_closes > 0) cp->close_after_handles = true;
  else child_check_completion(cp);
}

static ant_value_t child_spawn_result_cb(ant_params_t) {
  child_process_t *cp = get_child_process(js_func_data(call_func));
  if (!cp) return Ant_Value_Undefined;

  if (cp->spawn_error < 0) child_emit_spawn_failure(js, cp);
  else emit_event(cp, "spawn", NULL, 0);

  return Ant_Value_Undefined;
}

void child_schedule_spawn_result(ant_t *js, child_process_t *cp) {
  queue_next_tick(js, js_heavy_mkfun(js, child_spawn_result_cb, cp->child_obj));
}

static void child_listener_change(
  ant_t *js, ant_value_t target, ant_value_t key,
  ant_offset_t listener_count, void *context
) {
  const char *event = vtype(key) == kTypeString ? js_getstr(js, key, NULL) : NULL;
  if (event && strcmp(event, "message") == 0) Ant_IPC_ListenersChanged(js, target);
}

static void child_ipc_disconnected(void *owner) {
  child_process_t *cp = (child_process_t *)owner;
  if (!cp->exited) cp->ipc_sent = Ant_IPC_Sent_Take(cp->ipc);
  cp->ipc = NULL;
  if (cp->close_emitted) try_free_child(cp);
  else child_check_completion(cp);
}

char **child_build_argv(const child_options_t *options, const char *command, size_t command_len, char *const *args, int count) {
  if (!options->shell) {
    char **argv = calloc((size_t)count + 2, sizeof(char *));
    if (!argv) return NULL;
    argv[0] = options->argv0 ? strdup(options->argv0) : strndup(command, command_len);
    for (int i = 0; i < count; i++) argv[i + 1] = strdup(args[i]);
    return argv;
  }

  size_t len = command_len + 1;
  for (int i = 0; i < count; i++) len += strlen(args[i]) + 1;

  char **argv = calloc(4, sizeof(char *)), *line = malloc(len);
  if (!argv || !line) {
    free(argv);
    free(line);
    return NULL;
  }

  char *end = line + command_len;
  memcpy(line, command, command_len);
  for (int i = 0; i < count; i++) end += sprintf(end, " %s", args[i]);
  *end = '\0';

  argv[0] = strdup(options->argv0 ? options->argv0 : options->shell);
  argv[1] = strdup("-c");
  argv[2] = line;
  return argv;
}

static bool child_reports_spawn_error(int code) {
  return code == UV_ENOENT || code == UV_EACCES || code == UV_EAGAIN || code == UV_EMFILE || code == UV_ENFILE;
}

ant_value_t child_spawn(
  ant_t *js, ant_value_t command, ant_value_t argv,
  ant_value_t options_arg, const child_spawn_request_t *request
) {
  size_t cmd_len;
  char *cmd = Ant_String_ToUTF8(js, &command, &cmd_len);
  
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, command);
  
  if (cmd && memchr(cmd, '\0', cmd_len))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Child process command cannot contain NUL bytes");

  int spawn_argc = 0;
  char **spawn_args = js_is_array(argv) ? child_parse_args(js, argv, &spawn_argc) : NULL;
  if (spawn_argc < 0) return Ant_Exception_Current(js);
  defer child_free_args(spawn_args, spawn_argc);

  stdio_spec_t stdio_spec;
  child_stdio_spec_init(&stdio_spec);
  defer child_stdio_spec_free(&stdio_spec);

  ant_value_t stdio_val = request->stdio;
  GC_ROOT_PIN(js, stdio_val);

  child_options_t options;
  ant_value_t parsed = child_parse_options(js, options_arg, request->call, &options);
  defer child_options_free(&options);
  if (is_err(parsed)) return parsed;

  GC_ROOT_PIN(js, options.signal);
  bool has_options = is_special_object(options_arg);
  if (is_undefined(stdio_val) && has_options) stdio_val = js_get(js, options_arg, "stdio");
  ant_value_t stdio_result = child_parse_stdio_option(js, stdio_val, &stdio_spec, true);
  if (is_err(stdio_result)) return stdio_result;
  
  ant_ipc_mode_t ipc_mode = ANT_IPC_JSON;
  if (has_options && stdio_spec.ipc >= 0) {
    ant_value_t mode_result = Ant_IPC_ParseSerialization(js, js_get(js, options_arg, "serialization"), &ipc_mode);
    if (is_err(mode_result)) return mode_result;
  }

  const char *run_entry = request->run_entry;
  if (stdio_spec.ipc >= 0 || run_entry) {
    if (!options.env) options.env = process_env_snapshot(js);
    if (options.env && stdio_spec.ipc >= 0) {
      char fd_text[16];
      snprintf(fd_text, sizeof(fd_text), "%d", stdio_spec.ipc);
      child_env_set(&options.env, ANT_IPC_ENV_FD, fd_text);
      child_env_set(&options.env, ANT_IPC_ENV_MODE, Ant_IPC_ModeName(ipc_mode));
    }
    if (options.env && run_entry) child_env_set(&options.env, ANT_INTERNAL_RUN_ENV, run_entry);
  }

  char *file = options.shell ? strdup(options.shell) : strndup(cmd, cmd_len);
  defer free(file);

  char **final_args = child_build_argv(&options, cmd, cmd_len, spawn_args, spawn_argc);
  defer child_free_env(final_args);

  ant_ipc_channel_t *ipc = stdio_spec.ipc >= 0 ? Ant_IPC_Channel_Create(js, ipc_mode) : NULL;
  child_process_t *cp = calloc(1, sizeof(child_process_t));
  uv_stdio_container_t *stdio = calloc((size_t)stdio_spec.count, sizeof(*stdio));
  defer free(stdio);

  if (!cp || !stdio || !file || !final_args || (stdio_spec.ipc >= 0 && !ipc)) {
    free(cp);
    Ant_IPC_Channel_Discard(ipc);
    return Ant_Error_CreateOutOfMemory(js);
  }
  
  cp->js = js;
  cp->promise = Ant_Value_Undefined;
  cp->exec_callback = Ant_Value_Undefined;
  cp->exec_command = Ant_Value_Undefined;
  cp->exec_spawn_error = Ant_Value_Undefined;
  cp->spawnargs = Ant_Value_Undefined;
  cp->abort_signal = Ant_Value_Undefined;
  cp->abort_listener = Ant_Value_Undefined;
  cp->keep_alive = true;
  
  for (int i = 0; i < CHILD_STDIO_STANDARD; i++) cp->stdio_modes[i] = stdio_spec.standard[i].mode;
  ant_process_stage_init(&cp->process, cp, child_on_process_exit, child_on_process_close);
  
  for (int i = CHILD_STREAM_STDIN; i <= CHILD_STREAM_STDERR; i++) if (child_stdio_is_pipe(cp, i)) {
    uv_pipe_t *p = child_pipe(cp, i);
    uv_pipe_init(js->loop, p, 0);
    p->data = cp;
  }
  
#ifndef _WIN32
  for (int i = CHILD_STDIO_STANDARD; i < stdio_spec.count; i++) {
    stdio_slot_t *slot = child_stdio_slot(&stdio_spec, i);
    uv_os_sock_t pair[2];
    if (slot->mode != STDIO_PIPE) continue;
    if (uv_socketpair(SOCK_STREAM, 0, pair, UV_NONBLOCK_PIPE, 0) != 0) continue;
    slot->parent_fd = pair[0];
    slot->fd = pair[1];
  }
#endif

  for (int i = 0; i < stdio_spec.count; i++) {
    int source_fd = child_stdio_source_fd(&stdio_spec, i);
    if (source_fd >= 0) ant_process_stdio_inherit_fd(&stdio[i], source_fd);
    else if (i == stdio_spec.ipc) Ant_IPC_Channel_BindStdio(ipc, &stdio[i]);
    else if (i < CHILD_STDIO_STANDARD && child_stdio_is_pipe(cp, i))
    ant_process_stdio_create_pipe(&stdio[i], (uv_stream_t *)child_pipe(cp, i), i == CHILD_STREAM_STDIN);
    else ant_process_stdio_ignore(&stdio[i]);
  }
  
  ant_process_spawn_spec_t spec = {
    .loop = js->loop,
    .file = file,
    .args = final_args,
    .env = options.env,
    .cwd = options.cwd,
    .flags = options.flags,
    .uid = options.uid,
    .gid = options.gid,
    .stdio = stdio,
    .stdio_count = stdio_spec.count,
  };
  
  cp->spawnargs = child_spawnargs_value(js, final_args);
  int r = ant_process_stage_spawn(&cp->process, &spec);

  if (r < 0 && !child_reports_spawn_error(r)) {
    Ant_IPC_Channel_Discard(ipc);
    Ant_List_Insert(&js->active_children, cp);
    child_discard(cp);
    return js_throw(js, child_syscall_error(js, r, "spawn", NULL));
  }

  if (r < 0) {
    cp->spawn_error = r;
    cp->spawn_file = strdup(file);
    Ant_IPC_Channel_Discard(ipc);

    for (int i = CHILD_STREAM_STDIN; i <= CHILD_STREAM_STDERR; i++) {
      uv_pipe_t *pipe = child_pipe(cp, i);
      child_mark_closed(cp, i);
      if (child_stdio_is_pipe(cp, i) && pipe) child_close_handle(cp, (uv_handle_t *)pipe);
    }

    Ant_List_Insert(&js->active_children, cp);
    ant_value_t child_obj = child_create_object(js, cp);
    if (is_err(child_obj)) return child_obj;
    child_stdio_close_pairs(&stdio_spec);
    if (stdio_spec.count > CHILD_STDIO_STANDARD) child_set_stdio_array(js, cp, &stdio_spec);
    js_set(js, cp->child_obj, "pid", Ant_Value_Undefined);
    if (stdio_spec.ipc >= 0) Ant_IPC_InstallClosed(js, cp->child_obj);
    child_schedule_spawn_result(js, cp);

    return cp->child_obj;
  }
  
  static const uv_read_cb read_cbs[] = { NULL, child_stream_on_stdout_read, child_stream_on_stderr_read };
  
  for (int i = CHILD_STREAM_STDIN; i <= CHILD_STREAM_STDERR; i++) {
    if (child_stdio_is_pipe(cp, i) && read_cbs[i]) {
      uv_read_start((uv_stream_t *)child_pipe(cp, i), child_stream_alloc, read_cbs[i]);
    } else if (!child_stdio_is_pipe(cp, i)) child_mark_closed(cp, i);
  }
  
  Ant_List_Insert(&js->active_children, cp);
  ant_value_t child_obj = child_create_object(js, cp);
  
  if (is_err(child_obj)) {
    Ant_IPC_Channel_Discard(ipc);
    return child_obj;
  }

  if (stdio_spec.count > CHILD_STDIO_STANDARD) child_set_stdio_array(js, cp, &stdio_spec);
  if (ipc) {
    cp->ipc = ipc;
    Ant_IPC_Channel_Attach(ipc, cp->child_obj, cp, child_ipc_disconnected);
    eventemitter_set_listener_change_hook(js, cp->child_obj, child_listener_change, NULL);
  }
  child_schedule_spawn_result(js, cp);
  child_limits_start(cp, &options);

  return cp->child_obj;
}

ant_value_t child_builtin_spawn(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "spawn() requires a command");
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "Command must be a string");
  ant_value_t argv = nargs >= 2 && js_is_array(args[1]) ? args[1] : Ant_Value_Undefined;
  return child_spawn(
    js, args[0], argv, child_process_options_arg(args, nargs),
    &(child_spawn_request_t){ .call = CHILD_CALL_SPAWN, .stdio = Ant_Value_Undefined }
  );
}

static void fork_push_all(ant_t *js, ant_value_t out, ant_value_t arr) {
  if (!js_is_array(arr)) return;
  ant_offset_t len = js_arr_len(js, arr);
  for (ant_offset_t i = 0; i < len; i++) js_arr_push(js, out, js_arr_get(js, arr, i));
}

static bool fork_eval_args_at(ant_t *js, ant_value_t exec_argv, ant_offset_t index) {
  for (int i = 0; i < js->runtime.eval_argc; i++) {
    ant_value_t entry = js_arr_get(js, exec_argv, index + (ant_offset_t)i);
    const char *arg = vtype(entry) == kTypeString ? js_getstr(js, entry, NULL) : NULL;
    if (!arg || strcmp(arg, js->runtime.eval_argv[i]) != 0) return false;
  }
  return true;
}

static ant_offset_t fork_find_eval_args(ant_t *js, ant_value_t exec_argv, ant_offset_t len) {
  ant_offset_t count = (ant_offset_t)js->runtime.eval_argc;
  if (count == 0 || len < count) return len;

  for (ant_offset_t i = len - count + 1; i-- > 0;)
    if (fork_eval_args_at(js, exec_argv, i)) return i;
  return len;
}

static void fork_push_inherited(ant_t *js, ant_value_t out, ant_value_t exec_argv) {
  ant_offset_t len = js_is_array(exec_argv) ? js_arr_len(js, exec_argv) : 0;
  ant_offset_t skip = fork_find_eval_args(js, exec_argv, len);
  ant_offset_t skip_end = skip + (ant_offset_t)js->runtime.eval_argc;

  for (ant_offset_t i = 0; i < len; i++)
    if (i < skip || i >= skip_end) js_arr_push(js, out, js_arr_get(js, exec_argv, i));
}

static bool fork_stdio_has_ipc(ant_t *js, ant_value_t stdio) {
  ant_offset_t len = js_arr_len(js, stdio);
  for (ant_offset_t i = 0; i < len; i++) {
    ant_value_t entry = js_arr_get(js, stdio, i);
    const char *str = vtype(entry) == kTypeString ? js_getstr(js, entry, NULL) : NULL;
    if (str && strcmp(str, "ipc") == 0) return true;
  }
  return false;
}

static ant_value_t fork_stdio(ant_t *js, ant_value_t options) {
  ant_value_t stdio = is_undefined(options) ? Ant_Value_Undefined : js_get(js, options, "stdio");

  if (js_is_array(stdio)) {
    if (fork_stdio_has_ipc(js, stdio)) return stdio;
    return js_mkerr_code(
      js, JS_ERR_GENERIC, "ERR_CHILD_PROCESS_IPC_REQUIRED",
      "Forked processes must have an IPC channel, missing value 'ipc' in options.stdio"
    );
  }

  ant_value_t mode = stdio;
  if (vtype(stdio) == kTypeString) {
    const char *str = js_getstr(js, stdio, NULL);
    if (!str || (strcmp(str, "pipe") && strcmp(str, "overlapped") && strcmp(str, "ignore") && strcmp(str, "inherit")))
      return Ant_Error_CreateInvalidArgValue(js, "stdio", NULL, stdio);
  } else {
    bool silent = !is_undefined(options) && js_truthy(js, js_get(js, options, "silent"));
    mode = silent ? js_mkstr(js, "pipe", 4) : js_mkstr(js, "inherit", 7);
  }

  ant_value_t out = Ant_Array_Create(js);
  for (int i = 0; i < 3; i++) js_arr_push(js, out, mode);
  js_arr_push(js, out, js_mkstr(js, "ipc", 3));
  return out;
}

ant_value_t child_builtin_fork(ant_params_t) {
  ant_value_t module_path = nargs > 0 ? args[0] : Ant_Value_Undefined;
  ant_value_t fork_args = nargs > 1 ? args[1] : Ant_Value_Undefined;
  ant_value_t options = nargs > 2 ? args[2] : Ant_Value_Undefined;

  ant_value_t path_value = Ant_FS_CoercePath(js, module_path);
  if (is_err(path_value)) return path_value;
  if (is_undefined(path_value))
    return Ant_Error_CreateInvalidArgType(js, "modulePath", "of type string or an instance of Buffer or URL", module_path);
  module_path = path_value;

  if (is_undefined(fork_args) || is_null(fork_args)) fork_args = Ant_Value_Undefined;
  else if (js_typeof_is(fork_args, kTypeObject) && !js_is_array(fork_args)) {
    options = fork_args;
    fork_args = Ant_Value_Undefined;
  } else if (!js_is_array(fork_args))
    return Ant_Error_CreateInvalidArgType(js, "args", "an instance of Array", fork_args);

  if (is_null(options)) options = Ant_Value_Undefined;
  if (!is_undefined(options) && (vtype(options) != kTypeObject || is_callable(options)))
    return Ant_Error_CreateInvalidArgType(js, "options", "of type object", options);

  ant_value_t exec_path = is_undefined(options) ? Ant_Value_Undefined : js_get(js, options, "execPath");
  bool bundled = !js_truthy(js, exec_path) && js_esm_bundle_active(js);

  if (!js_truthy(js, exec_path)) {
    char exe_path[1024];
    if (ant_get_exe_path(exe_path, sizeof(exe_path), js->runtime.argc, js->runtime.argv) != 0)
      return js_mkerr(js, "Failed to get executable path");
    exec_path = js_mkstr(js, exe_path, strlen(exe_path));
  } else if (vtype(exec_path) != kTypeString)
    return Ant_Error_CreateInvalidArgType(js, "options.execPath", "of type string", exec_path);

  ant_value_t exec_argv = is_undefined(options) ? Ant_Value_Undefined : js_get(js, options, "execArgv");
  ant_value_t inherited_argv = js_get(js, js_get(js, js_glob(js), "process"), "execArgv");

  ant_value_t argv = Ant_Array_Create(js);
  if (!bundled) {
    if (js_truthy(js, exec_argv) && exec_argv != inherited_argv) fork_push_all(js, argv, exec_argv);
    else fork_push_inherited(js, argv, inherited_argv);
    js_arr_push(js, argv, module_path);
  }
  
  fork_push_all(js, argv, fork_args);
  ant_value_t stdio = fork_stdio(js, options);
  if (is_err(stdio)) return stdio;

  size_t path_len = 0;
  char *path = js_getstr(js, module_path, &path_len);
  char *run_entry = bundled ? strndup(path, path_len) : NULL;
  if (bundled && !run_entry) return Ant_Error_CreateOutOfMemory(js);

  child_spawn_request_t request = { .call = CHILD_CALL_FORK, .stdio = stdio, .run_entry = run_entry };
  ant_value_t result = child_spawn(js, exec_path, argv, options, &request);

  free(run_entry);
  return result;
}
