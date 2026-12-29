#pragma once

#include <uv.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ant.h"
#include "ptr.h"
#include "types.h"
#include "internal.h"
#include "silver/vm.h"

#include "modules/buffer.h"
#include "modules/events.h"
#include "modules/async_context.h"
#include "../process_stage.h"

typedef enum {
  CHILD_STREAM_STDIN = 0,
  CHILD_STREAM_STDOUT = 1,
  CHILD_STREAM_STDERR = 2,
} child_stream_kind_t;

typedef enum: uint8_t {
  STDIO_PIPE = 0,
  STDIO_INHERIT,
  STDIO_IGNORE,
  STDIO_FD,
  STDIO_IPC,
} stdio_mode_t;

static constexpr uint8_t CHILD_STDIO_STANDARD = 3;
static constexpr uint8_t SYNC_ENCODING_CAP = 16;

typedef struct {
  stdio_mode_t mode;
  int fd;
  int parent_fd;
} stdio_slot_t;

typedef struct {
  stdio_slot_t standard[CHILD_STDIO_STANDARD];
  stdio_slot_t *extra;
  int count;
  int ipc;
} stdio_spec_t;

typedef enum: uint8_t {
  CHILD_CALL_SPAWN,
  CHILD_CALL_FORK,
  CHILD_CALL_EXEC_FILE,
  CHILD_CALL_EXEC,
  CHILD_CALL_SPAWN_SYNC,
  CHILD_CALL_EXEC_SYNC,
} child_call_t;

typedef struct {
  char *cwd;
  char *shell;
  char *argv0;
  char **env;
  ant_value_t signal;
  uint64_t timeout;
  size_t max_buffer;
  int kill_signal;
  unsigned int flags;
  uv_uid_t uid;
  uv_gid_t gid;
} child_options_t;

typedef struct {
  ant_value_t error;
  ant_value_t status;
  ant_value_t signal;
  ant_value_t output;
  ant_value_t pid;
  ant_value_t stdout_val;
  ant_value_t stderr_val;
  bool stdio_specified;
} sync_outcome_t;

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
  ant_value_t context;
  char *data;
  child_write_req_t *next;
  child_write_req_t **pprev;
};

struct child_process_s {
  ant_t *js;
  ant_process_stage_t process;
  
  uv_pipe_t stdin_pipe;
  uv_pipe_t stdout_pipe;
  uv_pipe_t stderr_pipe;
  uv_timer_t timer;
  
  ant_value_t child_obj;
  ant_value_t stdin_obj;
  ant_value_t stdout_obj;
  ant_value_t stderr_obj;
  ant_value_t promise;
  ant_value_t exec_callback;
  ant_value_t exec_command;
  ant_value_t exec_spawn_error;
  ant_value_t spawnargs;
  ant_value_t abort_signal;
  ant_value_t abort_listener;
  
  child_stream_ctx_t *stdin_ctx;
  child_stream_ctx_t *stdout_ctx;
  child_stream_ctx_t *stderr_ctx;
  child_write_req_t *pending_writes;
  ant_ipc_channel_t *ipc;
  ant_ipc_sent_t *ipc_sent;
  
  child_process_t *next;
  child_process_t **pprev;
  
  char *stdout_buf;
  char *stderr_buf;
  char *spawn_file;
  
  size_t stdout_len;
  size_t stdout_cap;
  size_t stderr_len;
  size_t stderr_cap;
  size_t max_buffer;
  int64_t exit_code;
  
  int term_signal;
  int pending_closes;
  int spawn_error;
  int kill_signal;
  
  char output_encoding[SYNC_ENCODING_CAP];
  stdio_mode_t stdio_modes[3];
  
  bool exited: 1;
  bool stdout_closed: 1;
  bool stderr_closed: 1;
  bool stdin_closed: 1;
  bool collect_output: 1;
  bool stdout_read_paused: 1;
  bool stderr_read_paused: 1;
  bool timer_open: 1;
  bool close_emitted: 1;
  bool close_after_handles: 1;
  bool keep_alive: 1;
  bool end_stdin_when_writes_finish: 1;
  bool suppress_stdin_errors: 1;
};

