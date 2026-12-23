#include <compat.h> // IWYU pragma: keep

#include <uv.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

#include "modules/net.h"
#include "modules/process.h"
#include "child_process_internal.h"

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
