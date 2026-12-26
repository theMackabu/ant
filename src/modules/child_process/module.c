#include <compat.h> // IWYU pragma: keep

#include <uv.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include <signal.h>
#endif

#include "list.h"
#include "gc/modules.h"

#include "modules/async_context.h"
#include "modules/net.h"
#include "modules/ipc.h"
#include "modules/process.h"
#include "modules/child_process.h"
#include "child_process_internal.h"

static void free_child_process(child_process_t *cp) {
  if (!cp) return;

  if (vtype(cp->child_obj) == kTypeObject) {
    js_set_slot(cp->child_obj, SLOT_DATA, Ant_Value_Undefined);
    js_clear_native(cp->child_obj, CHILD_PROCESS_NATIVE_TAG);
  }
  
  for (int i = CHILD_STREAM_STDIN; i <= CHILD_STREAM_STDERR; i++) {
    ant_value_t obj = child_stream_obj(cp, i);
    if (vtype(obj) != kTypeObject) continue;
    js_set_slot(obj, SLOT_DATA, Ant_Value_Undefined);
    js_clear_native(obj, CHILD_STREAM_NATIVE_TAG);
  }
  
  if (cp->stdout_buf) free(cp->stdout_buf);
  if (cp->stderr_buf) free(cp->stderr_buf);
  if (cp->cwd) free(cp->cwd);
  if (cp->spawn_file) free(cp->spawn_file);
  if (cp->stdin_ctx) free(cp->stdin_ctx);
  if (cp->stdout_ctx) free(cp->stdout_ctx);
  if (cp->stderr_ctx) free(cp->stderr_ctx);
  
  free(cp);
}

void try_free_child(child_process_t *cp) {
  if (!cp) return;

  if (cp->exited && cp->stdout_closed && cp->stderr_closed && !cp->ipc &&
    (!cp->process.handle_open || cp->process.closed) &&
    cp->pending_closes == 0 && !cp->pending_writes) {
    Ant_List_Remove(cp);
    free_child_process(cp);
  }
}

static ant_value_t child_signal_value(ant_t *js, int signal) {
  const char *name;
  if (signal == 0) return Ant_Value_Null;

  name = process_signal_name(signal);
  return name ? js_mkstr(js, name, strlen(name)) : Ant_Value_Null;
}

static ant_value_t child_exit_code_value(child_process_t *cp) {
  return cp->term_signal
    ? Ant_Value_Null
    : Ant_Value_FromNumber((double)cp->exit_code);
}

static void child_complete(child_process_t *cp, bool in_exit_callback) {
  if (cp->exited && cp->stdout_closed && cp->stderr_closed && !cp->ipc && !cp->close_emitted) {
    cp->close_emitted = true;
    
    ant_value_t exit_code_val = child_exit_code_value(cp);
    ant_value_t signal_val = child_signal_value(cp->js, cp->term_signal);

    js_set(cp->js, cp->child_obj, "exitCode", exit_code_val);
    js_set(cp->js, cp->child_obj, "signalCode", signal_val);
    
    ant_value_t close_args[2] = { exit_code_val, signal_val };
    if (in_exit_callback) eventemitter_emit_in_context(cp->js, cp->child_obj, "close", close_args, 2);
    else emit_event(cp, "close", close_args, 2);
    
    if (vtype(cp->promise) != kTypeUndefined) {
      ant_value_t stdout_val = child_sync_make_output(cp->js, cp->stdout_buf, cp->stdout_len, cp->output_encoding);
      ant_value_t stderr_val = child_sync_make_output(cp->js, cp->stderr_buf, cp->stderr_len, cp->output_encoding);
      ant_value_t result = Ant_Object_CreateBare(cp->js);
      
      js_set(cp->js, result, "stdout", stdout_val);
      js_set(cp->js, result, "stderr", stderr_val);
      js_set(cp->js, result, "exitCode", exit_code_val);
      js_set(cp->js, result, "signalCode", signal_val);
      
      if (cp->exit_code != 0 || cp->term_signal != 0) {
        char err_msg[256];

        if (cp->term_signal != 0) {
          const char *signal_name = process_signal_name(cp->term_signal);
          snprintf(
            err_msg, sizeof(err_msg), "Command failed with signal %s",
            signal_name ? signal_name : "unknown"
          );
        } else snprintf(
          err_msg, sizeof(err_msg), "Command failed with exit code %lld",
          (long long)cp->exit_code
        );
        
        js_reject_promise(
          cp->js, cp->promise,
          js_mkstr(cp->js, err_msg, strlen(err_msg))
        );
      } else js_resolve_promise(cp->js, cp->promise, result);
    }
    
    try_free_child(cp);
  }
}

