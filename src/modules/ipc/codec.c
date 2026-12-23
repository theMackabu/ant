#include <compat.h> // IWYU pragma: keep

#include <stdlib.h>
#include <string.h>

#include "ant.h"
#include "errors.h"
#include "internal.h"

#include "esm/loader.h"
#include "gc/roots.h"
#include "silver/vm.h"
#include "modules/buffer.h"
#include "modules/json.h"
#include "ipc_internal.h"

static constexpr char IPC_CODEC_MODULE[] = "ant:internal/ipc_codec";
static constexpr size_t IPC_FRAME_HEADER = 4;
static constexpr size_t IPC_BUFFER_KEEP = 1024 * 1024;

ant_value_t Ant_IPC_ParseSerialization(ant_t *js, ant_value_t value, ant_ipc_mode_t *mode) {
  *mode = ANT_IPC_JSON;
  if (!js_truthy(js, value)) return Ant_Value_Undefined;

  const char *str = vtype(value) == kTypeString ? js_getstr(js, value, NULL) : NULL;
  if (str && strcmp(str, "json") == 0) return Ant_Value_Undefined;

  if (!str || strcmp(str, "advanced") != 0)
    return Ant_Error_CreateInvalidArgValue(js, "options.serialization", "undefined, 'json', 'advanced'", value);

  *mode = ANT_IPC_ADVANCED;
  return Ant_Value_Undefined;
}

const char *Ant_IPC_ModeName(ant_ipc_mode_t mode) {
  return mode == ANT_IPC_ADVANCED ? "advanced" : "json";
}

static bool Codec_Load(ant_ipc_channel_t *ch) {
  ant_t *js = ch->js;
  if (is_callable(ch->serialize_fn) && is_callable(ch->deserialize_fn)) return true;

  ant_value_t ns = js_esm_import_sync_cstr(js, IPC_CODEC_MODULE, sizeof(IPC_CODEC_MODULE) - 1);
  if (is_err(ns) || !is_object_type(ns)) return false;

  ch->serialize_fn = js_get(js, ns, "serialize");
  ch->deserialize_fn = js_get(js, ns, "deserialize");
  return is_callable(ch->serialize_fn) && is_callable(ch->deserialize_fn);
}

ipc_payload_t *IPC_Payload_Retain(ipc_payload_t *payload) {
  payload->refs++;
  return payload;
}

void IPC_Payload_Release(ipc_payload_t *payload) {
  if (payload && --payload->refs == 0) free(payload);
}

static ant_value_t Codec_Copy(ant_t *js, const char *bytes, size_t len, bool newline, ipc_payload_t **out) {
  ipc_payload_t *payload = malloc(sizeof(*payload) + len + newline);
  if (!payload) return Ant_Error_CreateOutOfMemory(js);

  payload->refs = 1;
  payload->len = len + newline;
  memcpy(payload->data, bytes, len);
  if (newline) payload->data[len] = '\n';

  *out = payload;
  return Ant_Value_Undefined;
}

static ant_value_t Codec_EncodeJSON(ant_t *js, ant_value_t message, ipc_payload_t **out) {
  const char *bytes = "undefined";
  size_t len = 9;

  ant_value_t json = json_stringify_value(js, message);
  if (is_err(json)) return json;
  if (vtype(json) == kTypeString) bytes = js_getstr(js, json, &len);

  return Codec_Copy(js, bytes, len, true, out);
}

static ant_value_t Codec_EncodeAdvanced(ant_ipc_channel_t *ch, ant_value_t message, ipc_payload_t **out) {
  ant_t *js = ch->js;
  if (!Codec_Load(ch)) return js_mkerr_typed(js, JS_ERR_GENERIC, "IPC serialization is unavailable");

  ant_value_t framed = sv_vm_call(js->vm, js, ch->serialize_fn, Ant_Value_Undefined, &message, 1, NULL, Ant_Value_Undefined);
  if (is_err(framed)) return framed;

  const uint8_t *bytes = NULL;
  size_t len = 0;
  if (!buffer_source_get_bytes(js, framed, &bytes, &len)) return js_mkerr_typed(js, JS_ERR_GENERIC, "IPC serialization failed");

  return Codec_Copy(js, (const char *)bytes, len, false, out);
}

