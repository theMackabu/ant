#include <compat.h> // IWYU pragma: keep

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "child_process_internal.h"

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


ant_value_t child_builtin_spawnSync(ant_params_t) {
  sync_outcome_t outcome;
  return child_spawn_sync(js, args, nargs, CHILD_CALL_SPAWN_SYNC, &outcome);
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

ant_value_t child_builtin_execSync(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "execSync() requires a command");
  if (vtype(args[0]) != kTypeString) return js_mkerr(js, "Command must be a string");

  ant_value_t spawn_args[3];
  spawn_args[0] = args[0];
  spawn_args[1] = Ant_Value_Undefined;
  spawn_args[2] = nargs >= 2 ? args[1] : Ant_Value_Undefined;

  sync_outcome_t outcome;
  ant_value_t result = child_spawn_sync(js, spawn_args, 3, CHILD_CALL_EXEC_SYNC, &outcome);
  if (vtype(result) != kTypeObject) return result;

  sync_echo_stderr(js, &outcome);

  ant_value_t error = sync_result_error(js, &outcome, args[0], "execSync");
  if (!is_object_type(error)) return outcome.stdout_val;

  return js_throw(js, error);
}

ant_value_t child_builtin_execFileSync(ant_params_t) {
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
  ant_value_t result = child_spawn_sync(js, spawn_args, 3, CHILD_CALL_SPAWN_SYNC, &outcome);
  if (vtype(result) != kTypeObject) return result;
  sync_echo_stderr(js, &outcome);

  ant_value_t command = child_process_command_value(js, args[0], argv);
  if (vtype(command) != kTypeString) command = args[0];

  ant_value_t error = sync_result_error(js, &outcome, command, "execFileSync");
  if (is_object_type(error)) return js_throw(js, error);

  return outcome.stdout_val;
}