void child_check_completion(child_process_t *cp) {
  child_complete(cp, false);
}

ant_value_t child_syscall_error(ant_t *js, int uv_code, const char *syscall, const char *path) {
  const char *code = uv_err_name(uv_code);

  char message[256];
  snprintf(message, sizeof(message), "%s %s", syscall, code);

  ant_value_t error = Ant_Error_Create(js, JS_ERR_GENERIC, message);
  if (!is_object_type(error)) return error;

  js_set(js, error, "errno", Ant_Value_FromNumber((double)uv_code));
  js_set(js, error, "code", js_mkstr(js, code, strlen(code)));
  js_set(js, error, "syscall", js_mkstr(js, syscall, strlen(syscall)));
  if (path) js_set(js, error, "path", js_mkstr(js, path, strlen(path)));

  return error;
}

static void on_handle_close(uv_handle_t *handle) {
  child_process_t *cp = (child_process_t *)handle->data;
  if (!cp) return;
  cp->pending_closes--;

  if (cp->pending_closes == 0 && cp->close_after_handles) {
    cp->close_after_handles = false;
    child_check_completion(cp);
  } else try_free_child(cp);
}

void child_close_handle(child_process_t *cp, uv_handle_t *handle) {
  if (!cp || !handle || uv_is_closing(handle)) return;
  cp->pending_closes++;
  uv_close(handle, on_handle_close);
}

void child_on_process_exit(
  ant_process_stage_t *process, int64_t exit_status, int term_signal
) {
  child_process_t *cp = process ? process->owner : NULL;
  if (!cp) return;
  cp->exit_code = exit_status;
  cp->term_signal = term_signal;
  cp->exited = true;
  
  Ant_IPC_Channel_ForgetSent(cp->ipc);
  Ant_IPC_Sent_Release(cp->ipc_sent);
  cp->ipc_sent = NULL;

  ant_value_t exit_code_val = child_exit_code_value(cp);
  ant_value_t signal_val = child_signal_value(cp->js, term_signal);
  js_set(cp->js, cp->child_obj, "exitCode", exit_code_val);
  js_set(cp->js, cp->child_obj, "signalCode", signal_val);

  ant_t *js = cp->js;
  ant_async_scope_t scope;
  bool entered = Ant_AsyncContext_EnterResource(js, &scope, cp->child_obj);

  ant_value_t exit_args[2] = { exit_code_val, signal_val };
  eventemitter_emit_in_context(js, cp->child_obj, "exit", exit_args, 2);

  close_child_pipe(cp, CHILD_STREAM_STDIN, false);
  
  child_complete(cp, true);
  if (entered) Ant_AsyncContext_LeaveHost(js, &scope);
}

void child_on_process_close(ant_process_stage_t *process) {
  child_process_t *cp = process ? process->owner : NULL;
  if (cp) try_free_child(cp);
}

