#ifndef _WIN32

#include <compat.h> // IWYU pragma: keep

#include <uv.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <stddefer.h>
#include <string.h>
#include <limits.h>
#include <signal.h>

#include "ant.h"
#include "errors.h"
#include "internal.h"

#include "../process_stage.h"
#include "modules/process.h"
#include "child_process_internal.h"

static constexpr size_t SYNC_READ_SPILL = 4096;
static constexpr size_t SYNC_READ_MAX = 1u << 30;

typedef struct sync_run_s sync_run_t;

typedef struct {
  uv_pipe_t pipe;
  sync_run_t *run;
  ArrayBufferData *block;
  size_t len;
  size_t cap;
  bool open;
  char spill[SYNC_READ_SPILL];
} sync_reader_t;

struct sync_run_s {
  uv_loop_t loop;
  ant_process_stage_t process;
  uv_pipe_t stdin_pipe;
  uv_timer_t timer;
  uv_write_t write_req;
  sync_reader_t readers[2];
  size_t max_buffer;
  int64_t exit_status;
  int term_signal;
  int kill_signal;
  bool stdin_open;
  bool timer_open;
  bool timed_out;
  bool over_buffer;
  bool read_failed;
  bool exited;
};

static void sync_reader_close(sync_reader_t *reader) {
  if (!reader->open) return;
  reader->open = false;
  uv_close((uv_handle_t *)&reader->pipe, NULL);
}

static void sync_run_close_stdin(sync_run_t *run) {
  if (!run->stdin_open) return;
  run->stdin_open = false;
  uv_close((uv_handle_t *)&run->stdin_pipe, NULL);
}

static void sync_run_close_timer(sync_run_t *run) {
  if (!run->timer_open) return;
  run->timer_open = false;
  uv_close((uv_handle_t *)&run->timer, NULL);
}

static void sync_run_close_pipes(sync_run_t *run) {
  sync_run_close_stdin(run);
  sync_reader_close(&run->readers[0]);
  sync_reader_close(&run->readers[1]);
}

static void sync_run_kill(sync_run_t *run) {
  if (!run->exited) ant_process_stage_kill(&run->process, run->kill_signal);
  sync_run_close_pipes(run);
}

static void sync_reader_alloc(uv_handle_t *handle, size_t suggested_size, uv_buf_t *buf) {
  sync_reader_t *reader = handle->data;
  size_t room = reader->cap - reader->len;

  if (room == 0) *buf = uv_buf_init(reader->spill, SYNC_READ_SPILL);
  else *buf = uv_buf_init((char *)(reader->block + 1) + reader->len, (unsigned int)(room < SYNC_READ_MAX ? room : SYNC_READ_MAX));
}

static bool sync_reader_append_spill(sync_reader_t *reader, size_t len) {
  size_t new_cap = reader->cap ? reader->cap * 2 : SYNC_READ_SPILL;
  ArrayBufferData *new_block = realloc(reader->block, sizeof(ArrayBufferData) + new_cap);
  if (!new_block) return false;

  reader->block = new_block;
  reader->cap = new_cap;
  memcpy((char *)(reader->block + 1) + reader->len, reader->spill, len);

  return true;
}

static void sync_reader_read(uv_stream_t *stream, ssize_t nread, const uv_buf_t *buf) {
  sync_reader_t *reader = stream->data;
  sync_run_t *run = reader->run;

  if (nread < 0) {
    sync_reader_close(reader);
    return;
  }

  size_t room = reader->len < run->max_buffer ? run->max_buffer - reader->len : 0;
  size_t take = (size_t)nread < room ? (size_t)nread : room;

  if (take > 0 && buf->base == reader->spill && !sync_reader_append_spill(reader, take)) {
    run->read_failed = true;
    sync_run_close_pipes(run);
    return;
  }

  reader->len += take;
  if (take < (size_t)nread) {
    run->over_buffer = true;
    sync_run_kill(run);
  }
}

static void sync_run_wrote(uv_write_t *req, int status) {
  sync_run_close_stdin(req->data);
}

static void sync_run_timeout(uv_timer_t *timer) {
  sync_run_t *run = timer->data;
  run->timed_out = true;
  sync_run_kill(run);
}

static void sync_run_exited(ant_process_stage_t *stage, int64_t exit_status, int term_signal) {
  sync_run_t *run = stage->owner;
  run->exit_status = exit_status;
  run->term_signal = term_signal;
  run->exited = true;
  sync_run_close_timer(run);
}

