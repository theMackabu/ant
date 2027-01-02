#include <compat.h> // IWYU pragma: keep

#include <uv.h>
#include <ctype.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

#include "internal.h"
#include "gc/roots.h"
#include "modules/abort.h"
#include "modules/fs.h"
#include "modules/net.h"
#include "modules/process.h"
#include "child_process_internal.h"

static constexpr size_t CHILD_MAX_BUFFER_DEFAULT = 1024 * 1024;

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
      size_t arg_len = 0;
      char *arg = Ant_String_ToUTF8(js, &val, &arg_len);
      if (arg && memchr(arg, '\0', arg_len)) {
        for (int j = 0; j < i; j++) free(args[j]);
        free(args);
        *count = -1;
        js_mkerr_typed(js, JS_ERR_TYPE, "Child process arguments cannot contain NUL bytes");
        return NULL;
      }
      args[i] = strndup(arg ? arg : "", arg_len);
    } else args[i] = strdup("");
  }
  
  args[len] = NULL;
  *count = len;
  return args;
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

static char *env_entry(ant_t *js, ant_value_t env, ant_value_t name) {
  size_t key_len = 0;
  const char *key = js_getstr(js, name, &key_len);
  if (!key || key_len == 0 || memchr(key, '=', key_len)) return NULL;

  ant_value_t value = js_getprop_fallback_len(js, env, key, key_len);
  if (is_err(value) || is_undefined(value)) return NULL;

  ant_value_t text = vtype(value) == kTypeSymbol
    ? js_mkerr_typed(js, JS_ERR_TYPE, "Cannot convert a Symbol value to a string")
    : js_tostring_val(js, value);
  if (is_err(text)) return NULL;

  GC_ROOT_SCOPE(mark, js);
  GC_ROOT_PIN(js, text);
  GC_ROOT_PIN(js, name);

  size_t len = 0;
  const char *bytes = Ant_String_ToUTF8(js, &text, &len);
  key = Ant_String_ToUTF8(js, &name, &key_len);
  if (!bytes || !key) return NULL;

  if (memchr(key, '\0', key_len) || memchr(bytes, '\0', len)) {
    char label[128];
    snprintf(label, sizeof(label), "options.env['%.*s']", 100, key);
    Ant_Error_CreateInvalidArgValue(js, label, NULL, text);
    return NULL;
  }

  char *entry = malloc(key_len + len + 2);
  if (!entry) return NULL;
  
  memcpy(entry, key, key_len);
  entry[key_len] = '=';
  
  if (len > 0) memcpy(entry + key_len + 1, bytes, len);
  entry[key_len + len + 1] = '\0';
  
  return entry;
}

char **child_parse_env(ant_t *js, ant_value_t env_obj) {
  if (!js_truthy(js, env_obj)) return process_private_env_snapshot(js);

  ant_value_t keys = is_object_type(env_obj) ? js_for_in_keys(js, env_obj) : Ant_Array_Create(js);
  if (is_err(keys)) return NULL;

  GC_ROOT_SCOPE(mark, js);
  GC_ROOT_PIN(js, keys);
  ant_offset_t len = js_arr_len(js, keys);
  char **env = calloc((size_t)len + 1, sizeof(char *));
  size_t count = 0;

  for (ant_offset_t i = 0; env && i < len && !Ant_Exception_Pending(js); i++) {
    char *entry = env_entry(js, env_obj, js_arr_get(js, keys, i));
    if (entry) env[count++] = entry;
  }

  return env;
}

void child_free_env(char **env) {
  if (!env) return;
  for (size_t i = 0; env[i]; i++) free(env[i]);
  free(env);
}

void child_options_free(child_options_t *options) {
  free(options->cwd);
  free(options->shell);
  free(options->argv0);
  child_free_env(options->env);
}

static ant_value_t option_get(ant_t *js, ant_value_t options, const char *key) {
  ant_value_t value = js_get(js, options, key);
  return is_null(value) ? Ant_Value_Undefined : value;
}

static ant_value_t option_text(ant_t *js, const char *name, ant_value_t value, char **out) {
  size_t len = 0;
  const char *text = Ant_String_ToUTF8(js, &value, &len);
  if (text && memchr(text, '\0', len)) return Ant_Error_CreateInvalidArgValue(js, name, NULL, value);
  *out = strndup(text ? text : "", len);
  return *out ? Ant_Value_Undefined : Ant_Error_CreateOutOfMemory(js);
}