static constexpr uint32_t CHILD_PROCESS_NATIVE_TAG = Ant_NativeTag("CPRC");
static constexpr uint32_t CHILD_STREAM_NATIVE_TAG = Ant_NativeTag("CSTM");

static inline child_process_t *get_child_process(ant_value_t obj) {
  return (child_process_t *)js_get_native(obj, CHILD_PROCESS_NATIVE_TAG);
}

static inline child_stream_ctx_t *get_child_stream_ctx(ant_value_t obj) {
  return (child_stream_ctx_t *)js_get_native(obj, CHILD_STREAM_NATIVE_TAG);
}

void child_free_env(char **env);
void child_options_free(child_options_t *options);
void child_free_args(char **args, int count);
void child_stdio_spec_init(stdio_spec_t *spec);
void child_stdio_spec_free(stdio_spec_t *spec);
void child_stdio_close_pairs(stdio_spec_t *spec);
void child_sync_outcome_init(sync_outcome_t *o);
void try_free_child(child_process_t *cp);
void close_child_pipe(child_process_t *cp, child_stream_kind_t kind, bool stop_read);
void child_env_set(char ***env, const char *key, const char *value);

ant_value_t child_parse_options(ant_t *js, ant_value_t options, child_call_t call, child_options_t *out);
ant_value_t child_parse_signal(ant_t *js, ant_value_t value, const char *name, int *out);

int child_signal(child_process_t *cp, int signal);
bool child_limit_output(child_process_t *cp, child_stream_kind_t kind, size_t added);
void child_limits_start(child_process_t *cp, const child_options_t *options);
void child_timer_stop(child_process_t *cp);
void child_abort_stop(child_process_t *cp);
void child_discard(child_process_t *cp);

typedef struct {
  child_call_t call;
  ant_value_t stdio;
  const char *run_entry;
} child_spawn_request_t;

ant_value_t child_spawn(
  ant_t *js, ant_value_t command, ant_value_t argv,
  ant_value_t options, const child_spawn_request_t *request
);

char **child_parse_env(ant_t *js, ant_value_t env_obj);
char **child_build_argv(const child_options_t *options, const char *command, size_t command_len, char *const *args, int count);
char **child_parse_args(ant_t *js, ant_value_t arr, int *count);

stdio_slot_t *child_stdio_slot(stdio_spec_t *spec, int index);
int child_stdio_source_fd(stdio_spec_t *spec, int index);
void child_sync_output_encoding(ant_t *js, ant_value_t options_arg, char out[SYNC_ENCODING_CAP]);
bool child_sync_value_bytes(ant_t *js, ant_value_t value, const char **out, size_t *len);

ant_value_t child_end_impl(child_process_t *cp);
ant_value_t child_spawnargs_value(ant_t *js, char *const *argv);
ant_value_t child_write_impl(ant_t *js, child_process_t *cp, ant_value_t data_arg, ant_value_t callback);
ant_value_t child_process_options_arg(ant_args_t);
ant_value_t child_parse_stdio_option(ant_t *js, ant_value_t stdio_val, stdio_spec_t *spec, bool allow_ipc);
ant_value_t child_sync_make_output(ant_t *js, const char *bytes, size_t len, const char *encoding);
ant_value_t child_sync_take_output(ant_t *js, ArrayBufferData **block, size_t len, const char *encoding);
ant_value_t child_sync_error_result(ant_t *js, ant_value_t error, sync_outcome_t *o);
ant_value_t child_syscall_error(ant_t *js, int uv_code, const char *syscall, const char *path);
ant_value_t child_spawn_sync(ant_native_params_t, child_call_t call, sync_outcome_t *outcome);
ant_value_t child_sync_finish_outputs(ant_t *js, sync_outcome_t *o, ant_value_t stdout_val, ant_value_t stderr_val, int stdio_count);
ant_value_t child_create_object(ant_t *js, child_process_t *cp);
ant_value_t child_stream_create_object(ant_t *js, child_process_t *cp, child_stream_kind_t kind);