typedef struct {
  const uint8_t *input;
  uint8_t *input_owned;
  size_t input_len;
  char encoding[SYNC_ENCODING_CAP];
  child_options_t run;
  stdio_spec_t stdio;
  bool stdio_specified;
  char label[128];
} sync_opts_t;

static ant_value_t sync_parse_options(ant_t *js, ant_value_t options, child_call_t call, sync_opts_t *opts) {
  *opts = (sync_opts_t){0};
  child_stdio_spec_init(&opts->stdio);
  
  ant_value_t parsed = child_parse_options(js, options, call, &opts->run);
  if (is_err(parsed) || !is_special_object(options)) return parsed;

  ant_value_t input = js_get(js, options, "input");
  if (vtype(input) == kTypeString) input = Ant_Buffer_EncodeString(js, input, Ant_Value_Undefined, &opts->input, &opts->input_len, &opts->input_owned);
  else buffer_source_get_bytes(js, input, &opts->input, &opts->input_len);
  if (is_err(input)) return input;

  child_sync_output_encoding(js, options, opts->encoding);
  
  ant_value_t stdio_val = js_get(js, options, "stdio");
  opts->stdio_specified = !is_undefined(stdio_val);
  return child_parse_stdio_option(js, stdio_val, &opts->stdio, false);
}

static ant_value_t sync_build_spawn_error(
  ant_t *js, int uv_code, const sync_opts_t *opts, char *const *argv, sync_outcome_t *outcome
) {
  char syscall[224];
  snprintf(syscall, sizeof(syscall), "spawnSync %s", opts->label);

  ant_value_t error = child_syscall_error(js, uv_code, syscall, opts->run.shell ? opts->run.shell : opts->label);
  if (is_object_type(error)) {
    ant_value_t spawnargs = Ant_Array_Create(js);
    for (int i = 1; argv[i]; i++) js_arr_push(js, spawnargs, js_mkstr(js, argv[i], strlen(argv[i])));
    js_set(js, error, "spawnargs", spawnargs);
  }

  return child_sync_error_result(js, error, outcome);
}

static ant_value_t sync_build_result(
  ant_t *js, sync_run_t *run, const sync_opts_t *opts, sync_outcome_t *outcome
) {
  sync_reader_t *out = &run->readers[0];
  sync_reader_t *err = &run->readers[1];

  ant_value_t stdout_val = opts->stdio.standard[CHILD_STREAM_STDOUT].mode == STDIO_PIPE
    ? child_sync_take_output(js, &out->block, out->len, opts->encoding)
    : Ant_Value_Null;
  if (is_err(stdout_val)) return stdout_val;

  ant_value_t stderr_val = opts->stdio.standard[CHILD_STREAM_STDERR].mode == STDIO_PIPE
    ? child_sync_take_output(js, &err->block, err->len, opts->encoding)
    : Ant_Value_Null;
  if (is_err(stderr_val)) return stderr_val;

  outcome->pid = Ant_Value_FromNumber((double)ant_process_stage_pid(&run->process));

  if (run->term_signal) {
    const char *name = process_signal_name(run->term_signal);
    outcome->signal = name ? js_mkstr(js, name, strlen(name)) : Ant_Value_Null;
  } else outcome->status = Ant_Value_FromNumber((double)run->exit_status);

  int failure = run->timed_out ? UV_ETIMEDOUT : run->over_buffer ? UV_ENOBUFS : 0;
  if (failure) {
    char syscall[224];
    snprintf(syscall, sizeof(syscall), "spawnSync %s", opts->label);
    outcome->error = child_syscall_error(js, failure, syscall, NULL);
  }

  return child_sync_finish_outputs(js, outcome, stdout_val, stderr_val, opts->stdio.count);
}