static ant_value_t option_integer(
  ant_t *js, const char *name, ant_value_t value, double min, double max, double *out
) {
  if (vtype(value) != kTypeNumber) return Ant_Error_CreateInvalidArgType(js, name, "of type number", value);

  *out = Ant_Value_AsNumberUnchecked(value);
  if (*out != trunc(*out) || !isfinite(*out)) return Ant_Error_CreateOutOfRange(js, name, "an integer", value);
  if (*out >= min && *out <= max) return Ant_Value_Undefined;

  char range[64];
  snprintf(range, sizeof(range), ">= %.0f && <= %.0f", min, max);
  return Ant_Error_CreateOutOfRange(js, name, range, value);
}

ant_value_t child_parse_signal(ant_t *js, ant_value_t value, const char *name, int *out) {
  char text[32] = "", message[64];

  if (vtype(value) == kTypeNumber) {
    double signal = Ant_Value_AsNumberUnchecked(value);
    *out = signal > 0 && signal < 128 && signal == trunc(signal) ? (int)signal : 0;
    if (process_signal_name(*out)) return Ant_Value_Undefined;
  } else if (vtype(value) == kTypeString) {
    size_t len = 0;
    const char *bytes = js_getstr(js, value, &len);
    snprintf(text, sizeof(text), "%.*s", (int)(len < sizeof(text) ? len : sizeof(text) - 1), bytes ? bytes : "");
    for (char *c = text; *c; c++) *c = (char)toupper((unsigned char)*c);
    if ((*out = process_signal_number(text)) > 0) return Ant_Value_Undefined;
  } else if (name) return Ant_Error_CreateInvalidArgType(js, name, "one of type string or number", value);

  js_cstr_t shown = js_to_cstr(js, value, text, sizeof(text));
  snprintf(message, sizeof(message), "Unknown signal: %.40s", shown.ptr);
  if (shown.needs_free) free((void *)shown.ptr);
  return js_mkerr_code(js, JS_ERR_TYPE, "ERR_UNKNOWN_SIGNAL", message);
}

static bool call_collects(child_call_t call) {
  return call != CHILD_CALL_SPAWN && call != CHILD_CALL_FORK;
}

static ant_value_t parse_limits(ant_t *js, ant_value_t options, child_call_t call, child_options_t *out) {
  ant_value_t timeout = option_get(js, options, "timeout"), result = timeout;
  double number = 0;

  if (is_err(timeout)) return timeout;
  if (!is_undefined(timeout)) {
    result = option_integer(js, "timeout", timeout, 0, 9007199254740991.0, &number);
    if (is_err(result)) return result;
    out->timeout = (uint64_t)number;
  }

  ant_value_t kill_signal = option_get(js, options, "killSignal");
  if (is_err(kill_signal)) return kill_signal;
  if (!is_undefined(kill_signal)) {
    result = child_parse_signal(js, kill_signal, "options.killSignal", &out->kill_signal);
    if (is_err(result)) return result;
  }

  ant_value_t max_buffer = call_collects(call) ? option_get(js, options, "maxBuffer") : Ant_Value_Undefined;
  if (is_err(max_buffer) || is_undefined(max_buffer)) return max_buffer;
  if (vtype(max_buffer) != kTypeNumber)
    return Ant_Error_CreateInvalidArgType(js, "options.maxBuffer", "of type number", max_buffer);

  number = Ant_Value_AsNumberUnchecked(max_buffer);
  if (!(number >= 0)) return Ant_Error_CreateOutOfRange(js, "options.maxBuffer", ">= 0", max_buffer);
  out->max_buffer = number >= (double)SIZE_MAX ? SIZE_MAX : (size_t)number;
  return Ant_Value_Undefined;
}

static ant_value_t parse_identity(ant_t *js, ant_value_t options, child_options_t *out) {
  static const struct { const char *key, *name; unsigned int flag; } ids[] = {
    { "uid", "options.uid", UV_PROCESS_SETUID },
    { "gid", "options.gid", UV_PROCESS_SETGID },
  };

  for (int i = 0; i < 2; i++) {
    ant_value_t value = option_get(js, options, ids[i].key);
    if (is_err(value)) return value;
    if (is_undefined(value)) continue;

    double id = 0;
    ant_value_t result = option_integer(js, ids[i].name, value, INT32_MIN, INT32_MAX, &id);
    if (is_err(result)) return result;
    out->flags |= ids[i].flag;
    if (i == 0) out->uid = (uv_uid_t)(int32_t)id;
    else out->gid = (uv_gid_t)(int32_t)id;
  }
  return Ant_Value_Undefined;
}

