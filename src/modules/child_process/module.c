#include <compat.h> // IWYU pragma: keep

#include <uv.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <limits.h>
#include <utarray.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>
#include <process.h>
#else
#include <sys/wait.h>
#include <sys/select.h>
#include <signal.h>
#include <fcntl.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#endif

#include "ant.h"
#include "cfunc.h"
#include "list.h"
#include "ptr.h"
#include "errors.h"
#include "internal.h"
#include "utils.h"

#include "esm/loader.h"
#include "gc/modules.h"
#include "gc/roots.h"
#include "silver/vm.h"
#include "silver/engine.h"

#include "../process_stage.h"
#include "modules/net.h"
#include "modules/buffer.h"
#include "modules/events.h"
#include "modules/ipc.h"
#include "modules/process.h"
#include "modules/stream.h"
#include "modules/child_process.h"
#include "child_process_internal.h"

typedef struct {
  child_process_t *cp;
  child_stream_kind_t kind;
} child_stream_ctx_t;

typedef struct 
  child_write_req_s child_write_req_t;

struct child_write_req_s {
  uv_write_t req;
  child_process_t *cp;
  ant_value_t callback;
  char *data;
  child_write_req_t *next;
  child_write_req_t *prev;
};

struct child_process_s {
  ant_t *js;
  ant_process_stage_t process;
  
  uv_pipe_t stdin_pipe;
  uv_pipe_t stdout_pipe;
  uv_pipe_t stderr_pipe;
  
  ant_value_t child_obj;
  ant_value_t stdin_obj;
  ant_value_t stdout_obj;
  ant_value_t stderr_obj;
  ant_value_t promise;
  ant_value_t exec_callback;
  ant_value_t exec_command;
  ant_value_t exec_spawn_error;
  ant_value_t spawnargs;
  
  child_stream_ctx_t *stdin_ctx;
  child_stream_ctx_t *stdout_ctx;
  child_stream_ctx_t *stderr_ctx;
  child_write_req_t *pending_writes;
  ant_ipc_channel_t *ipc;
  
  child_process_t *next;
  child_process_t **pprev;
  
  char *stdout_buf;
  char *stderr_buf;
  char *spawn_file;
  char *cwd;
  
  size_t stdout_len;
  size_t stdout_cap;
  size_t stderr_len;
  size_t stderr_cap;
  int64_t exit_code;
  
  int term_signal;
  int pending_closes;
  int spawn_error;
  
  char output_encoding[SYNC_ENCODING_CAP];
  stdio_mode_t stdio_modes[3];
  
  bool exited: 1;
  bool stdout_closed: 1;
  bool stderr_closed: 1;
  bool stdin_closed: 1;
  bool collect_output: 1;
  bool stdout_read_paused: 1;
  bool stderr_read_paused: 1;
  bool use_shell: 1;
  bool close_emitted: 1;
  bool close_after_handles: 1;
  bool keep_alive: 1;
  bool end_stdin_when_writes_finish: 1;
  bool suppress_stdin_errors: 1;
};

static constexpr uint32_t CHILD_PROCESS_NATIVE_TAG = Ant_NativeTag("CPRC");
static constexpr uint32_t CHILD_STREAM_NATIVE_TAG = Ant_NativeTag("CSTM");

static child_process_t *get_child_process(ant_value_t obj) {
  return (child_process_t *)js_get_native(obj, CHILD_PROCESS_NATIVE_TAG);
}

static child_stream_ctx_t *get_child_stream_ctx(ant_value_t obj) {
  return (child_stream_ctx_t *)js_get_native(obj, CHILD_STREAM_NATIVE_TAG);
}

static inline void child_stream_call_callback(ant_t *js, ant_value_t callback, ant_args_t) {
  if (!is_callable(callback)) return;
  sv_vm_call(js->vm, js, callback, Ant_Value_Undefined, args, nargs, NULL, Ant_Value_Undefined);
}

static inline void emit_event(child_process_t *cp, const char *name, ant_args_t) {
  if (vtype(cp->child_obj) != kTypeObject) return;
  eventemitter_emit_args(cp->js, cp->child_obj, name, args, nargs);
}

static ant_value_t child_stream_obj(child_process_t *cp, child_stream_kind_t kind) {
switch (kind) {
  case CHILD_STREAM_STDIN: return cp->stdin_obj;
  case CHILD_STREAM_STDOUT: return cp->stdout_obj;
  case CHILD_STREAM_STDERR: return cp->stderr_obj;
  default: return Ant_Value_Undefined;
}}

static ant_value_t make_buffer_chunk(ant_t *js, const char *data, size_t len) {
  ArrayBufferData *ab = create_array_buffer_data(js, len);
  if (!ab) return Ant_Error_CreateOutOfMemory(js);
  if (len > 0 && data) memcpy(ab->data, data, len);
  return create_typed_array(js, TYPED_ARRAY_UINT8, ab, 0, len, js->builtins.buffer_proto);
}

static uv_pipe_t *child_pipe(child_process_t *cp, child_stream_kind_t kind) {
switch (kind) {
  case CHILD_STREAM_STDIN: return &cp->stdin_pipe;
  case CHILD_STREAM_STDOUT: return &cp->stdout_pipe;
  case CHILD_STREAM_STDERR: return &cp->stderr_pipe;
  default: return NULL;
}}

static bool child_stdio_is_pipe(child_process_t *cp, child_stream_kind_t kind) {
  return cp->stdio_modes[kind] == STDIO_PIPE;
}

static bool child_is_closed(child_process_t *cp, child_stream_kind_t kind) {
  switch (kind) {
    case CHILD_STREAM_STDIN: return cp->stdin_closed;
    case CHILD_STREAM_STDOUT: return cp->stdout_closed;
    case CHILD_STREAM_STDERR: return cp->stderr_closed;
    default: return true;
  }
}

static void child_mark_closed(child_process_t *cp, child_stream_kind_t kind) {
  switch (kind) {
    case CHILD_STREAM_STDIN: cp->stdin_closed = true; break;
    case CHILD_STREAM_STDOUT: cp->stdout_closed = true; break;
    case CHILD_STREAM_STDERR: cp->stderr_closed = true; break;
    default: break;
  }
}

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

