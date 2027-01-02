#ifdef _WIN32

#include <compat.h> // IWYU pragma: keep

#include <uv.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <stddefer.h>
#include <string.h>
#include <limits.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>

#include "ant.h"
#include "errors.h"
#include "internal.h"

#include "modules/buffer.h"
#include "modules/process.h"
#include "modules/self_start.h"
#include "child_process_internal.h"

static void win_close_handle(HANDLE *h) {
  if (*h && *h != INVALID_HANDLE_VALUE) CloseHandle(*h);
  *h = NULL;
}

static void win_close_handles(HANDLE *h) {
  for (int i = 0; i < 3; i++) win_close_handle(&h[i]);
}

static HANDLE win_inheritable_handle(HANDLE h) {
  HANDLE dup = NULL;
  if (!h || h == INVALID_HANDLE_VALUE) return NULL;
  if (!DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &dup, 0, TRUE, DUPLICATE_SAME_ACCESS)) return NULL;
  return dup;
}

static int win_sync_stdio_open(stdio_spec_t *spec, SECURITY_ATTRIBUTES *sa, HANDLE *child_end, HANDLE *parent_end) {
  for (int i = CHILD_STREAM_STDIN; i <= CHILD_STREAM_STDERR; i++)
    if (spec->standard[i].mode == STDIO_PIPE) {
      HANDLE read_end = NULL, write_end = NULL;
      if (!CreatePipe(&read_end, &write_end, sa, 0)) return uv_translate_sys_error(GetLastError());
      child_end[i] = i == CHILD_STREAM_STDIN ? read_end : write_end;
      parent_end[i] = i == CHILD_STREAM_STDIN ? write_end : read_end;
      SetHandleInformation(parent_end[i], HANDLE_FLAG_INHERIT, 0);
    } else if (spec->standard[i].mode == STDIO_IGNORE) {
      DWORD access = i == CHILD_STREAM_STDIN ? GENERIC_READ : GENERIC_WRITE;
      HANDLE h = CreateFileA("NUL", access, FILE_SHARE_READ | FILE_SHARE_WRITE, sa, OPEN_EXISTING, 0, NULL);
      if (h == INVALID_HANDLE_VALUE) return uv_translate_sys_error(GetLastError());
      child_end[i] = h;
    } else {
      child_end[i] = win_inheritable_handle(uv_get_osfhandle(child_stdio_source_fd(spec, i)));
      if (!child_end[i] && spec->standard[i].mode == STDIO_FD) return UV_EBADF;
    }
  return 0;
}

typedef struct {
  HANDLE pipe;
  HANDLE thread;
  char *buf;
  size_t len;
  bool ok;
} win_sync_reader_t;

static DWORD WINAPI win_sync_reader_main(LPVOID arg) {
  win_sync_reader_t *r = arg;
  size_t cap = 4096;
  char chunk[4096];
  DWORD n;

  r->buf = malloc(cap);
  r->len = 0;
  r->ok = r->buf != NULL;

  while (r->ok && ReadFile(r->pipe, chunk, sizeof(chunk), &n, NULL) && n > 0) {
    if (r->len + n > cap) {
      while (r->len + n > cap) cap *= 2;
      char *grown = realloc(r->buf, cap);
      if (!grown) {
        r->ok = false;
        break;
      }
      r->buf = grown;
    }
    memcpy(r->buf + r->len, chunk, n);
    r->len += n;
  }
  return 0;
}

static bool win_sync_reader_start(win_sync_reader_t *r, HANDLE pipe) {
  *r = (win_sync_reader_t){ .pipe = pipe, .ok = true };
  if (!pipe) return true;
  r->thread = CreateThread(NULL, 0, win_sync_reader_main, r, 0, NULL);
  return r->thread != NULL;
}

static void win_sync_thread_join(HANDLE *thread, bool cancel) {
  if (!*thread) return;
  while (WaitForSingleObject(*thread, cancel ? 50 : INFINITE) == WAIT_TIMEOUT) CancelSynchronousIo(*thread);
  CloseHandle(*thread);
  *thread = NULL;
}

typedef struct {
  HANDLE thread;
  HANDLE pipe;
  const char *data;
  size_t len;
} win_sync_writer_t;