static ant_value_t parse_flags(ant_t *js, ant_value_t options, child_call_t call, child_options_t *out) {
  static const struct { const char *key, *name; unsigned int flag; } flags[] = {
    { "detached", "options.detached", UV_PROCESS_DETACHED },
    { "windowsHide", "options.windowsHide", UV_PROCESS_WINDOWS_HIDE },
    { "windowsVerbatimArguments", "options.windowsVerbatimArguments", UV_PROCESS_WINDOWS_VERBATIM_ARGUMENTS },
  };
  bool checked = call != CHILD_CALL_EXEC && call != CHILD_CALL_EXEC_FILE;

  for (size_t i = 0; i < sizeof(flags) / sizeof(*flags); i++) {
    ant_value_t value = option_get(js, options, flags[i].key);
    if (is_err(value)) return value;
    if (checked && !is_undefined(value) && vtype(value) != kTypeBool)
      return Ant_Error_CreateInvalidArgType(js, flags[i].name, "of type boolean", value);
    if (js_truthy(js, value)) out->flags |= flags[i].flag;
  }
  return Ant_Value_Undefined;
}

static ant_value_t parse_shell(ant_t *js, ant_value_t value, child_call_t call, child_options_t *out) {
  if (call == CHILD_CALL_FORK) return Ant_Value_Undefined;
  bool forced = call == CHILD_CALL_EXEC || call == CHILD_CALL_EXEC_SYNC;

  if (is_err(value)) return value;
  if (vtype(value) == kTypeString)
    return js_truthy(js, value) ? option_text(js, "options.shell", value, &out->shell) : Ant_Value_Undefined;
  if (!forced && !is_undefined(value) && vtype(value) != kTypeBool)
    return Ant_Error_CreateInvalidArgType(js, "options.shell", "one of type boolean or string", value);
  if (forced || js_truthy(js, value)) out->shell = strdup("/bin/sh");
  return Ant_Value_Undefined;
}

ant_value_t child_parse_options(ant_t *js, ant_value_t options, child_call_t call, child_options_t *out) {
  *out = (child_options_t){
    .signal = Ant_Value_Undefined,
    .kill_signal = SIGTERM,
    .max_buffer = CHILD_MAX_BUFFER_DEFAULT,
  };

  if (!is_special_object(options)) {
    out->env = process_private_env_snapshot(js);
    return parse_shell(js, Ant_Value_Undefined, call, out);
  }

  ant_value_t result = parse_limits(js, options, call, out);
  if (is_err(result)) return result;

  ant_value_t cwd = option_get(js, options, "cwd");
  if (is_err(cwd)) return cwd;
  if (!is_undefined(cwd)) {
    ant_value_t path = Ant_FS_CoercePath(js, cwd);
    if (is_err(path)) return path;
    if (is_undefined(path))
      return Ant_Error_CreateInvalidArgType(js, "options.cwd", "of type string or an instance of Buffer or URL", cwd);
    result = js_truthy(js, path) ? option_text(js, "options.cwd", path, &out->cwd) : Ant_Value_Undefined;
    if (is_err(result)) return result;
  }

  result = parse_flags(js, options, call, out);
  if (is_err(result)) return result;
  result = parse_identity(js, options, out);
  if (is_err(result)) return result;
  result = parse_shell(js, option_get(js, options, "shell"), call, out);
  if (is_err(result)) return result;

  ant_value_t argv0 = option_get(js, options, "argv0");
  if (is_err(argv0)) return argv0;
  if (!is_undefined(argv0)) {
    if (vtype(argv0) != kTypeString) return Ant_Error_CreateInvalidArgType(js, "options.argv0", "of type string", argv0);
    result = option_text(js, "options.argv0", argv0, &out->argv0);
    if (is_err(result)) return result;
  }

  bool sync = call == CHILD_CALL_SPAWN_SYNC || call == CHILD_CALL_EXEC_SYNC;
  out->signal = sync ? Ant_Value_Undefined : js_get(js, options, "signal");
  if (is_err(out->signal)) return out->signal;
  if (!is_undefined(out->signal) && !abort_signal_is_signal(out->signal))
    return Ant_Error_CreateInvalidArgType(js, "options.signal", "an instance of AbortSignal", out->signal);

  ant_value_t env = js_get(js, options, "env");
  if (is_err(env)) return env;
  out->env = child_parse_env(js, env);
  return Ant_Exception_Pending(js) ? Ant_Exception_Current(js) : Ant_Value_Undefined;
}

static const stdio_slot_t STDIO_SLOT_PIPE = { .mode = STDIO_PIPE, .fd = -1, .parent_fd = -1 };
static const stdio_slot_t STDIO_SLOT_IGNORE = { .mode = STDIO_IGNORE, .fd = -1, .parent_fd = -1 };