ant_value_t IPC_Codec_Encode(ant_ipc_channel_t *ch, ant_value_t message, ipc_payload_t **out) {
  if (ch->mode == ANT_IPC_ADVANCED) return Codec_EncodeAdvanced(ch, message, out);
  return Codec_EncodeJSON(ch->js, message, out);
}

static void Codec_DecodeJSON(ant_ipc_channel_t *ch, const char *line, size_t len) {
  ant_t *js = ch->js;
  if (len == 0) return;

  GC_ROOT_SAVE(root_mark, js);
  ant_value_t text = js_mkstr_utf8(js, line, len);
  GC_ROOT_PIN(js, text);
  IPC_Channel_Deliver(ch, json_parse_value(js, text));
  GC_ROOT_RESTORE(js, root_mark);
}

static void Codec_DecodeAdvanced(ant_ipc_channel_t *ch, const char *frame, size_t len) {
  ant_t *js = ch->js;
  if (!Codec_Load(ch)) return;

  ArrayBufferData *ab = create_array_buffer_data(js, len);
  if (!ab) return;
  if (len) memcpy(ab->data, frame, len);

  GC_ROOT_SAVE(root_mark, js);
  ant_value_t payload = create_typed_array(js, TYPED_ARRAY_UINT8, ab, 0, len, js->builtins.buffer_proto);
  GC_ROOT_PIN(js, payload);
  IPC_Channel_Deliver(ch, sv_vm_call(js->vm, js, ch->deserialize_fn, Ant_Value_Undefined, &payload, 1, NULL, Ant_Value_Undefined));
  GC_ROOT_RESTORE(js, root_mark);
}

static bool Codec_Append(ant_ipc_channel_t *ch, const char *data, size_t len) {
  if (ch->len + len > ch->cap) {
    size_t cap = ch->cap ? ch->cap : 4096;
    while (cap < ch->len + len) cap *= 2;
    char *grown = realloc(ch->buf, cap);
    if (!grown) return false;
    ch->buf = grown;
    ch->cap = cap;
  }

  memcpy(ch->buf + ch->len, data, len);
  ch->len += len;
  return true;
}

static size_t Codec_TakeLines(ant_ipc_channel_t *ch, size_t scan) {
  size_t start = 0;
  char *nl;

  while (ch->open && (nl = memchr(ch->buf + scan, '\n', ch->len - scan))) {
    size_t end = (size_t)(nl - ch->buf);
    Codec_DecodeJSON(ch, ch->buf + start, end - start);
    start = scan = end + 1;
  }

  return start;
}

static size_t Codec_TakeFrames(ant_ipc_channel_t *ch) {
  size_t start = 0;

  while (ch->open && ch->len - start >= IPC_FRAME_HEADER) {
    const uint8_t *head = (const uint8_t *)ch->buf + start;
    size_t size = ((size_t)head[0] << 24) | ((size_t)head[1] << 16) | ((size_t)head[2] << 8) | head[3];
    if (ch->len - start - IPC_FRAME_HEADER < size) break;
    Codec_DecodeAdvanced(ch, ch->buf + start + IPC_FRAME_HEADER, size);
    start += IPC_FRAME_HEADER + size;
  }

  return start;
}

void IPC_Codec_Consume(ant_ipc_channel_t *ch, const char *data, size_t len) {
  size_t scan = ch->len;
  if (!Codec_Append(ch, data, len)) {
    ant_value_t error = js_take_thrown(ch->js, Ant_Error_CreateOutOfMemory(ch->js));
    IPC_Channel_Emit(ch, "error", error, Ant_Value_Undefined);
    return;
  }

  size_t start = ch->mode == ANT_IPC_ADVANCED ? Codec_TakeFrames(ch) : Codec_TakeLines(ch, scan);
  if (start == 0) return;

  ch->len -= start;
  if (ch->len) memmove(ch->buf, ch->buf + start, ch->len);
  if (ch->len || ch->cap <= IPC_BUFFER_KEEP) return;

  free(ch->buf);
  ch->buf = NULL;
  ch->cap = 0;
}