static DWORD WINAPI win_sync_writer_main(LPVOID arg) {
  win_sync_writer_t *w = arg;

  while (w->len > 0) {
    DWORD n = 0;
    DWORD want = w->len > INT_MAX ? INT_MAX : (DWORD)w->len;
    if (!WriteFile(w->pipe, w->data, want, &n, NULL) || n == 0) break;
    w->data += n;
    w->len -= n;
  }

  CloseHandle(w->pipe);
  return 0;
}

static bool win_sync_writer_start(win_sync_writer_t *w, HANDLE *pipe, const char *data, size_t len) {
  *w = (win_sync_writer_t){ .pipe = *pipe, .data = data, .len = data ? len : 0 };
  *pipe = NULL;
  if (!w->pipe) return true;

  if (w->len > 0) w->thread = CreateThread(NULL, 0, win_sync_writer_main, w, 0, NULL);
  if (w->thread) return true;

  CloseHandle(w->pipe);
  return w->len == 0;
}

static WCHAR *win_wide(const char *s, int len) {
  int n = MultiByteToWideChar(CP_UTF8, 0, s, len, NULL, 0);
  if (n <= 0) return NULL;
  WCHAR *wide = malloc((size_t)n * sizeof(WCHAR));
  if (wide) MultiByteToWideChar(CP_UTF8, 0, s, len, wide, n);
  return wide;
}

static WCHAR *win_env_block(char **env) {
  size_t len = env[0] ? 1 : 2;
  for (char **e = env; *e; e++) len += strlen(*e) + 1;

  char *block = calloc(len, 1);
  if (!block) return NULL;

  char *p = block;
  for (char **e = env; *e; e++) {
    size_t n = strlen(*e) + 1;
    memcpy(p, *e, n);
    p += n;
  }

  WCHAR *wide = win_wide(block, (int)len);
  free(block);
  return wide;
}

static char *win_quote_arg(char *out, const char *arg) {
  if (*arg && !strpbrk(arg, " \t\"")) {
    size_t len = strlen(arg);
    memcpy(out, arg, len);
    return out + len;
  }

  size_t slashes = 0;
  *out++ = '"';
  for (; *arg; arg++) {
    if (*arg == '\\') {
      slashes++;
      continue;
    }
    size_t emit = *arg == '"' ? slashes * 2 + 1 : slashes;
    memset(out, '\\', emit);
    out += emit;
    *out++ = *arg;
    slashes = 0;
  }
  memset(out, '\\', slashes * 2);
  out += slashes * 2;
  *out++ = '"';
  return out;
}

static void win_sync_spawn_free(WCHAR *cmdline, WCHAR *cwd, WCHAR *env, char *cmd_str) {
  free(cmdline);
  free(cwd);
  free(env);
  free(cmd_str);
}