static ant_value_t child_kill(ant_params_t) {
  
  child_process_t *cp = get_child_process(call_this);
  if (!cp) return Ant_Value_False;
  if (cp->exited) return Ant_Value_False;
  
  int sig = SIGTERM;
  if (nargs > 0) {
    if (vtype(args[0]) == kTypeNumber) {
      sig = (int)Ant_Value_AsNumberUnchecked(args[0]);
    } else if (vtype(args[0]) == kTypeString) {
      size_t sig_len;
      char *sig_str = js_getstr(js, args[0], &sig_len);
      if (sig_len == 7 && strncmp(sig_str, "SIGTERM", 7) == 0) sig = SIGTERM;
      else if (sig_len == 7 && strncmp(sig_str, "SIGKILL", 7) == 0) sig = SIGKILL;
      else if (sig_len == 6 && strncmp(sig_str, "SIGINT", 6) == 0) sig = SIGINT;
      else if (sig_len == 6 && strncmp(sig_str, "SIGHUP", 6) == 0) sig = SIGHUP;
      else if (sig_len == 7 && strncmp(sig_str, "SIGQUIT", 7) == 0) sig = SIGQUIT;
    }
  }
  
  int result = ant_process_stage_kill(&cp->process, sig);
  if (result == 0) js_set(js, call_this, "killed", Ant_Value_True);
  return Ant_Value_FromBool(result == 0);
}

static ant_value_t child_dispose(ant_params_t) {
  if (js_truthy(js, js_get(js, call_this, "killed"))) return Ant_Value_Undefined;
  child_kill(js, NULL, 0, Ant_Value_Undefined, call_this, call_func);
  return Ant_Value_Undefined;
}

static ant_value_t child_ref(ant_params_t) {
  child_process_t *cp = get_child_process(call_this);
  
  if (!cp) return call_this;
  cp->keep_alive = true;
  
  ant_process_stage_ref(&cp->process);
  for (int i = CHILD_STREAM_STDIN; i <= CHILD_STREAM_STDERR; i++) {
    uv_handle_t *h = (uv_handle_t *)child_pipe(cp, i);
    if (child_stdio_is_pipe(cp, i) && !uv_is_closing(h)) uv_ref(h);
  }
  
  return call_this;
}

static ant_value_t child_unref(ant_params_t) {
  child_process_t *cp = get_child_process(call_this);
  
  if (!cp) return call_this;
  cp->keep_alive = false;
  
  ant_process_stage_unref(&cp->process);
  for (int i = CHILD_STREAM_STDIN; i <= CHILD_STREAM_STDERR; i++) {
    uv_handle_t *h = (uv_handle_t *)child_pipe(cp, i);
    if (child_stdio_is_pipe(cp, i) && !uv_is_closing(h)) uv_unref(h);
  }
  
  return call_this;
}

static ant_value_t child_process_ctor(ant_params_t) {
  ant_value_t obj = Ant_Object_CreateBare(js);
  if (is_object_type(js->builtins.child_process_proto)) js_set_proto_init(obj, js->builtins.child_process_proto);

  js_set(js, obj, "pid", Ant_Value_Undefined);
  js_set(js, obj, "exitCode", Ant_Value_Null);
  js_set(js, obj, "signalCode", Ant_Value_Null);
  js_set(js, obj, "killed", Ant_Value_False);
  js_set(js, obj, "connected", Ant_Value_False);
  js_set(js, obj, "stdin", Ant_Value_Null);
  js_set(js, obj, "stdout", Ant_Value_Null);
  js_set(js, obj, "stderr", Ant_Value_Null);

  return obj;
}