static void check_completion(child_process_t *cp) {
  if (cp->exited && cp->stdout_closed && cp->stderr_closed && !cp->ipc && !cp->close_emitted) {
    cp->close_emitted = true;
    
    ant_value_t exit_code_val = child_exit_code_value(cp);
    ant_value_t signal_val = child_signal_value(cp->js, cp->term_signal);

    js_set(cp->js, cp->child_obj, "exitCode", exit_code_val);
    js_set(cp->js, cp->child_obj, "signalCode", signal_val);
    
    ant_value_t close_args[2] = { exit_code_val, signal_val };
    emit_event(cp, "close", close_args, 2);
    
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

static ant_value_t child_spawnargs_value(ant_t *js, char *const *argv) {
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

  ant_value_t error_args[1] = { error };
  emit_event(cp, "error", error_args, 1);

  cp->exited = true;
  cp->exit_code = cp->spawn_error;
  cp->term_signal = 0;

  if (cp->pending_closes > 0) cp->close_after_handles = true;
  else check_completion(cp);
}

static ant_value_t child_spawn_result_cb(ant_params_t) {
  child_process_t *cp = get_child_process(js_func_data(call_func));
  if (!cp) return Ant_Value_Undefined;

  if (cp->spawn_error < 0) child_emit_spawn_failure(js, cp);
  else emit_event(cp, "spawn", NULL, 0);

  return Ant_Value_Undefined;
}

static void child_schedule_spawn_result(ant_t *js, child_process_t *cp) {
  queue_next_tick(js, js_heavy_mkfun(js, child_spawn_result_cb, cp->child_obj));
}

static void on_handle_close(uv_handle_t *handle) {
  child_process_t *cp = (child_process_t *)handle->data;
  if (!cp) return;
  cp->pending_closes--;

  if (cp->pending_closes == 0 && cp->close_after_handles) {
    cp->close_after_handles = false;
    check_completion(cp);
  } else try_free_child(cp);
}

static void close_child_handle(child_process_t *cp, uv_handle_t *handle) {
  if (!cp || !handle || uv_is_closing(handle)) return;
  cp->pending_closes++;
  uv_close(handle, on_handle_close);
}

void close_child_pipe(child_process_t *cp, child_stream_kind_t kind, bool stop_read) {
  uv_pipe_t *pipe = NULL;

  if (!cp || !child_stdio_is_pipe(cp, kind)) return;

  pipe = child_pipe(cp, kind);
  if (!pipe || child_is_closed(cp, kind) || uv_is_closing((uv_handle_t *)pipe)) return;

  if (stop_read && kind != CHILD_STREAM_STDIN) {
    uv_read_stop((uv_stream_t *)pipe);
  }

  child_mark_closed(cp, kind);

  if (kind != CHILD_STREAM_STDIN) {
    ant_value_t obj = child_stream_obj(cp, kind);
    if (vtype(obj) == kTypeObject) stream_readable_push(cp->js, obj, Ant_Value_Null, Ant_Value_Undefined);
  }

  close_child_handle(cp, (uv_handle_t *)pipe);
}

static void on_process_exit(
  ant_process_stage_t *process, int64_t exit_status, int term_signal
) {
  child_process_t *cp = process ? process->owner : NULL;
  if (!cp) return;
  cp->exit_code = exit_status;
  cp->term_signal = term_signal;
  cp->exited = true;

  ant_value_t exit_code_val = child_exit_code_value(cp);
  ant_value_t signal_val = child_signal_value(cp->js, term_signal);
  js_set(cp->js, cp->child_obj, "exitCode", exit_code_val);
  js_set(cp->js, cp->child_obj, "signalCode", signal_val);

  ant_value_t exit_args[2] = { exit_code_val, signal_val };
  emit_event(cp, "exit", exit_args, 2);

  close_child_pipe(cp, CHILD_STREAM_STDIN, false);
  
  check_completion(cp);
}

static void on_process_close(ant_process_stage_t *process) {
  child_process_t *cp = process ? process->owner : NULL;
  if (cp) try_free_child(cp);
}

static constexpr size_t CHILD_READ_MAX = 1u << 30;

static void alloc_buffer(uv_handle_t *handle, size_t suggested_size, uv_buf_t *buf) {
  child_process_t *cp = handle->data;

  if (cp->collect_output) {
    bool is_stdout = handle == (uv_handle_t *)&cp->stdout_pipe;
    char *acc = is_stdout ? cp->stdout_buf : cp->stderr_buf;
    size_t acc_len = is_stdout ? cp->stdout_len : cp->stderr_len;
    size_t room = (is_stdout ? cp->stdout_cap : cp->stderr_cap) - acc_len;

    if (room > 0) {
      *buf = uv_buf_init(acc + acc_len, (unsigned int)(room < CHILD_READ_MAX ? room : CHILD_READ_MAX));
      return;
    }
  }

  buf->base = malloc(suggested_size);
#ifdef _WIN32
  buf->len = buf->base ? (ULONG)(suggested_size > (size_t)ULONG_MAX ? ULONG_MAX : suggested_size) : 0;
#else
  buf->len = buf->base ? suggested_size : 0;
#endif
}

static bool child_stream_has_reader(child_process_t *cp, ant_value_t obj) {
  if (!cp->collect_output) return true;
  return
    eventemitter_listener_count(cp->js, obj, "data") > 0 ||
    eventemitter_listener_count(cp->js, obj, "readable") > 0;
}

static void on_child_read(
  uv_stream_t *stream,
  child_stream_kind_t kind,
  ssize_t nread,
  const uv_buf_t *buf
) {
  child_process_t *cp = (child_process_t *)stream->data;
  bool is_stdout = kind == CHILD_STREAM_STDOUT;
  char **acc = is_stdout ? &cp->stdout_buf : &cp->stderr_buf;
  
  size_t *acc_len = is_stdout ? &cp->stdout_len : &cp->stderr_len;
  size_t *acc_cap = is_stdout ? &cp->stdout_cap : &cp->stderr_cap;
  ant_value_t obj = child_stream_obj(cp, kind);
  bool in_place = *acc_len < *acc_cap && buf->base == *acc + *acc_len;

  if (nread > 0) {
    if (in_place) *acc_len += (size_t)nread;
    else if (cp->collect_output && *acc_len + nread > *acc_cap) {
      size_t new_cap = *acc_cap == 0 ? 4096 : *acc_cap * 2;
      while (new_cap < *acc_len + nread) new_cap *= 2;
      char *new_buf = realloc(*acc, new_cap);
      if (new_buf) {
        *acc = new_buf;
        *acc_cap = new_cap;
      }
    }
    if (!in_place && cp->collect_output && *acc && *acc_len + (size_t)nread <= *acc_cap) {
      memcpy(*acc + *acc_len, buf->base, nread);
      *acc_len += nread;
    }

    if (vtype(obj) == kTypeObject && child_stream_has_reader(cp, obj)) {
      ant_value_t chunk = make_buffer_chunk(cp->js, buf->base, (size_t)nread);
      if (is_err(chunk)) {
        GC_ROOT_SAVE(root_mark, cp->js);
        chunk = js_take_thrown(cp->js, chunk);

        GC_ROOT_PIN(cp->js, chunk);
        eventemitter_emit_args(cp->js, obj, "error", &chunk, 1);

        GC_ROOT_RESTORE(cp->js, root_mark);
        close_child_pipe(cp, kind, true);
        check_completion(cp);

        if (!in_place) free(buf->base);
        return;
      }

      ant_value_t accepted = stream_readable_push(cp->js, obj, chunk, Ant_Value_Undefined);

      if (!js_truthy(cp->js, accepted)) {
        uv_read_stop(stream);
        if (is_stdout) cp->stdout_read_paused = true;
        else cp->stderr_read_paused = true;
      }
    }
  }

  if (!in_place) free(buf->base);

  if (nread < 0) {
    if (nread != UV_EOF) {
      ant_value_t err_args[1] = { js_mkstr(cp->js, uv_strerror((int)nread), (int)strlen(uv_strerror((int)nread))) };
      if (is_stdout) emit_event(cp, "error", err_args, 1);
      if (vtype(obj) == kTypeObject) eventemitter_emit_args(cp->js, obj, "error", err_args, 1);
    }

    close_child_pipe(cp, kind, true);
    check_completion(cp);
  }
}

static void on_stdout_read(uv_stream_t *stream, ssize_t nread, const uv_buf_t *buf) {
  on_child_read(stream, CHILD_STREAM_STDOUT, nread, buf);
}

static void on_stderr_read(uv_stream_t *stream, ssize_t nread, const uv_buf_t *buf) {
  on_child_read(stream, CHILD_STREAM_STDERR, nread, buf);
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

static void child_write_link(child_process_t *cp, child_write_req_t *write) {
  write->prev = NULL;
  write->next = cp->pending_writes;
  if (cp->pending_writes) cp->pending_writes->prev = write;
  cp->pending_writes = write;
}

static void child_write_unlink(child_write_req_t *write) {
  child_process_t *cp = write->cp;

  if (write->prev) write->prev->next = write->next;
  else if (cp && cp->pending_writes == write) cp->pending_writes = write->next;
  if (write->next) write->next->prev = write->prev;

  write->next = NULL;
  write->prev = NULL;
}

static void on_child_write_done(uv_write_t *req, int status) {
  child_write_req_t *write = (child_write_req_t *)req->data;
  child_process_t *cp = NULL;
  ant_value_t callback_args[1];

  if (!write) return;
  cp = write->cp;

  if (is_callable(write->callback)) {
    if (status < 0) {
      callback_args[0] = Ant_Error_Create(
        write->cp->js, JS_ERR_TYPE, uv_strerror(status)
      );
      child_stream_call_callback(
        write->cp->js, write->callback, callback_args, 1
      );
    } else child_stream_call_callback(
      write->cp->js, write->callback, NULL, 0
    );
  } else if (status < 0 && write->cp && !write->cp->suppress_stdin_errors &&
             vtype(write->cp->stdin_obj) == kTypeObject) {
    callback_args[0] = Ant_Error_Create(
      write->cp->js, JS_ERR_TYPE, uv_strerror(status)
    );
    eventemitter_emit_args(
      write->cp->js, write->cp->stdin_obj,
      "error", callback_args, 1
    );
  }

  child_write_unlink(write);
  free(write->data);
  free(write);
  if (cp && !cp->pending_writes && cp->end_stdin_when_writes_finish) {
    cp->end_stdin_when_writes_finish = false;
    (void)child_end_impl(cp);
  }
  try_free_child(cp);
}

ant_value_t child_write_impl(
  ant_t *js,
  child_process_t *cp,
  ant_value_t data_arg,
  ant_value_t callback
) {
  if (cp->stdin_closed) return Ant_Value_False;
  
  const char *data = NULL;
  size_t data_len = 0;
  
  if (vtype(data_arg) == kTypeString) {
    data = js_getstr(js, data_arg, &data_len);
    if (!data) return js_mkerr(js, "Data must be a string or Buffer");
  } else {
    TypedArrayData *ta_data = buffer_get_typedarray_data(data_arg);
    uint8_t *bytes;
    if (!Ant_Buffer_GetViewBytes(ta_data, &bytes, &data_len)) {
      return js_mkerr(js, "Data must be a string or Buffer");
    }
    data = (const char *)bytes;
  }

  child_write_req_t *write = calloc(1, sizeof(*write));
  char *buf_data = data_len ? malloc(data_len) : NULL;
  uv_buf_t buf;
  int result = 0;

  if (!write || (data_len && !buf_data)) {
    free(write); free(buf_data);
    return Ant_Error_CreateOutOfMemory(js);
  }

  if (data_len) memcpy(buf_data, data, data_len);
  write->cp = cp;
  write->callback = callback;
  write->data = buf_data;
  write->req.data = write;

  buf = uv_buf_init(buf_data, (unsigned int)data_len);
  result = uv_write(
    &write->req,
    (uv_stream_t *)&cp->stdin_pipe,
    &buf, 1,
    on_child_write_done
  );

  if (result < 0) {
    free(buf_data);
    free(write);
    return js_mkerr(js, "%s", uv_strerror(result));
  }

  child_write_link(cp, write);
  return Ant_Value_True;
}

ant_value_t child_end_impl(child_process_t *cp) {
  close_child_pipe(cp, CHILD_STREAM_STDIN, false);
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

static uv_handle_t *child_stream_handle(child_process_t *cp, child_stream_kind_t kind) {
  if (!cp) return NULL;
  switch (kind) {
    case CHILD_STREAM_STDIN: return (uv_handle_t *)&cp->stdin_pipe;
    case CHILD_STREAM_STDOUT: return (uv_handle_t *)&cp->stdout_pipe;
    case CHILD_STREAM_STDERR: return (uv_handle_t *)&cp->stderr_pipe;
    default: return NULL;
  }
}

static ant_value_t child_stream_ref(ant_params_t) {
  (void)args; (void)nargs;
  child_stream_ctx_t *ctx = get_child_stream_ctx(call_this);
  if (!ctx || !ctx->cp) return call_this;

  uv_handle_t *h = child_stream_handle(ctx->cp, ctx->kind);
  if (h && !uv_is_closing(h)) uv_ref(h);
  return call_this;
}

static ant_value_t child_stream_unref(ant_params_t) {
  (void)args; (void)nargs;
  child_stream_ctx_t *ctx = get_child_stream_ctx(call_this);
  if (!ctx || !ctx->cp) return call_this;

  uv_handle_t *h = child_stream_handle(ctx->cp, ctx->kind);
  if (h && !uv_is_closing(h)) uv_unref(h);
  return call_this;
}

static void child_stream_close(child_stream_ctx_t *ctx) {
  child_process_t *cp = ctx->cp;
  uv_handle_t *h = NULL;

  if (ctx->kind == CHILD_STREAM_STDIN) {
    (void)child_end_impl(cp);
    return;
  }

  h = child_stream_handle(cp, ctx->kind);
  if (h && !uv_is_closing(h)) {
    close_child_pipe(cp, ctx->kind, true);
    check_completion(cp);
  }
}

static ant_value_t child_stream__destroy(ant_params_t) {
  ant_value_t error = nargs > 0 ? args[0] : Ant_Value_Null;
  ant_value_t callback = nargs > 1 ? args[1] : Ant_Value_Undefined;
  child_stream_ctx_t *ctx = get_child_stream_ctx(call_this);

  if (ctx && ctx->cp) child_stream_close(ctx);
  child_stream_call_callback(js, callback, &error, 1);
  return Ant_Value_Undefined;
}

static ant_value_t child_stream__read(ant_params_t) {
  child_stream_ctx_t *ctx = get_child_stream_ctx(call_this);
  child_process_t *cp = NULL;
  bool paused = false;
  uv_read_cb cb = NULL;

  if (!ctx || !ctx->cp) return Ant_Value_Undefined;
  cp = ctx->cp;

  if (ctx->kind == CHILD_STREAM_STDOUT) { paused = cp->stdout_read_paused; cb = on_stdout_read; }
  else if (ctx->kind == CHILD_STREAM_STDERR) { paused = cp->stderr_read_paused; cb = on_stderr_read; }
  else return Ant_Value_Undefined;

  if (paused && !child_is_closed(cp, ctx->kind)) {
    if (ctx->kind == CHILD_STREAM_STDOUT) cp->stdout_read_paused = false;
    else cp->stderr_read_paused = false;
    uv_read_start((uv_stream_t *)child_pipe(cp, ctx->kind), alloc_buffer, cb);
  }

  return Ant_Value_Undefined;
}

static ant_value_t child_stream__write(ant_params_t) {
  ant_value_t callback = nargs > 2 ? args[2] : Ant_Value_Undefined;
  child_stream_ctx_t *ctx = get_child_stream_ctx(call_this);
  ant_value_t result = 0;

  if (!ctx || !ctx->cp) return js_mkerr(js, "Invalid stream context");
  result = child_write_impl(
    js, ctx->cp,
    nargs > 0 ? args[0] : Ant_Value_Undefined,
    callback
  );
  if (is_err(result)) return result;
  if (result == Ant_Value_False) return js_mkerr(js, "write after end");

  return Ant_Value_Undefined;
}

static ant_value_t child_stream__final(ant_params_t) {
  ant_value_t callback = nargs > 0 ? args[0] : Ant_Value_Undefined;
  child_stream_ctx_t *ctx = get_child_stream_ctx(call_this);

  if (ctx && ctx->cp) (void)child_end_impl(ctx->cp);
  child_stream_call_callback(js, callback, NULL, 0);
  return Ant_Value_Undefined;
}

static void child_stream_init_protos(ant_t *js) {
  if (js->builtins.child_readable_proto && js->builtins.child_writable_proto) return;

  js->builtins.child_readable_proto = Ant_Object_CreateBare(js);
  js_set_proto_init(js->builtins.child_readable_proto, stream_readable_prototype(js));
  js_set(js, js->builtins.child_readable_proto, "ref", Ant_Function_Create(child_stream_ref));
  js_set(js, js->builtins.child_readable_proto, "unref", Ant_Function_Create(child_stream_unref));
  js_set(js, js->builtins.child_readable_proto, "_destroy", Ant_Function_Create(child_stream__destroy));
  js_set(js, js->builtins.child_readable_proto, "_read", Ant_Function_Create(child_stream__read));

  js->builtins.child_writable_proto = Ant_Object_CreateBare(js);
  js_set_proto_init(js->builtins.child_writable_proto, stream_writable_prototype(js));
  js_set(js, js->builtins.child_writable_proto, "ref", Ant_Function_Create(child_stream_ref));
  js_set(js, js->builtins.child_writable_proto, "unref", Ant_Function_Create(child_stream_unref));
  js_set(js, js->builtins.child_writable_proto, "_destroy", Ant_Function_Create(child_stream__destroy));
  js_set(js, js->builtins.child_writable_proto, "_write", Ant_Function_Create(child_stream__write));
  js_set(js, js->builtins.child_writable_proto, "_final", Ant_Function_Create(child_stream__final));
}

static ant_value_t create_child_stream_object(ant_t *js, child_process_t *cp, child_stream_kind_t kind) {
  bool writable = kind == CHILD_STREAM_STDIN;
  ant_value_t obj = Ant_Object_CreateBare(js);
  child_stream_ctx_t *ctx = calloc(1, sizeof(child_stream_ctx_t));
  if (!ctx) return Ant_Error_CreateOutOfMemory(js);
  
  ctx->cp = cp;
  ctx->kind = kind;
  
  if (kind == CHILD_STREAM_STDIN) cp->stdin_ctx = ctx;
  else if (kind == CHILD_STREAM_STDOUT) cp->stdout_ctx = ctx;
  else cp->stderr_ctx = ctx;

  child_stream_init_protos(js);
  js_set_proto_init(obj, writable ? js->builtins.child_writable_proto : js->builtins.child_readable_proto);
  js_set_native(obj, ctx, CHILD_STREAM_NATIVE_TAG);

  if (writable) stream_init_writable_object(js, obj, Ant_Value_Undefined);
  else stream_init_readable_object(js, obj, Ant_Value_Undefined);

  return obj;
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
    close_child_handle(cp, (uv_handle_t *)pipe);
  }

  try_free_child(cp);
}

static void child_close_fd(int fd) {
#ifndef _WIN32
  close(fd);
#else
  (void)fd;
#endif
}

static void child_set_stdio_array(ant_t *js, child_process_t *cp, int count, int *extra_fds) {
  ant_value_t stdio = Ant_Array_Create(js);
  js_arr_push(js, stdio, cp->stdin_obj);
  js_arr_push(js, stdio, cp->stdout_obj);
  js_arr_push(js, stdio, cp->stderr_obj);

  for (int i = 3; i < count; i++) {
    ant_value_t extra = Ant_Value_Null;
    if (extra_fds && extra_fds[i] >= 0) {
      extra = net_socket_from_fd(js, extra_fds[i]);
      if (extra == Ant_Value_Null) child_close_fd(extra_fds[i]);
      extra_fds[i] = -1;
    }
    js_arr_push(js, stdio, extra);
  }

  js_set(js, cp->child_obj, "stdio", stdio);
}

static ant_value_t create_child_object(ant_t *js, child_process_t *cp) {
  ant_value_t obj = Ant_Object_CreateBare(js);
  cp->child_obj = obj;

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
      ant_value_t stream_obj = create_child_stream_object(js, cp, streams[i].kind);
      if (is_err(stream_obj)) {
        abort_child_object_creation(cp);
        return stream_obj;
      }
      *stream_objs[i] = stream_obj;
    } else *stream_objs[i] = Ant_Value_Null;
    js_set(js, obj, streams[i].name, *stream_objs[i]);
  }
  
  child_set_stdio_array(js, cp, 3, NULL);
  if (is_object_type(cp->spawnargs)) {
    js_set(js, obj, "spawnfile", js_arr_get(js, cp->spawnargs, 0));
    js_set(js, obj, "spawnargs", cp->spawnargs);
  }
  js_set_tostringtag(js, obj, js_mkstr(js, "ChildProcess", 12));
  
  return obj;
}

char **child_parse_args(ant_t *js, ant_value_t arr, int *count) {
  ant_value_t len_val = js_get(js, arr, "length");
  int len = (int)Ant_Value_AsNumberUnchecked(len_val);
  
  char **args = calloc(len + 1, sizeof(char *));
  if (!args) {
    *count = 0;
    return NULL;
  }
  
  for (int i = 0; i < len; i++) {
    char idx[16];
    snprintf(idx, sizeof(idx), "%d", i);
    ant_value_t val = js_get(js, arr, idx);
    if (vtype(val) == kTypeString) {
      size_t arg_len;
      char *arg = js_getstr(js, val, &arg_len);
      if (arg && memchr(arg, '\0', arg_len)) {
        for (int j = 0; j < i; j++) free(args[j]);
        free(args);
        *count = -1;
        js_mkerr_typed(js, JS_ERR_TYPE, "Child process arguments cannot contain NUL bytes");
        return NULL;
      }
      args[i] = strndup(arg, arg_len);
    } else args[i] = strdup("");
  }
  
  args[len] = NULL;
  *count = len;
  return args;
}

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

static ant_value_t child_process_command_value(ant_t *js, ant_value_t file, ant_value_t argv) {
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

void child_free_args(char **args, int count) {
  if (!args) return;
  for (int i = 0; i < count; i++)
    if (args[i]) free(args[i]);
  free(args);
}

ant_value_t child_process_options_arg(ant_args_t) {
  if (nargs >= 3 && is_special_object(args[2])) return args[2];
  if (nargs >= 2 && !js_is_array(args[1]) && is_special_object(args[1])) return args[1];
  return Ant_Value_Undefined;
}

char **child_parse_env(ant_t *js, ant_value_t env_obj) {
  if (!is_special_object(env_obj)) return process_private_env_snapshot(js);

  ant_value_t keys = js_own_property_keys(js, env_obj, false, true);
  if (is_err(keys) || vtype(keys) != kTypeArray) return NULL;

  ant_offset_t len = js_arr_len(js, keys);
  char **env = calloc((size_t)len + 1, sizeof(char *));
  if (!env) return NULL;

  size_t out = 0;
  for (ant_offset_t i = 0; i < len; i++) {
    ant_value_t key_val = js_arr_get(js, keys, i);
    if (vtype(key_val) != kTypeString) continue;

    size_t key_len = 0;
    char *key = js_getstr(js, key_val, &key_len);
    if (!key || key_len == 0 || memchr(key, '=', key_len)) continue;

    char *key_cstr = strndup(key, key_len);
    if (!key_cstr) continue;

    ant_value_t value = js_get(js, env_obj, key_cstr);
    if (is_undefined(value)) {
      free(key_cstr);
      continue;
    }

    ant_value_t value_str = vtype(value) == kTypeString ? value : js_tostring_val(js, value);
    if (is_err(value_str) || vtype(value_str) != kTypeString) {
      free(key_cstr);
      continue;
    }

    size_t value_len = 0;
    char *value_ptr = js_getstr(js, value_str, &value_len);
    if (!value_ptr) value_ptr = "";

    char *entry = malloc(key_len + 1 + value_len + 1);
    if (!entry) {
      free(key_cstr);
      continue;
    }

    memcpy(entry, key_cstr, key_len);
    entry[key_len] = '=';
    memcpy(entry + key_len + 1, value_ptr, value_len);
    entry[key_len + 1 + value_len] = '\0';
    env[out++] = entry;

    free(key_cstr);
  }

  env[out] = NULL;
  return env;
}

void child_free_env(char **env) {
  if (!env) return;
  for (size_t i = 0; env[i]; i++) free(env[i]);
  free(env);
}

void child_stdio_spec_init(stdio_spec_t *spec) {
  spec->count = 3;
  spec->ipc = -1;
  for (int i = 0; i < CHILD_STDIO_MAX; i++) {
    spec->mode[i] = i < 3 ? STDIO_PIPE : STDIO_IGNORE;
    spec->fd[i] = -1;
  }
}

int child_stdio_spec_source_fd(const stdio_spec_t *spec, int index) {
  if (spec->mode[index] == STDIO_FD) return spec->fd[index];
  if (spec->mode[index] == STDIO_INHERIT) return index;
  return -1;
}

static ant_value_t stdio_invalid_value(ant_t *js, ant_value_t value) {
  ant_value_t shown = Ant_Value_Undefined;
  ant_value_t util = js_esm_import_sync_cstr(js, "util", 4);
  ant_value_t inspect = is_err(util) ? Ant_Value_Undefined : js_get(js, util, "inspect");

  if (is_callable(inspect)) shown = sv_vm_call(js->vm, js, inspect, util, &value, 1, NULL, Ant_Value_Undefined);
  if (vtype(shown) != kTypeString) shown = js_mkstr(js, "<value>", 7);

  size_t len = 0;
  const char *text = js_getstr(js, shown, &len);
  
  ant_value_t props = Ant_Object_CreateBare(js);
  js_set(js, props, "code", js_mkstr(js, "ERR_INVALID_ARG_VALUE", 21));
  
  return js_mkerr_props(
    js, JS_ERR_TYPE, props, "The argument 'stdio' is invalid. Received %.*s",
    (int)(len < 200 ? len : 200), text ? text : ""
  );
}

static int stdio_object_fd(ant_t *js, ant_value_t value) {
  ant_value_t fd_val = js_get(js, value, "fd");
  if (vtype(fd_val) == kTypeNumber && Ant_Value_AsNumberUnchecked(fd_val) >= 0) return (int)Ant_Value_AsNumberUnchecked(fd_val);

  #ifndef _WIN32
  child_stream_ctx_t *ctx = get_child_stream_ctx(value);
  if (ctx && ctx->cp && child_stdio_is_pipe(ctx->cp, ctx->kind)) {
    uv_pipe_t *pipe = child_pipe(ctx->cp, ctx->kind);
    uv_os_fd_t fd;
    if (pipe && !uv_is_closing((uv_handle_t *)pipe) && uv_fileno((uv_handle_t *)pipe, &fd) == 0) return (int)fd;
  }
  #endif

  return net_socket_fileno(value);
}

static ant_value_t parse_stdio_entry(ant_t *js, ant_value_t value, int index, stdio_spec_t *spec) {
  if (is_undefined(value) || is_null(value)) {
    spec->mode[index] = index < 3 ? STDIO_PIPE : STDIO_IGNORE;
    return Ant_Value_Undefined;
  }

  if (vtype(value) == kTypeString) {
    const char *str = js_getstr(js, value, NULL);
    if (str && strcmp(str, "ignore") == 0) spec->mode[index] = STDIO_IGNORE;
    else if (str && strcmp(str, "inherit") == 0) spec->mode[index] = STDIO_INHERIT;
    else if (str && strcmp(str, "ipc") == 0) {
      if (spec->ipc >= 0) return js_mkerr_code(js, JS_ERR_GENERIC, "ERR_IPC_ONE_PIPE", "Child process can have only one IPC pipe");
      spec->mode[index] = STDIO_IPC;
      spec->ipc = index;
    } else spec->mode[index] = STDIO_PIPE;
    return Ant_Value_Undefined;
  }

  if (vtype(value) == kTypeNumber) {
    double fd = Ant_Value_AsNumberUnchecked(value);
    if (fd < 0 || fd > INT_MAX || fd != (double)(int)fd) return stdio_invalid_value(js, value);
    spec->mode[index] = STDIO_FD;
    spec->fd[index] = (int)fd;
    return Ant_Value_Undefined;
  }

  if (is_object_type(value)) {
    int fd = stdio_object_fd(js, value);
    if (fd >= 0) {
      spec->mode[index] = STDIO_FD;
      spec->fd[index] = fd;
      return Ant_Value_Undefined;
    }
  }

  return stdio_invalid_value(js, value);
}

ant_value_t child_parse_stdio_option(ant_t *js, ant_value_t stdio_val, stdio_spec_t *spec, bool allow_ipc) {
  if (is_undefined(stdio_val) || is_null(stdio_val)) return Ant_Value_Undefined;

  if (vtype(stdio_val) == kTypeString) {
    const char *str = js_getstr(js, stdio_val, NULL);
    stdio_mode_t mode;
    if (str && (strcmp(str, "pipe") == 0 || strcmp(str, "overlapped") == 0)) mode = STDIO_PIPE;
    else if (str && strcmp(str, "ignore") == 0) mode = STDIO_IGNORE;
    else if (str && strcmp(str, "inherit") == 0) mode = STDIO_INHERIT;
    else return stdio_invalid_value(js, stdio_val);
    for (int i = CHILD_STREAM_STDIN; i <= CHILD_STREAM_STDERR; i++) spec->mode[i] = mode;
    return Ant_Value_Undefined;
  }

  if (vtype(stdio_val) != kTypeArray) return stdio_invalid_value(js, stdio_val);

  ant_offset_t len = js_arr_len(js, stdio_val);
  if (len > CHILD_STDIO_MAX) len = CHILD_STDIO_MAX;
  spec->count = len > 3 ? (int)len : 3;

  for (ant_offset_t i = 0; i < len; i++) {
    ant_value_t result = parse_stdio_entry(js, js_arr_get(js, stdio_val, i), (int)i, spec);
    if (is_err(result)) return result;
  }

  if (!allow_ipc && spec->ipc >= 0)
    return js_mkerr_code(js, JS_ERR_GENERIC, "ERR_IPC_SYNC_FORK", "IPC cannot be used with synchronous forks");

  return Ant_Value_Undefined;
}

static void env_upsert(char ***env, const char *key, const char *value) {
  size_t key_len = strlen(key), count = 0;
  char *entry = malloc(key_len + strlen(value) + 2);
  if (!entry) return;
  sprintf(entry, "%s=%s", key, value);

  for (char **it = *env; *it; it++, count++) {
    if (strncmp(*it, key, key_len) != 0 || (*it)[key_len] != '=') continue;
    free(*it);
    *it = entry;
    return;
  }

  char **grown = realloc(*env, (count + 2) * sizeof(char *));
  if (!grown) {
    free(entry);
    return;
  }

  grown[count] = entry;
  grown[count + 1] = NULL;
  *env = grown;
}

static void child_ipc_disconnected(void *owner) {
  child_process_t *cp = (child_process_t *)owner;
  cp->ipc = NULL;
  if (cp->close_emitted) try_free_child(cp);
  else check_completion(cp);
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
      env_upsert(&env, ANT_IPC_ENV_FD, fd_text);
      env_upsert(&env, ANT_IPC_ENV_MODE, Ant_IPC_ModeName(ipc_mode));
    }
    if (env && run_entry) env_upsert(&env, ANT_INTERNAL_RUN_ENV, run_entry);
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
  ant_process_stage_init(&cp->process, cp, on_process_exit, on_process_close);
  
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
      if (child_stdio_is_pipe(cp, i) && pipe) close_child_handle(cp, (uv_handle_t *)pipe);
    }

    Ant_List_Insert(&js->active_children, cp);
    ant_value_t child_obj = create_child_object(js, cp);
    if (is_err(child_obj)) return child_obj;
    if (stdio_spec.count > 3) child_set_stdio_array(js, cp, stdio_spec.count, NULL);
    js_set(js, cp->child_obj, "pid", Ant_Value_Undefined);
    if (stdio_spec.ipc >= 0) Ant_IPC_InstallClosed(js, cp->child_obj);
    child_schedule_spawn_result(js, cp);

    return cp->child_obj;
  }
  
  static const uv_read_cb read_cbs[] = { NULL, on_stdout_read, on_stderr_read };
  
  for (int i = CHILD_STREAM_STDIN; i <= CHILD_STREAM_STDERR; i++) {
    if (stdio_spec.mode[i] == STDIO_PIPE && read_cbs[i]) {
      uv_read_start((uv_stream_t *)child_pipe(cp, i), alloc_buffer, read_cbs[i]);
    } else if (stdio_spec.mode[i] != STDIO_PIPE) child_mark_closed(cp, i);
  }
  
  Ant_List_Insert(&js->active_children, cp);
  ant_value_t child_obj = create_child_object(js, cp);
  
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
  }
  child_schedule_spawn_result(js, cp);

  return cp->child_obj;
}