ant_value_t child_spawn_sync(ant_native_params_t, child_call_t call, sync_outcome_t *outcome) {
  child_sync_outcome_init(outcome);
  if (nargs < 1) return js_mkerr(js, "spawnSync() requires a command");
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "Command must be a string");

  size_t command_len = 0;
  char *command = Ant_String_ToUTF8(js, &args[0], &command_len);
  if (!command) return js_mkerr(js, "Command must be a string");
  if (memchr(command, '\0', command_len))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Child process command cannot contain NUL bytes");

  int arg_count = 0;
  char **spawn_args = nargs >= 2 && js_is_array(args[1]) ? child_parse_args(js, args[1], &arg_count) : NULL;
  if (arg_count < 0) return Ant_Exception_Current(js);
  defer child_free_args(spawn_args, arg_count);

  sync_opts_t opts;
  ant_value_t parsed = sync_parse_options(js, child_process_options_arg(args, nargs), call, &opts);
  defer child_stdio_spec_free(&opts.stdio);
  defer child_options_free(&opts.run);
  defer free(opts.input_owned);
  if (is_err(parsed)) return parsed;

  outcome->stdio_specified = opts.stdio_specified;
  char *file = opts.run.shell ? strdup(opts.run.shell) : strndup(command, command_len);
  defer free(file);

  char **argv = child_build_argv(&opts.run, command, command_len, spawn_args, arg_count);
  defer child_free_env(argv);
  uv_stdio_container_t *stdio = calloc((size_t)opts.stdio.count, sizeof(*stdio));
  defer free(stdio);

  if (!stdio || !argv || !file) return Ant_Error_CreateOutOfMemory(js);
  snprintf(opts.label, sizeof(opts.label), "%s", file);

  sync_run_t run = {
    .max_buffer = opts.run.max_buffer,
    .kill_signal = opts.run.kill_signal,
  };

  if (uv_loop_init(&run.loop) != 0) return js_mkerr(js, "Failed to create pipes");

  for (int i = 0; i < opts.stdio.count; i++) {
    int source_fd = child_stdio_source_fd(&opts.stdio, i);
    bool piped = i < CHILD_STDIO_STANDARD && opts.stdio.standard[i].mode == STDIO_PIPE;

    if (piped && i == CHILD_STREAM_STDIN) {
      uv_pipe_init(&run.loop, &run.stdin_pipe, 0);
      run.stdin_open = true;
      ant_process_stdio_create_pipe(&stdio[i], (uv_stream_t *)&run.stdin_pipe, true);
    } else if (piped) {
      sync_reader_t *reader = &run.readers[i - CHILD_STREAM_STDOUT];
      uv_pipe_init(&run.loop, &reader->pipe, 0);
      reader->pipe.data = reader;
      reader->run = &run;
      reader->open = true;
      ant_process_stdio_create_pipe(&stdio[i], (uv_stream_t *)&reader->pipe, false);
    } else if (source_fd >= 0) ant_process_stdio_inherit_fd(&stdio[i], source_fd);
    else ant_process_stdio_ignore(&stdio[i]);
  }

  ant_process_stage_init(&run.process, &run, sync_run_exited, NULL);
  ant_process_spawn_spec_t spec = {
    .loop = &run.loop,
    .file = file,
    .args = argv,
    .env = opts.run.env,
    .cwd = opts.run.cwd,
    .flags = opts.run.flags,
    .uid = opts.run.uid,
    .gid = opts.run.gid,
    .stdio = stdio,
    .stdio_count = opts.stdio.count,
  };

  int spawned = ant_process_stage_spawn(&run.process, &spec);
  if (spawned < 0) sync_run_close_pipes(&run);
  else {
    if (run.stdin_open && opts.input && opts.input_len > 0) {
      uv_buf_t input = { .base = (char *)opts.input, .len = opts.input_len };
      run.write_req.data = &run;
      if (uv_write(&run.write_req, (uv_stream_t *)&run.stdin_pipe, &input, 1, sync_run_wrote) != 0)
        sync_run_close_stdin(&run);
    } else sync_run_close_stdin(&run);

    for (int i = 0; i < 2; i++) {
      sync_reader_t *reader = &run.readers[i];
      if (reader->open && uv_read_start((uv_stream_t *)&reader->pipe, sync_reader_alloc, sync_reader_read) != 0)
        sync_reader_close(reader);
    }

    if (opts.run.timeout > 0) {
      uv_timer_init(&run.loop, &run.timer);
      run.timer.data = &run;
      run.timer_open = true;
      uv_timer_start(&run.timer, sync_run_timeout, opts.run.timeout, 0);
    }
  }

  uv_run(&run.loop, UV_RUN_DEFAULT);
  uv_loop_close(&run.loop);

  ant_value_t result;
  if (spawned < 0) result = sync_build_spawn_error(js, spawned, &opts, argv, outcome);
  else if (run.read_failed) result = js_mkerr(js, "Failed to read process output");
  else result = sync_build_result(js, &run, &opts, outcome);

  free(run.readers[0].block);
  free(run.readers[1].block);

  return result;
}

#endif
