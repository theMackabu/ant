#ifndef _WIN32

#include <compat.h> // IWYU pragma: keep

#include <uv.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <limits.h>
#include <unistd.h>
#include <sys/wait.h>
#include <sys/select.h>
#include <signal.h>
#include <fcntl.h>

#include "ant.h"
#include "errors.h"
#include "internal.h"

#include "modules/process.h"
#include "child_process_internal.h"

static void close_if_valid(int fd) {
  if (fd >= 0) close(fd);
}

static void child_redirect_stdio_to_devnull(int fd, int flags) {
  int null_fd = open("/dev/null", flags);
  if (null_fd < 0) _exit(127);
  if (null_fd == fd) return;
  dup2(null_fd, fd);
  close(null_fd);
}

static bool append_sync_output(char **buf, size_t *len, size_t *cap, const char *data, size_t data_len) {
  if (data_len == 0) return true;

  if (*cap == 0) {
    *cap = 4096;
    *buf = malloc(*cap);
    if (!*buf) return false;
  }

  if (*len + data_len > *cap) {
    size_t new_cap = *cap;
    while (new_cap < *len + data_len) new_cap *= 2;
    char *new_buf = realloc(*buf, new_cap);
    if (!new_buf) return false;
    *buf = new_buf;
    *cap = new_cap;
  }

  memcpy(*buf + *len, data, data_len);
  *len += data_len;
  return true;
}

static uint64_t sync_now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

typedef struct {
  int fd;
  char *buf;
  size_t len;
  size_t cap;
  bool open;
} sync_reader_t;

typedef struct {
  pid_t pid;
  int timeout_ms;
  int kill_signal;
  size_t max_buffer;
  bool timed_out;
  bool over_buffer;
} sync_read_ctl_t;

static void sync_reader_init(sync_reader_t *reader, int fd) {
  *reader = (sync_reader_t){ .fd = fd, .open = fd >= 0 };
}

static bool sync_reader_pump(sync_reader_t *reader, sync_read_ctl_t *ctl) {
  char chunk[4096];
  
  ssize_t n = read(reader->fd, chunk, sizeof(chunk));
  if (n < 0 && (errno == EINTR || errno == EAGAIN)) return true;

  if (n <= 0) {
    close_if_valid(reader->fd);
    reader->open = false;
    return true;
  }

  size_t room = reader->len < ctl->max_buffer ? ctl->max_buffer - reader->len : 0;
  size_t take = (size_t)n < room ? (size_t)n : room;
  if (take < (size_t)n) ctl->over_buffer = true;

  return append_sync_output(&reader->buf, &reader->len, &reader->cap, chunk, take);
}

static void sync_reader_shutdown(sync_reader_t *reader) {
  if (!reader->open) return;
  close_if_valid(reader->fd);
  reader->open = false;
}

typedef struct {
  int fd;
  const char *data;
  size_t len;
  size_t written;
  bool open;
} sync_writer_t;

static void sync_writer_init(sync_writer_t *writer, int fd, const char *data, size_t len) {
  *writer = (sync_writer_t){ .fd = fd, .data = data, .len = len, .open = fd >= 0 };

  if (writer->open && (!data || len == 0)) {
    close_if_valid(fd);
    writer->open = false;
    return;
  }

  if (writer->open) fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
}

static void sync_writer_shutdown(sync_writer_t *writer) {
  if (!writer->open) return;
  close_if_valid(writer->fd);
  writer->open = false;
}

static void sync_writer_pump(sync_writer_t *writer) {
  size_t remaining = writer->len - writer->written;
  ssize_t n = write(writer->fd, writer->data + writer->written, remaining);

  if (n < 0) {
    if (errno == EINTR || errno == EAGAIN) return;
    sync_writer_shutdown(writer);
    return;
  }

  writer->written += (size_t)n;
  if (writer->written >= writer->len) sync_writer_shutdown(writer);
}