static ant_value_t builtin_spawn(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "spawn() requires a command");
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "Command must be a string");
  ant_value_t argv = nargs >= 2 && js_is_array(args[1]) ? args[1] : Ant_Value_Undefined;
  return child_spawn(js, args[0], argv, child_process_options_arg(args, nargs), NULL);
}

static ant_value_t exec_file_close_callback(ant_params_t);
static ant_value_t exec_spawn_error_capture(ant_params_t);

static void exec_output_encoding(ant_t *js, ant_value_t options, char out[SYNC_ENCODING_CAP]) {
  child_sync_output_encoding(js, options, out);
  if (out[0]) return;
  if (is_special_object(options) && !is_undefined(js_get(js, options, "encoding"))) return;
  memcpy(out, "utf8", 5);
}

static void exec_attach_callback(
  ant_t *js, child_process_t *cp, ant_value_t callback, ant_value_t command, bool capture_spawn_error
) {
  cp->exec_callback = callback;
  cp->exec_command = command;
  
  if (capture_spawn_error) eventemitter_add_listener(
    js, cp->child_obj, "error",
    js_heavy_mkfun(js, exec_spawn_error_capture, cp->child_obj), true
  );
  
  eventemitter_add_listener(
    js, cp->child_obj, "close",
    js_heavy_mkfun(js, exec_file_close_callback, cp->child_obj), true
  );
}

