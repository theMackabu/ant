#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "types.h"
#include "modules/buffer.h"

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

static constexpr uint8_t CHILD_STDIO_MAX = 64;
static constexpr uint8_t SYNC_ENCODING_CAP = 16;

typedef struct {
  stdio_mode_t mode[CHILD_STDIO_MAX];
  int fd[CHILD_STDIO_MAX];
  int count;
  int ipc;
} stdio_spec_t;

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

void child_free_env(char **env);
void child_free_args(char **args, int count);
void child_stdio_spec_init(stdio_spec_t *spec);
void child_sync_outcome_init(sync_outcome_t *o);
void try_free_child(child_process_t *cp);
void close_child_pipe(child_process_t *cp, child_stream_kind_t kind, bool stop_read);

char **child_parse_env(ant_t *js, ant_value_t env_obj);
char **child_parse_args(ant_t *js, ant_value_t arr, int *count);

int child_stdio_spec_source_fd(const stdio_spec_t *spec, int index);
void child_sync_output_encoding(ant_t *js, ant_value_t options_arg, char out[SYNC_ENCODING_CAP]);
bool child_sync_value_bytes(ant_t *js, ant_value_t value, const char **out, size_t *len);

ant_value_t child_end_impl(child_process_t *cp);
ant_value_t child_write_impl(ant_t *js, child_process_t *cp, ant_value_t data_arg, ant_value_t callback);
ant_value_t child_process_options_arg(ant_args_t);
ant_value_t child_parse_stdio_option(ant_t *js, ant_value_t stdio_val, stdio_spec_t *spec, bool allow_ipc);
ant_value_t child_sync_make_output(ant_t *js, const char *bytes, size_t len, const char *encoding);
ant_value_t child_sync_take_output(ant_t *js, ArrayBufferData **block, size_t len, const char *encoding);
ant_value_t child_sync_error_result(ant_t *js, ant_value_t error, sync_outcome_t *o);
ant_value_t child_syscall_error(ant_t *js, int uv_code, const char *syscall, const char *path);
ant_value_t child_spawn_sync(ant_native_params_t, bool force_shell, sync_outcome_t *outcome);
ant_value_t child_sync_finish_outputs(ant_t *js, sync_outcome_t *o, ant_value_t stdout_val, ant_value_t stderr_val, int stdio_count);