static bool read_sync_outputs(sync_reader_t *out, sync_reader_t *err, sync_writer_t *in, sync_read_ctl_t *ctl) {
  uint64_t deadline = ctl->timeout_ms > 0 ? sync_now_ms() + (uint64_t)ctl->timeout_ms : 0;

  while (out->open || err->open || in->open) {
    fd_set readfds, writefds;
    FD_ZERO(&readfds);
    FD_ZERO(&writefds);
    int max_fd = -1;

    sync_reader_t *sides[2] = { out, err };
    for (int i = 0; i < 2; i++) {
      if (!sides[i]->open) continue;
      FD_SET(sides[i]->fd, &readfds);
      if (sides[i]->fd > max_fd) max_fd = sides[i]->fd;
    }

    if (in->open) {
      FD_SET(in->fd, &writefds);
      if (in->fd > max_fd) max_fd = in->fd;
    }

    struct timeval tv;
    struct timeval *tv_ptr = NULL;

    if (deadline) {
      uint64_t now = sync_now_ms();
      if (now >= deadline) {
        if (ctl->pid > 0) kill(ctl->pid, ctl->kill_signal);
        ctl->timed_out = true;
        break;
      } else {
        uint64_t remaining = deadline - now;
        tv.tv_sec = (time_t)(remaining / 1000);
        tv.tv_usec = (suseconds_t)((remaining % 1000) * 1000);
        tv_ptr = &tv;
      }
    }

    int ready = select(max_fd + 1, &readfds, in->open ? &writefds : NULL, NULL, tv_ptr);
    if (ready < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    
    if (ready == 0) continue;
    if (in->open && FD_ISSET(in->fd, &writefds)) sync_writer_pump(in);

    for (int i = 0; i < 2; i++)
      if (sides[i]->open && FD_ISSET(sides[i]->fd, &readfds) && !sync_reader_pump(sides[i], ctl)) return false;

    if (ctl->over_buffer) {
      if (ctl->pid > 0) kill(ctl->pid, ctl->kill_signal);
      break;
    }
  }

  sync_writer_shutdown(in);
  sync_reader_shutdown(out);
  sync_reader_shutdown(err);

  return true;
}

static void free_sync_exec_args(char **exec_args, bool use_shell) {
  if (!exec_args) return;
  if (use_shell) {
    free(exec_args[0]);
    free(exec_args[1]);
    free(exec_args[2]);
  }
  free(exec_args);
}


typedef struct {
  char *command;
  char **args;
  int arg_count;
  char *cwd;
  char **env;
  char *shell;
  char **argv;
  bool argv_owned;
} sync_res_t;

static void sync_res_free(sync_res_t *res) {
  free_sync_exec_args(res->argv, res->argv_owned);
  free(res->command);
  free(res->cwd);
  free(res->shell);
  child_free_env(res->env);
  child_free_args(res->args, res->arg_count);
  *res = (sync_res_t){0};
}

typedef struct {
  int fds[3][2];
} sync_pipes_t;

static void sync_pipes_init(sync_pipes_t *pipes) {
  for (int i = 0; i < 3; i++) pipes->fds[i][0] = pipes->fds[i][1] = -1;
}

static void sync_pipes_close_all(sync_pipes_t *pipes) {
  for (int i = 0; i < 3; i++) {
    close_if_valid(pipes->fds[i][0]);
    close_if_valid(pipes->fds[i][1]);
    pipes->fds[i][0] = pipes->fds[i][1] = -1;
  }
}

static bool sync_pipes_open(sync_pipes_t *pipes, const stdio_spec_t *spec) {
  for (int i = 0; i < 3; i++) {
    if (spec->mode[i] != STDIO_PIPE) continue;
    if (pipe(pipes->fds[i]) < 0) return false;
    fcntl(pipes->fds[i][0], F_SETFD, FD_CLOEXEC);
    fcntl(pipes->fds[i][1], F_SETFD, FD_CLOEXEC);
  }
  return true;
}

typedef struct {
  const char *input;
  size_t input_len;
  bool use_shell;
  char encoding[SYNC_ENCODING_CAP];
  int timeout_ms;
  int kill_signal;
  size_t max_buffer;
  stdio_spec_t stdio;
  bool stdio_specified;
  char label[128];
} sync_opts_t;

static const size_t SYNC_MAX_BUFFER_DEFAULT = 1024 * 1024;

static int sync_parse_kill_signal(ant_t *js, ant_value_t value, int fallback) {
  if (vtype(value) == kTypeNumber) {
    int resolved = (int)Ant_Value_AsNumberUnchecked(value);
    return resolved > 0 ? resolved : fallback;
  }
  if (vtype(value) != kTypeString) return fallback;

  size_t len = 0;
  char *name = js_getstr(js, value, &len);

  char buf[32];
  if (!name || len >= sizeof(buf)) return fallback;

  memcpy(buf, name, len);
  buf[len] = '\0';

  int resolved = process_signal_number(buf);
  return resolved > 0 ? resolved : fallback;
}

static ant_value_t sync_parse_options(
  ant_t *js, ant_value_t options, bool force_shell, sync_opts_t *opts, sync_res_t *res
) {
  *opts = (sync_opts_t){
    .use_shell = force_shell,
    .kill_signal = SIGTERM,
    .max_buffer = SYNC_MAX_BUFFER_DEFAULT,
  };
  
  child_stdio_spec_init(&opts->stdio);
  if (!is_special_object(options)) return Ant_Value_Undefined;

  ant_value_t cwd_val = js_get(js, options, "cwd");
  if (vtype(cwd_val) == kTypeString) {
    size_t cwd_len = 0;
    char *cwd = js_getstr(js, cwd_val, &cwd_len);
    if (cwd) res->cwd = strndup(cwd, cwd_len);
  }

  child_sync_value_bytes(js, js_get(js, options, "input"), &opts->input, &opts->input_len);
  ant_value_t stdio_val = js_get(js, options, "stdio");
  opts->stdio_specified = !is_undefined(stdio_val);
  
  ant_value_t stdio_result = child_parse_stdio_option(js, stdio_val, &opts->stdio);
  if (is_err(stdio_result)) return stdio_result;
  res->env = child_parse_env(js, js_get(js, options, "env"));

  ant_value_t shell_val = js_get(js, options, "shell");
  if (vtype(shell_val) == kTypeString) {
    size_t shell_len = 0;
    char *shell = js_getstr(js, shell_val, &shell_len);
    if (shell && shell_len > 0) {
      res->shell = strndup(shell, shell_len);
      opts->use_shell = true;
    }
  } 
  
  else if (!opts->use_shell) opts->use_shell = js_truthy(js, shell_val);
  child_sync_output_encoding(js, options, opts->encoding);

  ant_value_t timeout_val = js_get(js, options, "timeout");
  if (vtype(timeout_val) == kTypeNumber) {
    double ms = Ant_Value_AsNumberUnchecked(timeout_val);
    if (ms > 0 && ms < (double)INT_MAX) opts->timeout_ms = (int)ms;
  }

  ant_value_t max_buffer_val = js_get(js, options, "maxBuffer");
  if (vtype(max_buffer_val) == kTypeNumber) {
    double bytes = Ant_Value_AsNumberUnchecked(max_buffer_val);
    if (bytes >= 0) opts->max_buffer = bytes >= (double)SIZE_MAX ? SIZE_MAX : (size_t)bytes;
  }

  opts->kill_signal = sync_parse_kill_signal(js, js_get(js, options, "killSignal"), SIGTERM);
  return Ant_Value_Undefined;
}

static bool sync_build_argv(sync_res_t *res, bool use_shell, size_t command_len) {
  int count = use_shell ? 3 : res->arg_count + 1;
  res->argv = calloc((size_t)count + 1, sizeof(char *));
  if (!res->argv) return false;

  if (!use_shell) {
    res->argv[0] = res->command;
    for (int i = 0; i < res->arg_count; i++) res->argv[i + 1] = res->args[i];
    return true;
  }

  size_t len = command_len + 1;
  for (int i = 0; i < res->arg_count; i++) len += strlen(res->args[i]) + 2;

  char *line = malloc(len);
  if (!line) return false;

  res->argv_owned = true;
  strcpy(line, res->command);
  for (int i = 0; i < res->arg_count; i++) {
    strcat(line, " ");
    strcat(line, res->args[i]);
  }

  res->argv[0] = strdup(res->shell ? res->shell : "/bin/sh");
  res->argv[1] = strdup("-c");
  res->argv[2] = line;

  return res->argv[0] && res->argv[1];
}

extern char **environ;

static void sync_child_fail(int report_fd) {
  int err = errno;
  if (report_fd >= 0) while (write(report_fd, &err, sizeof(err)) < 0 && errno == EINTR) {}
  _exit(127);
}

static void sync_child_exec(
  const sync_pipes_t *pipes, const sync_opts_t *opts, const sync_res_t *res, int report_fd
) {
  signal(SIGPIPE, SIG_DFL);
  if (res->cwd && chdir(res->cwd) != 0) sync_child_fail(report_fd);
  if (res->env) environ = res->env;

  const stdio_spec_t *spec = &opts->stdio;
  int source[CHILD_STDIO_MAX];

  for (int i = 0; i < spec->count; i++) {
    if (spec->mode[i] == STDIO_PIPE && i < 3) source[i] = i == CHILD_STREAM_STDIN ? pipes->fds[i][0] : pipes->fds[i][1];
    else source[i] = child_stdio_spec_source_fd(spec, i);
    if (source[i] >= 0 && source[i] != i && source[i] < spec->count) {
      source[i] = fcntl(source[i], F_DUPFD_CLOEXEC, spec->count);
      if (source[i] < 0) sync_child_fail(report_fd);
    }
  }

  for (int i = 0; i < spec->count; i++) {
    if (source[i] == i) fcntl(i, F_SETFD, 0);
    else if (source[i] >= 0) {
      if (dup2(source[i], i) < 0) sync_child_fail(report_fd);
    } else if (i < 3) child_redirect_stdio_to_devnull(i, i == CHILD_STREAM_STDIN ? O_RDONLY : O_WRONLY);
  }

  execvp(res->argv[0], res->argv);
  sync_child_fail(report_fd);
}

static int sync_report_pipe_read(int fd) {
  int err = 0;
  ssize_t n;
  while ((n = read(fd, &err, sizeof(err))) < 0 && errno == EINTR) {}
  close(fd);
  return n == (ssize_t)sizeof(err) ? err : 0;
}

static ant_value_t sync_build_spawn_error(
  ant_t *js, int child_errno, const sync_opts_t *opts, const sync_res_t *res, sync_outcome_t *outcome
) {
  char syscall[224];
  snprintf(syscall, sizeof(syscall), "spawnSync %s", opts->label);

  ant_value_t error = child_syscall_error(js, uv_translate_sys_error(child_errno), syscall, res->argv[0]);
  if (is_object_type(error)) {
    ant_value_t spawnargs = Ant_Array_Create(js);
    for (int i = 1; res->argv[i]; i++) js_arr_push(js, spawnargs, js_mkstr(js, res->argv[i], strlen(res->argv[i])));
    js_set(js, error, "spawnargs", spawnargs);
  }

  return child_sync_error_result(js, error, outcome);
}

static ant_value_t sync_build_result(
  ant_t *js, pid_t pid, int status, const sync_read_ctl_t *ctl, const sync_opts_t *opts,
  const sync_reader_t *out, const sync_reader_t *err, sync_outcome_t *outcome
) {
  ant_value_t stdout_val = opts->stdio.mode[CHILD_STREAM_STDOUT] == STDIO_PIPE
    ? child_sync_make_output(js, out->buf, out->len, opts->encoding)
    : Ant_Value_Null;
  if (is_err(stdout_val)) return stdout_val;

  ant_value_t stderr_val = opts->stdio.mode[CHILD_STREAM_STDERR] == STDIO_PIPE
    ? child_sync_make_output(js, err->buf, err->len, opts->encoding)
    : Ant_Value_Null;
  if (is_err(stderr_val)) return stderr_val;

  outcome->pid = Ant_Value_FromNumber((double)pid);

  int signal_code = WIFSIGNALED(status) ? WTERMSIG(status) : 0;
  if (signal_code) {
    const char *name = process_signal_name(signal_code);
    outcome->signal = name ? js_mkstr(js, name, strlen(name)) : Ant_Value_Null;
  } else outcome->status = Ant_Value_FromNumber((double)(WIFEXITED(status) ? WEXITSTATUS(status) : -1));

  int failure = ctl->timed_out ? UV_ETIMEDOUT : ctl->over_buffer ? UV_ENOBUFS : 0;
  if (failure) {
    char syscall[224];
    snprintf(syscall, sizeof(syscall), "spawnSync %s", opts->label);
    outcome->error = child_syscall_error(js, failure, syscall, NULL);
  }

  return child_sync_finish_outputs(js, outcome, stdout_val, stderr_val, opts->stdio.count);
}
ant_value_t child_spawn_sync(ant_native_params_t, bool force_shell, sync_outcome_t *outcome) {
  child_sync_outcome_init(outcome);
  if (nargs < 1) return js_mkerr(js, "spawnSync() requires a command");
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "Command must be a string");

  size_t command_len = 0;
  char *command = js_getstr(js, args[0], &command_len);
  if (!command) return js_mkerr(js, "Command must be a string");
  if (memchr(command, '\0', command_len))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Child process command cannot contain NUL bytes");

  sync_res_t res = {0};
  res.command = strndup(command, command_len);
  if (!res.command) return Ant_Error_CreateOutOfMemory(js);

  if (nargs >= 2 && js_is_array(args[1]))
    res.args = child_parse_args(js, args[1], &res.arg_count);
  if (res.arg_count < 0) {
    free(res.command);
    return Ant_Exception_Current(js);
  }

  sync_opts_t opts;
  ant_value_t parsed = sync_parse_options(js, child_process_options_arg(args, nargs), force_shell, &opts, &res);
  if (is_err(parsed)) {
    sync_res_free(&res);
    return parsed;
  }

  outcome->stdio_specified = opts.stdio_specified;
  if (opts.use_shell) snprintf(opts.label, sizeof(opts.label), "%s", res.shell ? res.shell : "/bin/sh");
  else snprintf(opts.label, sizeof(opts.label), "%.*s", (int)(command_len < 120 ? command_len : 120), command);

  if (!sync_build_argv(&res, opts.use_shell, command_len)) {
    sync_res_free(&res);
    return Ant_Error_CreateOutOfMemory(js);
  }

  sync_pipes_t pipes;
  sync_pipes_init(&pipes);

  if (!sync_pipes_open(&pipes, &opts.stdio)) {
    sync_pipes_close_all(&pipes);
    sync_res_free(&res);
    return js_mkerr(js, "Failed to create pipes");
  }

  int report[2] = { -1, -1 };
  if (uv_pipe(report, 0, 0) != 0) {
    sync_pipes_close_all(&pipes);
    sync_res_free(&res);
    return js_mkerr(js, "Failed to create pipes");
  }

  pid_t pid = fork();
  if (pid < 0) {
    close(report[0]);
    close(report[1]);
    sync_pipes_close_all(&pipes);
    sync_res_free(&res);
    return js_mkerr(js, "Fork failed");
  }
  if (pid == 0) {
    close(report[0]);
    sync_child_exec(&pipes, &opts, &res, report[1]);
  }

  close(report[1]);
  int child_errno = sync_report_pipe_read(report[0]);

  if (child_errno) {
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    sync_pipes_close_all(&pipes);
    ant_value_t result = sync_build_spawn_error(js, child_errno, &opts, &res, outcome);
    sync_res_free(&res);
    return result;
  }

  bool want_stdin = opts.stdio.mode[CHILD_STREAM_STDIN] == STDIO_PIPE;

  close_if_valid(pipes.fds[CHILD_STREAM_STDIN][0]);
  close_if_valid(pipes.fds[CHILD_STREAM_STDOUT][1]);
  close_if_valid(pipes.fds[CHILD_STREAM_STDERR][1]);

  sync_writer_t in;
  sync_writer_init(&in, want_stdin ? pipes.fds[CHILD_STREAM_STDIN][1] : -1, opts.input, opts.input_len);
  if (!want_stdin) close_if_valid(pipes.fds[CHILD_STREAM_STDIN][1]);

  sync_reader_t out, err;
  sync_reader_init(&out, pipes.fds[CHILD_STREAM_STDOUT][0]);
  sync_reader_init(&err, pipes.fds[CHILD_STREAM_STDERR][0]);

  sync_read_ctl_t ctl = {
    .pid = pid,
    .timeout_ms = opts.timeout_ms,
    .kill_signal = opts.kill_signal,
    .max_buffer = opts.max_buffer,
  };

  bool read_ok = read_sync_outputs(&out, &err, &in, &ctl);
  int status = 0;

  while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
  sync_res_free(&res);

  ant_value_t result = read_ok
    ? sync_build_result(js, pid, status, &ctl, &opts, &out, &err, outcome)
    : js_mkerr(js, "Failed to read process output");

  free(out.buf);
  free(err.buf);

  return result;
}

#endif