static ant_value_t builtin_exec(ant_params_t) {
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
  if (nargs >= 2 && is_special_object(args[1])) {
    ant_value_t cwd_val = js_get(js, args[1], "cwd");
    if (vtype(cwd_val) == kTypeString) {
      size_t cwd_len;
      char *cwd_s = js_getstr(js, cwd_val, &cwd_len);
      cwd = strndup(cwd_s, cwd_len);
    }
  }
  
  child_process_t *cp = calloc(1, sizeof(child_process_t));
  if (!cp) {
    free(cmd_str);
    if (cwd) free(cwd);
    return Ant_Error_CreateOutOfMemory(js);
  }
  
  cp->js = js;
  cp->use_shell = true;
  cp->cwd = cwd;
  cp->collect_output = true;
  exec_output_encoding(js, nargs >= 2 ? args[1] : Ant_Value_Undefined, cp->output_encoding);
  cp->promise = is_callable(callback) ? Ant_Value_Undefined : js_mkpromise(js);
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
    on_process_exit, on_process_close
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
    .cwd = cwd,
    .stdio = stdio,
    .stdio_count = 3,
  };
  cp->spawnargs = child_spawnargs_value(js, shell_args);
  int r = ant_process_stage_spawn(&cp->process, &spec);
  free(cmd_str);
  
  if (r < 0) {
    cp->spawn_error = r;
    cp->spawn_file = strdup("/bin/sh");

    for (int i = CHILD_STREAM_STDIN; i <= CHILD_STREAM_STDERR; i++) {
      uv_pipe_t *pipe = child_pipe(cp, i);
      child_mark_closed(cp, i);
      if (child_stdio_is_pipe(cp, i) && pipe) close_child_handle(cp, (uv_handle_t *)pipe);
    }

    Ant_List_Insert(&js->active_children, cp);
    ant_value_t child_obj = create_child_object(js, cp);
    if (is_err(child_obj)) return child_obj;
    js_set(js, cp->child_obj, "pid", Ant_Value_Undefined);

    if (is_callable(callback)) {
      exec_attach_callback(js, cp, callback, args[0], true);
      child_schedule_spawn_result(js, cp);
      return cp->child_obj;
    }

    child_schedule_spawn_result(js, cp);
    return cp->promise;
  }
  
  uv_read_start((uv_stream_t *)&cp->stdout_pipe, alloc_buffer, on_stdout_read);
  uv_read_start((uv_stream_t *)&cp->stderr_pipe, alloc_buffer, on_stderr_read);
  Ant_List_Insert(&js->active_children, cp);
  
  ant_value_t child_obj = create_child_object(js, cp);
  if (is_err(child_obj)) return child_obj;

  child_schedule_spawn_result(js, cp);
  if (is_callable(callback)) {
    exec_attach_callback(js, cp, callback, args[0], false);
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

static ant_value_t exec_callback_promisified_call(ant_params_t) {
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

static ant_value_t builtin_execFile(ant_params_t) {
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

  child = builtin_spawn(js, spawn_args, 3, Ant_Value_Undefined, call_this, call_func);
  if (vtype(child) != kTypeObject || !is_callable(callback)) return child;

  child_process_t *spawned = get_child_process(child);
  if (!spawned) return child;

  ant_value_t command = child_process_command_value(js, args[0], argv);
  if (vtype(command) != kTypeString) command = args[0];

  spawned->collect_output = true;
  exec_output_encoding(js, options, spawned->output_encoding);
  exec_attach_callback(js, spawned, callback, command, true);

  return child;
}

void child_sync_output_encoding(ant_t *js, ant_value_t options_arg, char out[SYNC_ENCODING_CAP]) {
  out[0] = '\0';
  if (!is_special_object(options_arg)) return;

  ant_value_t encoding_val = js_get(js, options_arg, "encoding");
  if (vtype(encoding_val) != kTypeString) return;

  size_t encoding_len = 0;
  char *encoding = js_getstr(js, encoding_val, &encoding_len);
  if (!encoding) return;

  if (encoding_len == 6 && strncmp(encoding, "buffer", 6) == 0) return;
  if (encoding_len >= SYNC_ENCODING_CAP) encoding_len = 0;
  
  memcpy(out, "utf8", 5);
  if (encoding_len > 0) {
    memcpy(out, encoding, encoding_len);
    out[encoding_len] = '\0';
  }
}

bool child_sync_value_bytes(ant_t *js, ant_value_t value, const char **out, size_t *len) {
  *out = NULL;
  *len = 0;

  if (vtype(value) == kTypeString) {
    *out = js_getstr(js, value, len);
    return *out != NULL;
  }

  const uint8_t *bytes = NULL;
  if (buffer_source_get_bytes(js, value, &bytes, len)) {
    *out = (const char *)bytes;
    return true;
  }

  return false;
}

ant_value_t child_sync_make_output(ant_t *js, const char *bytes, size_t len, const char *encoding) {
  if (encoding[0]) {
    ant_value_t str = Ant_Value_Undefined;
    if (buffer_bytes_to_string(js, (const uint8_t *)(bytes ? bytes : ""), len, encoding, strlen(encoding), &str))
      return str;
    return js_mkstr_utf8(js, bytes ? bytes : "", len);
  }

  ArrayBufferData *buffer = create_array_buffer_data(js, len);
  if (!buffer) return Ant_Error_CreateOutOfMemory(js);
  if (bytes && len > 0) memcpy(buffer->data, bytes, len);

  return create_typed_array(js, TYPED_ARRAY_UINT8, buffer, 0, len, js->builtins.buffer_proto);
}

ant_value_t child_sync_take_output(ant_t *js, ArrayBufferData **block, size_t len, const char *encoding) {
  if (encoding[0] || !*block) return child_sync_make_output(js, *block ? (const char *)(*block + 1) : NULL, len, encoding);

  ArrayBufferData *fitted = realloc(*block, sizeof(ArrayBufferData) + len);
  if (!fitted) return Ant_Error_CreateOutOfMemory(js);

  *block = NULL;
  ArrayBufferData *buffer = buffer_adopt_inline_block(js, fitted, len);
  return create_typed_array(js, TYPED_ARRAY_UINT8, buffer, 0, len, js->builtins.buffer_proto);
}

void child_sync_outcome_init(sync_outcome_t *o) {
  *o = (sync_outcome_t){
    .error = Ant_Value_Undefined,
    .status = Ant_Value_Null,
    .signal = Ant_Value_Null,
    .output = Ant_Value_Null,
    .pid = Ant_Value_FromNumber(0),
    .stdout_val = Ant_Value_Undefined,
    .stderr_val = Ant_Value_Undefined,
  };
}

static ant_value_t sync_outcome_object(ant_t *js, const sync_outcome_t *o) {
  ant_value_t result = Ant_Object_Create(js);
  if (!is_undefined(o->error)) js_set(js, result, "error", o->error);
  js_set(js, result, "status", o->status);
  js_set(js, result, "signal", o->signal);
  js_set(js, result, "output", o->output);
  js_set(js, result, "pid", o->pid);
  js_set(js, result, "stdout", o->stdout_val);
  js_set(js, result, "stderr", o->stderr_val);
  return result;
}

ant_value_t child_sync_error_result(ant_t *js, ant_value_t error, sync_outcome_t *o) {
  o->error = error;
  return sync_outcome_object(js, o);
}

ant_value_t child_sync_finish_outputs(
  ant_t *js, sync_outcome_t *o, ant_value_t stdout_val, ant_value_t stderr_val, int stdio_count
) {
  o->stdout_val = stdout_val;
  o->stderr_val = stderr_val;
  o->output = Ant_Array_Create(js);
  js_arr_push(js, o->output, Ant_Value_Null);
  js_arr_push(js, o->output, stdout_val);
  js_arr_push(js, o->output, stderr_val);
  for (int i = 3; i < stdio_count; i++) js_arr_push(js, o->output, Ant_Value_Null);
  return sync_outcome_object(js, o);
}


static ant_value_t builtin_spawnSync(ant_params_t) {
  sync_outcome_t outcome;
  return child_spawn_sync(js, args, nargs, false, &outcome);
}

static ant_value_t sync_result_error(
  ant_t *js, const sync_outcome_t *o, ant_value_t command_val, const char *api
) {
  ant_value_t spawn_error = o->error;
  bool failed_status = vtype(o->status) == kTypeNumber && (int)Ant_Value_AsNumberUnchecked(o->status) != 0;
  bool signalled = vtype(o->signal) == kTypeString;
  if (!is_object_type(spawn_error) && !failed_status && !signalled) return Ant_Value_Undefined;

  char message[512] = "";
  if (!is_object_type(spawn_error)) {
    size_t command_len = 0;
    char *command_str = vtype(command_val) == kTypeString ? js_getstr(js, command_val, &command_len) : NULL;
    const char *stderr_str = NULL;
    size_t stderr_len = 0;
    child_sync_value_bytes(js, o->stderr_val, &stderr_str, &stderr_len);

    if (stderr_len > 0) snprintf(
      message, sizeof(message), "Command failed: %.*s\n%.*s",
      (int)(command_len < 200 ? command_len : 200), command_str ? command_str : api,
      (int)(stderr_len < 250 ? stderr_len : 250), stderr_str
    );
    else snprintf(
      message, sizeof(message), "Command failed: %.*s",
      (int)(command_len < 200 ? command_len : 200), command_str ? command_str : api
    );
  }

  ant_value_t error = is_object_type(spawn_error)
    ? spawn_error
    : Ant_Error_Create(js, JS_ERR_GENERIC, message);
  if (!is_object_type(error)) return error;

  js_set(js, error, "status", o->status);
  js_set(js, error, "signal", o->signal);
  js_set(js, error, "stdout", o->stdout_val);
  js_set(js, error, "stderr", o->stderr_val);
  js_set(js, error, "pid", o->pid);
  js_set(js, error, "output", o->output);

  return error;
}

static void sync_echo_stderr(ant_t *js, const sync_outcome_t *o) {
  if (o->stdio_specified) return;

  const char *stderr_str = NULL;
  size_t stderr_len = 0;
  child_sync_value_bytes(js, o->stderr_val, &stderr_str, &stderr_len);

  size_t written = 0;
  while (stderr_str && written < stderr_len) {
    ssize_t n = write(STDERR_FILENO, stderr_str + written, stderr_len - written);
    if (n <= 0) break;
    written += (size_t)n;
  }
}

static ant_value_t builtin_execSync(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "execSync() requires a command");
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "Command must be a string");

  ant_value_t spawn_args[3];
  spawn_args[0] = args[0];
  spawn_args[1] = Ant_Value_Undefined;
  spawn_args[2] = nargs >= 2 ? args[1] : Ant_Value_Undefined;

  sync_outcome_t outcome;
  ant_value_t result = child_spawn_sync(js, spawn_args, 3, true, &outcome);
  if (vtype(result) != kTypeObject) return result;

  sync_echo_stderr(js, &outcome);

  ant_value_t error = sync_result_error(js, &outcome, args[0], "execSync");
  if (!is_object_type(error)) return outcome.stdout_val;

  return js_throw(js, error);
}