ant_value_t child_spawn_sync(ant_native_params_t, child_call_t call, sync_outcome_t *outcome) {
  child_sync_outcome_init(outcome);
  if (nargs < 1) return js_mkerr(js, "spawnSync() requires a command");
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "Command must be a string");

  size_t cmd_len;
  char *cmd = Ant_String_ToUTF8(js, &args[0], &cmd_len);
  char *cmd_str = strndup(cmd, cmd_len);

  char **spawn_args = NULL;
  int spawn_argc = 0;
  
  const uint8_t *input = NULL;
  uint8_t *input_owned = NULL;
  defer free(input_owned);
  
  size_t input_len = 0;
  bool use_shell = call == CHILD_CALL_EXEC_SYNC;
  char *cwd = NULL;
  DWORD timeout_ms = INFINITE;
  
  ant_value_t options_arg = child_process_options_arg(args, nargs);
  stdio_spec_t stdio_spec;
  child_stdio_spec_init(&stdio_spec);
  defer child_stdio_spec_free(&stdio_spec);

  if (nargs >= 2 && js_is_array(args[1])) spawn_args = child_parse_args(js, args[1], &spawn_argc);
  if (spawn_argc < 0) {
    free(cmd_str);
    return Ant_Exception_Current(js);
  }

  if (is_special_object(options_arg)) {
    ant_value_t input_val = js_get(js, options_arg, "input");
    
    if (vtype(input_val) == kTypeString) Ant_Buffer_EncodeString(js, input_val, Ant_Value_Undefined, &input, &input_len, &input_owned);
    if (!use_shell) use_shell = js_truthy(js, js_get(js, options_arg, "shell"));
    
    ant_value_t stdio_val = js_get(js, options_arg, "stdio");
    outcome->stdio_specified = !is_undefined(stdio_val);
    
    ant_value_t stdio_result = child_parse_stdio_option(js, stdio_val, &stdio_spec, false);
    if (is_err(stdio_result)) {
      free(cmd_str);
      child_free_args(spawn_args, spawn_argc);
      return stdio_result;
    }

    ant_value_t cwd_val = js_get(js, options_arg, "cwd");
    if (vtype(cwd_val) == kTypeString) {
      size_t cwd_len = 0;
      char *cwd_s = Ant_String_ToUTF8(js, &cwd_val, &cwd_len);
      if (cwd_s) cwd = strndup(cwd_s, cwd_len);
    }

    ant_value_t timeout_val = js_get(js, options_arg, "timeout");
    if (vtype(timeout_val) == kTypeNumber) {
      double ms = Ant_Value_AsNumberUnchecked(timeout_val);
      if (ms > 0 && ms < (double)INT_MAX) timeout_ms = (DWORD)ms;
    }
  }

  char **env = child_parse_env(
    js, is_special_object(options_arg) ? js_get(js, options_arg, "env") : Ant_Value_Undefined
  );

  if (Ant_Exception_Pending(js)) {
    free(cmd_str);
    free(cwd);
    child_free_args(spawn_args, spawn_argc);
    child_free_env(env);
    return Ant_Exception_Current(js);
  }

  char syscall[224];
  snprintf(syscall, sizeof(syscall), "spawnSync %.*s", (int)(cmd_len < 120 ? cmd_len : 120), cmd_str);

  size_t cmdline_len = cmd_len * 2 + 3;
  for (int i = 0; i < spawn_argc; i++) cmdline_len += strlen(spawn_args[i]) * 2 + 3;

  char *raw_cmdline = malloc(cmdline_len);
  char *cmdline = raw_cmdline;

  if (raw_cmdline) {
    char *p = raw_cmdline;
    if (use_shell) {
      memcpy(p, cmd_str, cmd_len);
      p += cmd_len;
    } else p = win_quote_arg(p, cmd_str);

    for (int i = 0; i < spawn_argc; i++) {
      *p++ = ' ';
      if (use_shell) {
        size_t arg_len = strlen(spawn_args[i]);
        memcpy(p, spawn_args[i], arg_len);
        p += arg_len;
      } else p = win_quote_arg(p, spawn_args[i]);
    }
    *p = '\0';
  }

  if (raw_cmdline && use_shell) {
    const char *shell = getenv("COMSPEC");
    if (!shell || !shell[0]) shell = "cmd.exe";
    size_t shell_len = strlen(shell) + strlen(raw_cmdline) + 16;
    cmdline = malloc(shell_len);
    if (cmdline) snprintf(cmdline, shell_len, "%s /d /s /c \"%s\"", shell, raw_cmdline);
  }

  WCHAR *wide_cmdline = cmdline ? win_wide(cmdline, -1) : NULL;
  WCHAR *wide_cwd = cwd ? win_wide(cwd, -1) : NULL;
  char **marked_env = Ant_SelfStart_ChildEnv(env);
  
  WCHAR *wide_env = env || marked_env ? win_env_block(marked_env ? marked_env : env) : NULL;
  free(marked_env);
  
  bool converted = wide_cmdline && (!cwd || wide_cwd) && (!env || wide_env);
  if (cmdline != raw_cmdline) free(cmdline);
  
  free(raw_cmdline);
  free(cwd);
  
  child_free_env(env);
  child_free_args(spawn_args, spawn_argc);

  if (!converted) {
    win_sync_spawn_free(wide_cmdline, wide_cwd, wide_env, cmd_str);
    return Ant_Error_CreateOutOfMemory(js);
  }
  
  SECURITY_ATTRIBUTES sa = { sizeof(SECURITY_ATTRIBUTES), NULL, TRUE };
  HANDLE child_end[3] = { NULL, NULL, NULL };
  HANDLE parent_end[3] = { NULL, NULL, NULL };

  int stdio_rc = win_sync_stdio_open(&stdio_spec, &sa, child_end, parent_end);
  if (stdio_rc < 0) {
    win_close_handles(child_end);
    win_close_handles(parent_end);

    ant_value_t result = stdio_rc == UV_EBADF
      ? child_sync_error_result(js, child_syscall_error(js, stdio_rc, syscall, cmd_str), outcome)
      : js_mkerr(js, "Failed to create pipes");

    win_sync_spawn_free(wide_cmdline, wide_cwd, wide_env, cmd_str);
    return result;
  }
  
  STARTUPINFOW si = {0};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = child_end[CHILD_STREAM_STDIN];
  si.hStdOutput = child_end[CHILD_STREAM_STDOUT];
  si.hStdError = child_end[CHILD_STREAM_STDERR];
  
  PROCESS_INFORMATION pi = {0};
  DWORD flags = wide_env ? CREATE_UNICODE_ENVIRONMENT : 0;
  BOOL success = CreateProcessW(NULL, wide_cmdline, NULL, NULL, TRUE, flags, wide_env, wide_cwd, &si, &pi);
  DWORD spawn_error = success ? 0 : GetLastError();

  win_close_handles(child_end);
  
  if (!success) {
    win_close_handles(parent_end);
    ant_value_t error = child_syscall_error(js, uv_translate_sys_error((int)spawn_error), syscall, cmd_str);
    win_sync_spawn_free(wide_cmdline, wide_cwd, wide_env, cmd_str);
    return child_sync_error_result(js, error, outcome);
  }

  win_sync_spawn_free(wide_cmdline, wide_cwd, wide_env, cmd_str);
  
  win_sync_reader_t out, err;
  win_sync_writer_t in;
  bool started = win_sync_reader_start(&out, parent_end[CHILD_STREAM_STDOUT]);
  
  started = win_sync_reader_start(&err, parent_end[CHILD_STREAM_STDERR]) && started;
  started = win_sync_writer_start(&in, &parent_end[CHILD_STREAM_STDIN], (const char *)input, input_len) && started;
  if (!started) TerminateProcess(pi.hProcess, 1);

  bool timed_out = WaitForSingleObject(pi.hProcess, timeout_ms) == WAIT_TIMEOUT;
  if (timed_out) {
    TerminateProcess(pi.hProcess, 1);
    WaitForSingleObject(pi.hProcess, INFINITE);
  }

  win_sync_thread_join(&in.thread, true);
  win_sync_thread_join(&out.thread, timed_out);
  win_sync_thread_join(&err.thread, timed_out);
  win_close_handles(parent_end);
  
  char *stdout_buf = out.buf, *stderr_buf = err.buf;
  size_t stdout_len = out.len, stderr_len = err.len;
  bool read_ok = started && out.ok && err.ok;
  
  DWORD exit_code = 0;
  GetExitCodeProcess(pi.hProcess, &exit_code);
  DWORD pid = pi.dwProcessId;
  
  CloseHandle(pi.hProcess);
  CloseHandle(pi.hThread);
  
  if (!read_ok) {
    free(stdout_buf);
    free(stderr_buf);
    return js_mkerr(js, "Failed to read process output");
  }
  
  char encoding[SYNC_ENCODING_CAP];
  child_sync_output_encoding(js, options_arg, encoding);

  ant_value_t stdout_val = child_sync_make_output(js, stdout_buf, stdout_len, encoding);
  if (is_err(stdout_val)) {
    free(stdout_buf);
    free(stderr_buf);
    return stdout_val;
  }

  ant_value_t stderr_val = child_sync_make_output(js, stderr_buf, stderr_len, encoding);
  if (is_err(stderr_val)) {
    free(stdout_buf);
    free(stderr_buf);
    return stderr_val;
  }

  if (timed_out) {
    ant_value_t kill_signal = is_special_object(options_arg) ? js_get(js, options_arg, "killSignal") : Ant_Value_Undefined;
    outcome->signal = vtype(kill_signal) == kTypeString ? kill_signal : js_mkstr(js, "SIGTERM", 7);
    outcome->error = child_syscall_error(js, UV_ETIMEDOUT, syscall, NULL);
  } else outcome->status = Ant_Value_FromNumber((double)exit_code);

  outcome->pid = Ant_Value_FromNumber((double)pid);
  ant_value_t result = child_sync_finish_outputs(js, outcome, stdout_val, stderr_val, 3);

  if (stdout_buf) free(stdout_buf);
  if (stderr_buf) free(stderr_buf);

  return result;
}

#endif
