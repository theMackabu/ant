#include <compat.h> // IWYU pragma: keep

#include <uv.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "list.h"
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

  eventemitter_emit_error(js, cp->child_obj, error);
  process_report_uncaught_exception_if_pending(js);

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

typedef struct {
  ant_value_t stdio;
  const char *run_entry;
} child_spawn_extra_t;

static ant_value_t child_spawn(
  ant_t *js, ant_value_t command, ant_value_t argv,
  ant_value_t options_arg, const child_spawn_extra_t *extra
) {
  size_t cmd_len;
  char *cmd = js_getstr(js, command, &cmd_len);
  if (cmd && memchr(cmd, '\0', cmd_len))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Child process command cannot contain NUL bytes");
  char *cmd_str = strndup(cmd, cmd_len);
  
  char **spawn_args = NULL;
  int spawn_argc = 0;
  char *cwd = NULL;
  char **env = NULL;
  
  bool use_shell = false;
  bool detached = false;
  bool has_options = is_special_object(options_arg);
  
  if (js_is_array(argv)) spawn_args = child_parse_args(js, argv, &spawn_argc);
  if (spawn_argc < 0) {
    free(cmd_str);
    return Ant_Exception_Current(js);
  }
  
  stdio_spec_t stdio_spec;
  child_stdio_spec_init(&stdio_spec);

  ant_value_t stdio_val = extra ? extra->stdio : has_options ? js_get(js, options_arg, "stdio") : Ant_Value_Undefined;
  ant_value_t stdio_result = child_parse_stdio_option(js, stdio_val, &stdio_spec, true);
  if (is_err(stdio_result)) {
    free(cmd_str);
    child_free_args(spawn_args, spawn_argc);
    return stdio_result;
  }
  
  ant_ipc_mode_t ipc_mode = ANT_IPC_JSON;
  if (has_options && stdio_spec.ipc >= 0) {
    ant_value_t mode_result = Ant_IPC_ParseSerialization(js, js_get(js, options_arg, "serialization"), &ipc_mode);
    if (is_err(mode_result)) {
      free(cmd_str);
      child_free_args(spawn_args, spawn_argc);
      return mode_result;
    }
  }
  
  if (has_options) {
    ant_value_t cwd_val = js_get(js, options_arg, "cwd");
    if (vtype(cwd_val) == kTypeString) {
      size_t cwd_len;
      char *cwd_str = js_getstr(js, cwd_val, &cwd_len);
      cwd = strndup(cwd_str, cwd_len);
    }
    
    ant_value_t shell_val = js_get(js, options_arg, "shell");
    use_shell = !extra && js_truthy(js, shell_val);
    
    ant_value_t detached_val = js_get(js, options_arg, "detached");
    detached = js_truthy(js, detached_val);

    ant_value_t env_val = js_get(js, options_arg, "env");
    env = child_parse_env(js, env_val);
  }

  const char *run_entry = extra ? extra->run_entry : NULL;
  if (stdio_spec.ipc >= 0 || run_entry) {
    if (!env) env = process_env_snapshot(js);
    if (env && stdio_spec.ipc >= 0) {
      char fd_text[16];
      snprintf(fd_text, sizeof(fd_text), "%d", stdio_spec.ipc);
      child_env_set(&env, ANT_IPC_ENV_FD, fd_text);
      child_env_set(&env, ANT_IPC_ENV_MODE, Ant_IPC_ModeName(ipc_mode));
    }
    if (env && run_entry) child_env_set(&env, ANT_INTERNAL_RUN_ENV, run_entry);
  }

  ant_ipc_channel_t *ipc = stdio_spec.ipc >= 0 ? Ant_IPC_Channel_Create(js, ipc_mode) : NULL;
  child_process_t *cp = calloc(1, sizeof(child_process_t));
  if (!cp || (stdio_spec.ipc >= 0 && !ipc)) {
    free(cp);
    Ant_IPC_Channel_Discard(ipc);
    free(cmd_str);
    child_free_args(spawn_args, spawn_argc);
    child_free_env(env);
    if (cwd) free(cwd);
    return Ant_Error_CreateOutOfMemory(js);
  }
  
  cp->js = js;
  cp->use_shell = use_shell;
  cp->cwd = cwd;
  cp->promise = Ant_Value_Undefined;
  cp->exec_callback = Ant_Value_Undefined;
  cp->exec_command = Ant_Value_Undefined;
  cp->exec_spawn_error = Ant_Value_Undefined;
  cp->spawnargs = Ant_Value_Undefined;
  cp->keep_alive = true;
  
  memcpy(cp->stdio_modes, stdio_spec.mode, sizeof(cp->stdio_modes));
  ant_process_stage_init(&cp->process, cp, child_on_process_exit, child_on_process_close);
  
  for (int i = CHILD_STREAM_STDIN; i <= CHILD_STREAM_STDERR; i++) if (stdio_spec.mode[i] == STDIO_PIPE) {
    uv_pipe_t *p = child_pipe(cp, i);
    uv_pipe_init(js->loop, p, 0);
    p->data = cp;
  }
  
  int extra_parent[CHILD_STDIO_MAX];
  int extra_child[CHILD_STDIO_MAX];

  for (int i = 0; i < CHILD_STDIO_MAX; i++) {
    extra_parent[i] = -1;
    extra_child[i] = -1;
  }

#ifndef _WIN32
  for (int i = CHILD_STREAM_STDERR + 1; i < stdio_spec.count; i++) {
    uv_os_sock_t pair[2];
    if (stdio_spec.mode[i] != STDIO_PIPE) continue;
    if (uv_socketpair(SOCK_STREAM, 0, pair, UV_NONBLOCK_PIPE, 0) != 0) continue;
    extra_parent[i] = pair[0];
    extra_child[i] = pair[1];
  }
#endif

  uv_stdio_container_t stdio[CHILD_STDIO_MAX];
  for (int i = 0; i < stdio_spec.count; i++) {
    int source_fd = extra_child[i] >= 0 ? extra_child[i] : child_stdio_spec_source_fd(&stdio_spec, i);
    if (source_fd >= 0) ant_process_stdio_inherit_fd(&stdio[i], source_fd);
    else if (stdio_spec.mode[i] == STDIO_IPC) Ant_IPC_Channel_BindStdio(ipc, &stdio[i]);
    else if (stdio_spec.mode[i] == STDIO_PIPE && i <= CHILD_STREAM_STDERR)
    ant_process_stdio_create_pipe(&stdio[i], (uv_stream_t *)child_pipe(cp, i), i == CHILD_STREAM_STDIN);
    else ant_process_stdio_ignore(&stdio[i]);
  }
  
  char **final_args;
  int final_argc;
  char *shell_cmd = NULL;
  
  if (use_shell) {
    final_args = calloc(4, sizeof(char *));
    final_args[0] = strdup("/bin/sh");
    final_args[1] = strdup("-c");
    
    size_t total_len = cmd_len + 1;
    for (int i = 0; i < spawn_argc; i++) {
      total_len += strlen(spawn_args[i]) + 3;
    }
    shell_cmd = malloc(total_len);
    strcpy(shell_cmd, cmd_str);
    for (int i = 0; i < spawn_argc; i++) {
      strcat(shell_cmd, " ");
      strcat(shell_cmd, spawn_args[i]);
    }
    final_args[2] = shell_cmd;
    final_args[3] = NULL;
    final_argc = 3;
    
    free(cmd_str);
    cmd_str = strdup("/bin/sh");
  } else {
    final_argc = spawn_argc + 1;
    final_args = calloc(final_argc + 1, sizeof(char *));
    final_args[0] = cmd_str;
    for (int i = 0; i < spawn_argc; i++) {
      final_args[i + 1] = spawn_args ? spawn_args[i] : NULL;
    }
    final_args[final_argc] = NULL;
    if (spawn_args) free(spawn_args);
    spawn_args = NULL;
  }
  
  ant_process_spawn_spec_t spec = {
    .loop = js->loop,
    .file = final_args[0],
    .args = final_args,
    .env = env,
    .cwd = cwd,
    .flags = detached ? UV_PROCESS_DETACHED : 0,
    .stdio = stdio,
    .stdio_count = stdio_spec.count,
  };
  
  cp->spawnargs = child_spawnargs_value(js, final_args);
  int r = ant_process_stage_spawn(&cp->process, &spec);
  
  char spawn_file[192];
  snprintf(spawn_file, sizeof(spawn_file), "%s", spec.file ? spec.file : "");

  if (use_shell) {
    free(final_args[0]);
    free(final_args[1]);
    free(shell_cmd);
    free(final_args);
  } else {
    for (int i = 0; i < final_argc; i++) {
      if (final_args[i]) free(final_args[i]);
    } free(final_args);
  }
  
  child_free_args(spawn_args, spawn_argc);
  child_free_env(env);

  for (int i = CHILD_STREAM_STDERR + 1; i < stdio_spec.count; i++) {
    if (extra_child[i] >= 0) child_close_fd(extra_child[i]);
    if (r < 0 && extra_parent[i] >= 0) {
      child_close_fd(extra_parent[i]);
      extra_parent[i] = -1;
    }
  }
  
  if (r < 0) {
    cp->spawn_error = r;
    cp->spawn_file = strdup(spawn_file);
    Ant_IPC_Channel_Discard(ipc);

    for (int i = CHILD_STREAM_STDIN; i <= CHILD_STREAM_STDERR; i++) {
      uv_pipe_t *pipe = child_pipe(cp, i);
      child_mark_closed(cp, i);
      if (child_stdio_is_pipe(cp, i) && pipe) child_close_handle(cp, (uv_handle_t *)pipe);
    }

    Ant_List_Insert(&js->active_children, cp);
    ant_value_t child_obj = child_create_object(js, cp);
    if (is_err(child_obj)) return child_obj;
    if (stdio_spec.count > 3) child_set_stdio_array(js, cp, stdio_spec.count, NULL);
    js_set(js, cp->child_obj, "pid", Ant_Value_Undefined);
    if (stdio_spec.ipc >= 0) Ant_IPC_InstallClosed(js, cp->child_obj);
    child_schedule_spawn_result(js, cp);

    return cp->child_obj;
  }
  
  static const uv_read_cb read_cbs[] = { NULL, child_stream_on_stdout_read, child_stream_on_stderr_read };
  
  for (int i = CHILD_STREAM_STDIN; i <= CHILD_STREAM_STDERR; i++) {
    if (stdio_spec.mode[i] == STDIO_PIPE && read_cbs[i]) {
      uv_read_start((uv_stream_t *)child_pipe(cp, i), child_stream_alloc, read_cbs[i]);
    } else if (stdio_spec.mode[i] != STDIO_PIPE) child_mark_closed(cp, i);
  }
  
  Ant_List_Insert(&js->active_children, cp);
  ant_value_t child_obj = child_create_object(js, cp);
  
  if (is_err(child_obj)) {
    for (int i = CHILD_STREAM_STDERR + 1; i < stdio_spec.count; i++)
      if (extra_parent[i] >= 0) child_close_fd(extra_parent[i]);
    Ant_IPC_Channel_Discard(ipc);
    return child_obj;
  }

  if (stdio_spec.count > 3) child_set_stdio_array(js, cp, stdio_spec.count, extra_parent);
  if (ipc) {
    cp->ipc = ipc;
    Ant_IPC_Channel_Attach(ipc, cp->child_obj, cp, child_ipc_disconnected);
    eventemitter_set_listener_change_hook(js, cp->child_obj, child_listener_change, NULL);
  }
  child_schedule_spawn_result(js, cp);

  return cp->child_obj;
}

ant_value_t child_builtin_spawn(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "spawn() requires a command");
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "Command must be a string");
  ant_value_t argv = nargs >= 2 && js_is_array(args[1]) ? args[1] : Ant_Value_Undefined;
  return child_spawn(js, args[0], argv, child_process_options_arg(args, nargs), NULL);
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
  if (js_truthy(js, exec_argv) && exec_argv != inherited_argv) fork_push_all(js, argv, exec_argv);
  else fork_push_inherited(js, argv, inherited_argv);
  if (!bundled) js_arr_push(js, argv, module_path);
  fork_push_all(js, argv, fork_args);

  ant_value_t stdio = fork_stdio(js, options);
  if (is_err(stdio)) return stdio;

  size_t path_len = 0;
  char *path = js_getstr(js, module_path, &path_len);
  char *run_entry = bundled ? strndup(path, path_len) : NULL;
  if (bundled && !run_entry) return Ant_Error_CreateOutOfMemory(js);

  child_spawn_extra_t extra = { .stdio = stdio, .run_entry = run_entry };
  ant_value_t result = child_spawn(js, exec_path, argv, options, &extra);

  free(run_entry);
  return result;
}