static void child_process_init_constructor(ant_t *js) {
  if (js->builtins.child_process_ctor && js->builtins.child_process_proto) return;
  ant_value_t ee_proto = eventemitter_prototype(js);

  js->builtins.child_process_proto = Ant_Object_CreateBare(js);
  if (is_object_type(ee_proto)) js_set_proto_init(js->builtins.child_process_proto, ee_proto);
  
  js_set(js, js->builtins.child_process_proto, "kill", Ant_Function_CreateWithArity(child_kill, 1));
  js_set(js, js->builtins.child_process_proto, "ref", Ant_Function_Create(child_ref));
  js_set(js, js->builtins.child_process_proto, "unref", Ant_Function_Create(child_unref));
  js_set_sym(js, js->builtins.child_process_proto, js->sym.dispose_sym, Ant_Function_Create(child_dispose));

  js->builtins.child_process_ctor = Ant_Function_CreateConstructor(js, child_process_ctor, js->builtins.child_process_proto, "ChildProcess", 0);
}

static void abort_child_object_creation(child_process_t *cp) {
  cp->close_emitted = true;
  cp->promise = Ant_Value_Undefined;

  if (cp->process.started) ant_process_stage_kill(&cp->process, SIGKILL);
  else cp->exited = true;

  for (int i = CHILD_STREAM_STDIN; i <= CHILD_STREAM_STDERR; i++) {
    child_mark_closed(cp, i);
    if (!child_stdio_is_pipe(cp, i)) continue;
    uv_pipe_t *pipe = child_pipe(cp, i);
    if (i != CHILD_STREAM_STDIN) uv_read_stop((uv_stream_t *)pipe);
    child_close_handle(cp, (uv_handle_t *)pipe);
  }

  try_free_child(cp);
}

void child_close_fd(int fd) {
#ifndef _WIN32
  close(fd);
#else
  (void)fd;
#endif
}

void child_set_stdio_array(ant_t *js, child_process_t *cp, stdio_spec_t *spec) {
  ant_value_t stdio = Ant_Array_Create(js);
  js_arr_push(js, stdio, cp->stdin_obj);
  js_arr_push(js, stdio, cp->stdout_obj);
  js_arr_push(js, stdio, cp->stderr_obj);

  for (int i = CHILD_STDIO_STANDARD; spec && i < spec->count; i++) {
    stdio_slot_t *slot = child_stdio_slot(spec, i);
    ant_value_t extra = slot->parent_fd >= 0 ? net_socket_from_fd(js, slot->parent_fd) : Ant_Value_Null;
    if (extra != Ant_Value_Null) slot->parent_fd = -1;
    js_arr_push(js, stdio, extra);
  }

  js_set(js, cp->child_obj, "stdio", stdio);
}

ant_value_t child_create_object(ant_t *js, child_process_t *cp) {
  ant_value_t obj = Ant_Object_CreateBare(js);
  cp->child_obj = obj;
  Ant_AsyncContext_Attach(js, obj);

  if (is_object_type(js->builtins.child_process_proto))
    js_set_proto_init(obj, js->builtins.child_process_proto);
  
  js_set_native(obj, cp, CHILD_PROCESS_NATIVE_TAG);
  js_set(js, obj, "pid", Ant_Value_FromNumber((double)ant_process_stage_pid(&cp->process)));
  js_set(js, obj, "exitCode", Ant_Value_Null);
  js_set(js, obj, "signalCode", Ant_Value_Null);
  js_set(js, obj, "killed", Ant_Value_False);
  js_set(js, obj, "connected", Ant_Value_False);

  static const struct { child_stream_kind_t kind; const char *name; } streams[] = {
    { CHILD_STREAM_STDIN, "stdin" },
    { CHILD_STREAM_STDOUT, "stdout" },
    { CHILD_STREAM_STDERR, "stderr" },
  };
  
  ant_value_t *stream_objs[] = { &cp->stdin_obj, &cp->stdout_obj, &cp->stderr_obj };
  for (int i = 0; i < 3; i++) {
    if (child_stdio_is_pipe(cp, streams[i].kind)) {
      ant_value_t stream_obj = child_stream_create_object(js, cp, streams[i].kind);
      if (is_err(stream_obj)) {
        abort_child_object_creation(cp);
        return stream_obj;
      }
      *stream_objs[i] = stream_obj;
    } else *stream_objs[i] = Ant_Value_Null;
    js_set(js, obj, streams[i].name, *stream_objs[i]);
  }
  
  child_set_stdio_array(js, cp, NULL);
  if (is_object_type(cp->spawnargs)) {
    js_set(js, obj, "spawnfile", js_arr_get(js, cp->spawnargs, 0));
    js_set(js, obj, "spawnargs", cp->spawnargs);
  }
  js_set_tostringtag(js, obj, js_mkstr(js, "ChildProcess", 12));
  
  return obj;
}