static ant_value_t builtin_execFileSync(ant_params_t) {
  ant_value_t argv = Ant_Value_Undefined;
  ant_value_t options = Ant_Value_Undefined;
  ant_value_t spawn_args[3];

  if (nargs < 1) return js_mkerr(js, "execFileSync() requires a file");
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "File must be a string");

  if (nargs >= 2) {
    if (js_is_array(args[1])) {
      argv = args[1];
      if (nargs >= 3 && is_special_object(args[2])) options = args[2];
    } else if (is_special_object(args[1])) options = args[1];
  }

  spawn_args[0] = args[0];
  spawn_args[1] = argv;
  spawn_args[2] = options;

  sync_outcome_t outcome;
  ant_value_t result = child_spawn_sync(js, spawn_args, 3, false, &outcome);
  if (vtype(result) != kTypeObject) return result;
  sync_echo_stderr(js, &outcome);

  ant_value_t command = child_process_command_value(js, args[0], argv);
  if (vtype(command) != kTypeString) command = args[0];

  ant_value_t error = sync_result_error(js, &outcome, command, "execFileSync");
  if (is_object_type(error)) return js_throw(js, error);

  return outcome.stdout_val;
}

static void fork_push_all(ant_t *js, ant_value_t out, ant_value_t arr) {
  if (!js_is_array(arr)) return;
  ant_offset_t len = js_arr_len(js, arr);
  for (ant_offset_t i = 0; i < len; i++) js_arr_push(js, out, js_arr_get(js, arr, i));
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

static ant_value_t builtin_fork(ant_params_t) {
  ant_value_t module_path = nargs > 0 ? args[0] : Ant_Value_Undefined;
  ant_value_t fork_args = nargs > 1 ? args[1] : Ant_Value_Undefined;
  ant_value_t options = nargs > 2 ? args[2] : Ant_Value_Undefined;

  if (vtype(module_path) != kTypeString)
    return Ant_Error_CreateInvalidArgType(js, "modulePath", "of type string", module_path);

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
  if (!js_truthy(js, exec_argv)) exec_argv = js_get(js, js_get(js, js_glob(js), "process"), "execArgv");

  ant_value_t argv = Ant_Array_Create(js);
  fork_push_all(js, argv, exec_argv);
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

ant_value_t child_process_library(ant_t *js) {
  ant_value_t lib = Ant_Object_CreateBare(js);
  
  ant_value_t exec_fn = Ant_Function_CreateWithData(js, builtin_exec, "exec", 3, Ant_Value_Undefined);
  ant_value_t exec_file_fn = Ant_Function_CreateWithData(js, builtin_execFile, "execFile", 4, Ant_Value_Undefined);
  
  child_process_init_constructor(js);
  
  js_set_symbol(js, exec_fn,
    "nodejs.util.promisify.custom",
    js_heavy_mkfun(js, exec_callback_promisified_call, exec_fn)
  );

  js_set_symbol(js, exec_file_fn,
    "nodejs.util.promisify.custom",
    js_heavy_mkfun(js, exec_callback_promisified_call, exec_file_fn)
  );
  
  js_set(js, lib, "ChildProcess", js->builtins.child_process_ctor);
  js_set(js, lib, "spawn", Ant_Function_CreateWithArity(builtin_spawn, 3));
  js_set(js, lib, "exec", exec_fn);
  js_set(js, lib, "execFile", exec_file_fn);
  js_set(js, lib, "execSync", Ant_Function_CreateWithArity(builtin_execSync, 2));
  js_set(js, lib, "execFileSync", Ant_Function_CreateWithArity(builtin_execFileSync, 3));
  js_set(js, lib, "spawnSync", Ant_Function_CreateWithArity(builtin_spawnSync, 3));
  js_set(js, lib, "fork", Ant_Function_CreateWithArity(builtin_fork, 1));
  js_set_tostringtag(js, lib, js_mkstr(js, "child_process", 13));
  
  return lib;
}

void cleanup_child_process_module(ant_t *js) {
  for (child_process_t *cp = js->active_children; cp; cp = cp->next) {
    Ant_IPC_Channel_Detach(cp->ipc);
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
    for (child_write_req_t *w = cp->pending_writes; w; w = w->next) mark(js, w->callback);
  }
}