void child_close_fd(int fd);
void child_schedule_spawn_result(ant_t *js, child_process_t *cp);
void child_check_completion(child_process_t *cp);
void child_close_handle(child_process_t *cp, uv_handle_t *handle);
void child_on_process_exit(ant_process_stage_t *process, int64_t exit_status, int term_signal);
void child_on_process_close(ant_process_stage_t *process);
void child_set_stdio_array(ant_t *js, child_process_t *cp, stdio_spec_t *spec);
void child_stream_alloc(uv_handle_t *handle, size_t suggested_size, uv_buf_t *buf);
void child_stream_on_stdout_read(uv_stream_t *stream, ssize_t nread, const uv_buf_t *buf);
void child_stream_on_stderr_read(uv_stream_t *stream, ssize_t nread, const uv_buf_t *buf);

ant_value_t child_builtin_spawn(ant_params_t);
ant_value_t child_builtin_fork(ant_params_t);
ant_value_t child_process_command_value(ant_t *js, ant_value_t file, ant_value_t argv);
ant_value_t child_builtin_exec(ant_params_t);
ant_value_t child_exec_promisified_call(ant_params_t);
ant_value_t child_builtin_execFile(ant_params_t);
ant_value_t child_builtin_spawnSync(ant_params_t);
ant_value_t child_builtin_execSync(ant_params_t);
ant_value_t child_builtin_execFileSync(ant_params_t);

static inline void child_stream_call_callback(ant_t *js, ant_value_t callback, ant_args_t) {
  if (!is_callable(callback)) return;
  sv_vm_call(js->vm, js, callback, Ant_Value_Undefined, args, nargs, NULL, Ant_Value_Undefined);
}

static inline void emit_event(child_process_t *cp, const char *name, ant_args_t) {
  if (vtype(cp->child_obj) != kTypeObject) return;
  eventemitter_emit_args(cp->js, cp->child_obj, name, args, nargs);
}

static inline ant_value_t child_stream_obj(child_process_t *cp, child_stream_kind_t kind) {
switch (kind) {
  case CHILD_STREAM_STDIN: return cp->stdin_obj;
  case CHILD_STREAM_STDOUT: return cp->stdout_obj;
  case CHILD_STREAM_STDERR: return cp->stderr_obj;
  default: return Ant_Value_Undefined;
}}

static inline ant_value_t make_buffer_chunk(ant_t *js, const char *data, size_t len) {
  ArrayBufferData *ab = create_array_buffer_data(js, len);
  if (!ab) return Ant_Error_CreateOutOfMemory(js);
  if (len > 0 && data) memcpy(ab->data, data, len);
  return create_typed_array(js, TYPED_ARRAY_UINT8, ab, 0, len, js->builtins.buffer_proto);
}

static inline uv_pipe_t *child_pipe(child_process_t *cp, child_stream_kind_t kind) {
switch (kind) {
  case CHILD_STREAM_STDIN: return &cp->stdin_pipe;
  case CHILD_STREAM_STDOUT: return &cp->stdout_pipe;
  case CHILD_STREAM_STDERR: return &cp->stderr_pipe;
  default: return NULL;
}}

static inline bool child_stdio_is_pipe(child_process_t *cp, child_stream_kind_t kind) {
  return cp->stdio_modes[kind] == STDIO_PIPE;
}

static inline bool child_is_closed(child_process_t *cp, child_stream_kind_t kind) {
  switch (kind) {
    case CHILD_STREAM_STDIN: return cp->stdin_closed;
    case CHILD_STREAM_STDOUT: return cp->stdout_closed;
    case CHILD_STREAM_STDERR: return cp->stderr_closed;
    default: return true;
  }
}

static inline void child_mark_closed(child_process_t *cp, child_stream_kind_t kind) {
  switch (kind) {
    case CHILD_STREAM_STDIN: cp->stdin_closed = true; break;
    case CHILD_STREAM_STDOUT: cp->stdout_closed = true; break;
    case CHILD_STREAM_STDERR: cp->stderr_closed = true; break;
    default: break;
  }
}