ant_value_t child_process_library(ant_t *js) {
  ant_value_t lib = Ant_Object_CreateBare(js);
  
  ant_value_t exec_fn = Ant_Function_CreateWithData(js, child_builtin_exec, "exec", 3, Ant_Value_Undefined);
  ant_value_t exec_file_fn = Ant_Function_CreateWithData(js, child_builtin_execFile, "execFile", 4, Ant_Value_Undefined);
  
  child_process_init_constructor(js);
  
  js_set_symbol(js, exec_fn,
    "nodejs.util.promisify.custom",
    js_heavy_mkfun(js, child_exec_promisified_call, exec_fn)
  );

  js_set_symbol(js, exec_file_fn,
    "nodejs.util.promisify.custom",
    js_heavy_mkfun(js, child_exec_promisified_call, exec_file_fn)
  );
  
  js_set(js, lib, "ChildProcess", js->builtins.child_process_ctor);
  js_set(js, lib, "spawn", Ant_Function_CreateWithArity(child_builtin_spawn, 3));
  js_set(js, lib, "exec", exec_fn);
  js_set(js, lib, "execFile", exec_file_fn);
  js_set(js, lib, "execSync", Ant_Function_CreateWithArity(child_builtin_execSync, 2));
  js_set(js, lib, "execFileSync", Ant_Function_CreateWithArity(child_builtin_execFileSync, 3));
  js_set(js, lib, "spawnSync", Ant_Function_CreateWithArity(child_builtin_spawnSync, 3));
  js_set(js, lib, "fork", Ant_Function_CreateWithArity(child_builtin_fork, 1));
  js_set_tostringtag(js, lib, js_mkstr(js, "child_process", 13));
  
  return lib;
}

void cleanup_child_process_module(ant_t *js) {
  for (child_process_t *cp = js->active_children; cp; cp = cp->next) {
    Ant_IPC_Channel_Detach(cp->ipc);
    Ant_IPC_Sent_Release(cp->ipc_sent);
    cp->ipc_sent = NULL;
    cp->ipc = NULL;
    cp->exited = true;
    cp->close_emitted = true;
    close_child_pipe(cp, CHILD_STREAM_STDIN, true);
    close_child_pipe(cp, CHILD_STREAM_STDOUT, true);
    close_child_pipe(cp, CHILD_STREAM_STDERR, true);
    cp->stdout_closed = cp->stderr_closed = true;
    ant_process_stage_close(&cp->process);
  }
}

int has_pending_child_processes(ant_t *js) {
  for (child_process_t *cp = js->active_children; cp; cp = cp->next) 
    if (cp->keep_alive) return 1;
  return 0;
}

void gc_mark_child_process(ant_t *js, gc_mark_fn mark) {
  for (child_process_t *cp = js->active_children; cp; cp = cp->next) {
    mark(js, cp->child_obj);
    mark(js, cp->stdin_obj);
    mark(js, cp->stdout_obj);
    mark(js, cp->stderr_obj);
    mark(js, cp->promise);
    mark(js, cp->exec_callback);
    mark(js, cp->exec_command);
    mark(js, cp->exec_spawn_error);
    mark(js, cp->spawnargs);
    for (child_write_req_t *w = cp->pending_writes; w; w = w->next) {
      mark(js, w->callback);
      mark(js, w->context);
    }
  }
}