void child_stdio_spec_init(stdio_spec_t *spec) {
  *spec = (stdio_spec_t){ .count = CHILD_STDIO_STANDARD, .ipc = -1 };
  for (int i = 0; i < CHILD_STDIO_STANDARD; i++) spec->standard[i] = STDIO_SLOT_PIPE;
}

void child_stdio_close_pairs(stdio_spec_t *spec) {
  for (int i = CHILD_STDIO_STANDARD; i < spec->count; i++) {
    stdio_slot_t *slot = child_stdio_slot(spec, i);
    if (slot->mode != STDIO_PIPE) continue;
    if (slot->fd >= 0) child_close_fd(slot->fd);
    if (slot->parent_fd >= 0) child_close_fd(slot->parent_fd);
    slot->fd = slot->parent_fd = -1;
  }
}

void child_stdio_spec_free(stdio_spec_t *spec) {
  child_stdio_close_pairs(spec);
  free(spec->extra);
  spec->extra = NULL;
  spec->count = CHILD_STDIO_STANDARD;
}

static bool stdio_spec_resize(stdio_spec_t *spec, ant_offset_t len) {
  if (len <= CHILD_STDIO_STANDARD) return true;
  if (len > INT_MAX) return false;

  size_t extra = (size_t)len - CHILD_STDIO_STANDARD;
  if (!(spec->extra = calloc(extra, sizeof(*spec->extra)))) return false;

  for (size_t i = 0; i < extra; i++) spec->extra[i] = STDIO_SLOT_IGNORE;
  spec->count = (int)len;
  return true;
}

stdio_slot_t *child_stdio_slot(stdio_spec_t *spec, int index) {
  return index < CHILD_STDIO_STANDARD ? &spec->standard[index] : &spec->extra[index - CHILD_STDIO_STANDARD];
}

int child_stdio_source_fd(stdio_spec_t *spec, int index) {
  const stdio_slot_t *slot = child_stdio_slot(spec, index);
  return slot->mode == STDIO_INHERIT ? index : slot->fd;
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
  stdio_slot_t *slot = child_stdio_slot(spec, index);

  if (is_undefined(value) || is_null(value)) {
    slot->mode = index < CHILD_STDIO_STANDARD ? STDIO_PIPE : STDIO_IGNORE;
    return Ant_Value_Undefined;
  }

  if (vtype(value) == kTypeString) {
    const char *str = js_getstr(js, value, NULL);
    if (str && strcmp(str, "ignore") == 0) slot->mode = STDIO_IGNORE;
    else if (str && strcmp(str, "inherit") == 0) slot->mode = STDIO_INHERIT;
    else if (str && strcmp(str, "ipc") == 0) {
      if (spec->ipc >= 0) return js_mkerr_code(js, JS_ERR_GENERIC, "ERR_IPC_ONE_PIPE", "Child process can have only one IPC pipe");
      slot->mode = STDIO_IPC;
      spec->ipc = index;
    } else slot->mode = STDIO_PIPE;
    return Ant_Value_Undefined;
  }

  if (vtype(value) == kTypeNumber) {
    double fd = Ant_Value_AsNumberUnchecked(value);
    if (fd < 0 || fd > INT_MAX || fd != (double)(int)fd) return stdio_invalid_value(js, value);
    slot->mode = STDIO_FD;
    slot->fd = (int)fd;
    return Ant_Value_Undefined;
  }

  if (is_object_type(value)) {
    int fd = stdio_object_fd(js, value);
    if (fd >= 0) {
      slot->mode = STDIO_FD;
      slot->fd = fd;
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
    for (int i = CHILD_STREAM_STDIN; i <= CHILD_STREAM_STDERR; i++) spec->standard[i].mode = mode;
    return Ant_Value_Undefined;
  }

  if (vtype(stdio_val) != kTypeArray) return stdio_invalid_value(js, stdio_val);

  ant_offset_t len = js_arr_len(js, stdio_val);
  if (!stdio_spec_resize(spec, len)) return Ant_Error_CreateOutOfMemory(js);

  for (ant_offset_t i = 0; i < len; i++) {
    ant_value_t result = parse_stdio_entry(js, js_arr_get(js, stdio_val, i), (int)i, spec);
    if (is_err(result)) return result;
  }

  if (!allow_ipc && spec->ipc >= 0)
    return js_mkerr_code(js, JS_ERR_GENERIC, "ERR_IPC_SYNC_FORK", "IPC cannot be used with synchronous forks");

  return Ant_Value_Undefined;
}

void child_env_set(char ***env, const char *key, const char *value) {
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
