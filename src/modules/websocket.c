#include <compat.h> // IWYU pragma: keep

#include <stdbool.h>
#include <stddefer.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <tlsuv/websocket.h>
#include <uv.h>
#include <zlib.h>

#include "ant.h"
#include "cfunc.h"
#include "utf8.h"
#include "ptr.h"
#include "list.h"
#include "loop.h"
#include "common.h"
#include "errors.h"
#include "inspector.h"
#include "internal.h"
#include "descriptors.h"

#include "net/listener.h"
#include "http/websocket.h"

#include "modules/url.h"
#include "modules/blob.h"
#include "modules/buffer.h"
#include "modules/events.h"
#include "modules/websocket.h"

struct websocket_state_s {
  ant_value_t obj;
  ant_value_t request_obj;
  tlsuv_websocket_t client;
  uv_connect_t connect_req;
  ant_conn_t *server_conn;
  uint64_t inspector_request_id;
  websocket_state_t *next;
  websocket_state_t **pprev;
  uint8_t *fragment_buf;
  size_t fragment_len;
  size_t fragment_cap;
  uint8_t *read_buf;
  size_t read_len;
  size_t read_cap;
  size_t max_payload_len;
  z_stream deflate_strm;
  z_stream inflate_strm;
  ant_ws_opcode_t fragment_opcode;
  uint16_t close_code;
  uint8_t ready_state;
  char close_reason[124];
  bool is_client: 1;
  bool close_emitted: 1;
  bool close_sent: 1;
  bool close_received: 1;
  bool read_stopped: 1;
  bool client_close_started: 1;
  bool fragmenting: 1;
  bool fragment_compressed: 1;
  bool per_message_deflate: 1;
  bool deflate_ready: 1;
  bool inflate_ready: 1;
  bool binary_type_blob: 1;
};

enum { WS_HANDLER_OPEN, WS_HANDLER_MESSAGE, WS_HANDLER_CLOSE, WS_HANDLER_ERROR, WS_HANDLER_COUNT };
static const char *const ws_handler_types[WS_HANDLER_COUNT] = { "open", "message", "close", "error" };

enum {
  WS_CONNECTING = 0,
  WS_OPEN = 1,
  WS_CLOSING = 2,
  WS_CLOSED = 3,
};

static constexpr uint32_t WS_NATIVE_TAG = Ant_NativeTag("WSOB");
static constexpr uint32_t WS_DEFAULT_MAX_PAYLOAD_LEN = 16u * 1024u * 1024u;
static constexpr uint32_t WS_CLIENT_MAX_PAYLOAD_LEN = 128u * 1024u * 1024u;

static websocket_state_t *websocket_data(ant_value_t value) {
  return (websocket_state_t *)js_get_native(value, WS_NATIVE_TAG);
}

static websocket_state_t *websocket_from_client(tlsuv_websocket_t *client) {
  return client ? (websocket_state_t *)((char *)client - offsetof(websocket_state_t, client)) : NULL;
}

static void websocket_fragment_reset(websocket_state_t *ws) {
  if (!ws) return;
  ws->fragment_len = 0;
  ws->fragment_opcode = 0;
  ws->fragmenting = false;
  ws->fragment_compressed = false;
}

static void websocket_fragment_clear(websocket_state_t *ws) {
  if (!ws) return;
  websocket_fragment_reset(ws);
  free(ws->fragment_buf);
  ws->fragment_buf = NULL;
  ws->fragment_cap = 0;
}

static bool websocket_buf_append(uint8_t **buf, size_t *buf_len, size_t *buf_cap, const uint8_t *data, size_t len) {
  if (len > SIZE_MAX - *buf_len) return false;
  size_t need = *buf_len + len;
  if (need > *buf_cap) {
    size_t cap = *buf_cap ? *buf_cap : 1024;
    while (cap < need) {
      if (cap > SIZE_MAX / 2) { cap = need; break; }
      cap *= 2;
    }
    uint8_t *next = realloc(*buf, cap);
    if (!next) return false;
    *buf = next;
    *buf_cap = cap;
  }
  if (len > 0) memcpy(*buf + *buf_len, data, len);
  *buf_len = need;
  return true;
}

static bool websocket_fragment_append(websocket_state_t *ws, const uint8_t *data, size_t len) {
  return websocket_buf_append(&ws->fragment_buf, &ws->fragment_len, &ws->fragment_cap, data, len);
}

static void websocket_free_state(websocket_state_t *ws) {
  if (!ws) return;
  Ant_List_Remove(ws);
  websocket_fragment_clear(ws);
  free(ws->read_buf);
  if (ws->deflate_ready) deflateEnd(&ws->deflate_strm);
  if (ws->inflate_ready) inflateEnd(&ws->inflate_strm);
  free(ws);
}

static void websocket_sync_state(ant_t *js, websocket_state_t *ws) {
  if (!ws || !is_object_type(ws->obj)) return;
  js_set(js, ws->obj, "readyState", Ant_Value_FromNumber(ws->ready_state));
}

static const uint8_t ws_deflate_flush_tail[] = { 
  0x00, 0x00, 
  0xff, 0xff 
};

static bool websocket_deflate_message(websocket_state_t *ws, const uint8_t *data, size_t len, uint8_t **out, size_t *out_len) {
  z_stream *strm = &ws->deflate_strm;
  uint8_t *buf = NULL;
  
  uLong bound = 0;
  int rc = 0;

  if (out) *out = NULL;
  if (out_len) *out_len = 0;
  if (!out || !out_len) return false;

  if (!ws->deflate_ready) {
    memset(strm, 0, sizeof(*strm));
    if (deflateInit2(strm, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) != Z_OK) return false;
    ws->deflate_ready = true;
  } else if (deflateReset(strm) != Z_OK) return false;

  bound = deflateBound(strm, (uLong)len) + sizeof(ws_deflate_flush_tail);
  buf = malloc((size_t)bound);
  if (!buf) return false;

  strm->next_in = (Bytef *)(uintptr_t)data;
  strm->avail_in = (uInt)len;
  strm->next_out = buf;
  strm->avail_out = (uInt)bound;

  rc = deflate(strm, Z_SYNC_FLUSH);
  if (rc != Z_OK || strm->avail_in != 0) {
    free(buf);
    return false;
  }

  *out_len = strm->total_out;
  if (*out_len >= sizeof(ws_deflate_flush_tail) &&
      memcmp(buf + *out_len - sizeof(ws_deflate_flush_tail), ws_deflate_flush_tail, sizeof(ws_deflate_flush_tail)) == 0) {
    *out_len -= sizeof(ws_deflate_flush_tail);
  }

  *out = buf;
  return true;
}

static bool websocket_inflate_chunk(
  z_stream *strm, const uint8_t *in, size_t in_len, size_t max_len,
  uint8_t **buf, size_t *cap, bool *done
) {
  strm->next_in = (Bytef *)(uintptr_t)in;
  strm->avail_in = (uInt)in_len;

  while (strm->avail_in > 0) {
    if (strm->total_out == *cap) {
      size_t next_cap = *cap * 2;
      if (max_len > 0 && *cap >= max_len) return false;
      if (next_cap < *cap) return false;
      if (max_len > 0 && next_cap > max_len) next_cap = max_len;
      uint8_t *next = realloc(*buf, next_cap);
      if (!next) return false;
      *buf = next;
      *cap = next_cap;
    }

    strm->next_out = *buf + strm->total_out;
    strm->avail_out = (uInt)(*cap - strm->total_out);
    
    int rc = inflate(strm, Z_SYNC_FLUSH);
    if (rc == Z_BUF_ERROR && strm->avail_in == 0) break;
    if (rc != Z_OK && rc != Z_STREAM_END) return false;
    if (rc == Z_STREAM_END) { *done = true; break; }
    if (strm->avail_out != 0 && strm->avail_in == 0) break;
  }
  return true;
}

static bool websocket_inflate_message(
  websocket_state_t *ws,
  const uint8_t *data,
  size_t len,
  size_t max_len,
  uint8_t **out,
  size_t *out_len
) {
  z_stream *strm = &ws->inflate_strm;
  uint8_t *buf = NULL;
  size_t cap = len > 1024 ? len * 2 : 1024;
  bool done = false;

  if (out) *out = NULL;
  if (out_len) *out_len = 0;
  if (!out || !out_len) return false;
  if (max_len > 0 && cap > max_len) cap = max_len;
  if (cap == 0) cap = 1;

  if (!ws->inflate_ready) {
    memset(strm, 0, sizeof(*strm));
    if (inflateInit2(strm, -15) != Z_OK) return false;
    ws->inflate_ready = true;
  } else if (inflateReset(strm) != Z_OK) return false;

  buf = malloc(cap);
  if (!buf) return false;
  defer free(buf);

  if (!websocket_inflate_chunk(strm, data, len, max_len, &buf, &cap, &done)) return false;
  if (!done && !websocket_inflate_chunk(strm, ws_deflate_flush_tail, sizeof(ws_deflate_flush_tail), max_len, &buf, &cap, &done)) return false;

  if (max_len > 0 && strm->total_out > max_len) return false;
  *out_len = strm->total_out;
  *out = buf;
  buf = NULL;
  
  return true;
}

static void websocket_emit_simple(ant_t *js, websocket_state_t *ws, int idx) {
  ant_value_t event = Ant_EventTarget_CreateEvent(js, ws->obj, js->builtins.event_proto, ANT_EVENT_BASE, ws_handler_types[idx]);
  if (!is_object_type(event)) return;
  Ant_EventTarget_Dispatch(js, ws->obj, event);
  js_maybe_drain_microtasks(js);
}

static ant_value_t websocket_invalid_this(ant_t *js, ant_value_t this_obj) {
  return websocket_data(this_obj) ? 0 : js_mkerr_typed(js, JS_ERR_TYPE, "Invalid WebSocket");
}

ANT_EVENT_HANDLER_ACCESSORS(js_websocket, open, websocket_invalid_this)
ANT_EVENT_HANDLER_ACCESSORS(js_websocket, message, websocket_invalid_this)
ANT_EVENT_HANDLER_ACCESSORS(js_websocket, close, websocket_invalid_this)
ANT_EVENT_HANDLER_ACCESSORS(js_websocket, error, websocket_invalid_this)

static ant_value_t websocket_on_impl(ant_native_params_t, ant_value_t call_this, bool once, bool remove) {
  if (!websocket_data(call_this)) return js_mkerr_typed(js, JS_ERR_TYPE, "Invalid WebSocket");
  if (nargs < 2 || !is_callable(args[1])) return js_mkerr_typed(js, JS_ERR_TYPE, "listener must be a function");
  
  ant_value_t key = js_tostring_val(js, args[0]);
  if (is_err(key)) return key;
  if (remove) eventemitter_remove_listener_val(js, call_this, key, args[1]);
  else eventemitter_add_listener_val(js, call_this, key, args[1], once, false);
  
  return call_this;
}

static ant_value_t js_websocket_on(ant_params_t) { return websocket_on_impl(js, args, nargs, call_this, false, false); }
static ant_value_t js_websocket_once(ant_params_t) { return websocket_on_impl(js, args, nargs, call_this, true, false); }
static ant_value_t js_websocket_off(ant_params_t) { return websocket_on_impl(js, args, nargs, call_this, false, true); }

static bool websocket_emit_message(ant_t *js, websocket_state_t *ws, const uint8_t *data, size_t len, bool binary) {
  ant_value_t event = Ant_EventTarget_CreateEvent(js, ws->obj, js->builtins.message_event_proto, ANT_EVENT_MESSAGE, "message");
  if (!is_object_type(event)) return true;

  GC_ROOT_SCOPE(mark, js);
  GC_ROOT_PIN(js, event);

  ant_value_t data_val;
  size_t valid = len;
  
  if (!binary) data_val = js_mkstr_utf8_try(js, data, len, &valid);
  else if (ws->binary_type_blob) data_val = blob_create(js, data, len, "");
  else data_val = create_arraybuffer_copy(js, data, len);

  if (valid == len && !is_err(data_val)) {
    ant_value_t empty = js_mkstr(js, "", 0);
    Ant_Event_SetField(js, event, ANT_EVENT_FIELD_MESSAGE_data, data_val);
    Ant_Event_SetField(js, event, ANT_EVENT_FIELD_MESSAGE_origin, empty);
    Ant_Event_SetField(js, event, ANT_EVENT_FIELD_MESSAGE_lastEventId, empty);
    Ant_EventTarget_Dispatch(js, ws->obj, event);
  }
  
  js_maybe_drain_microtasks(js);
  
  return valid == len;
}

static void websocket_emit_close(ant_t *js, websocket_state_t *ws, uint16_t code, const char *reason, bool was_clean) {
  if (!ws || ws->close_emitted) return;
  ant_inspector_websocket_closed(ws->inspector_request_id);
  
  ws->close_emitted = true;
  ws->ready_state = WS_CLOSED;
  websocket_fragment_clear(ws);
  websocket_sync_state(js, ws);

  ant_value_t event = Ant_EventTarget_CreateEvent(js, ws->obj, js->builtins.close_event_proto, ANT_EVENT_CLOSE, "close");
  if (!is_object_type(event)) return;
  
  Ant_Event_SetField(js, event, ANT_EVENT_FIELD_CLOSE_code, Ant_Value_FromNumber(code));
  Ant_Event_SetField(js, event, ANT_EVENT_FIELD_CLOSE_reason, js_mkstr(js, reason ? reason : "", reason ? strlen(reason) : 0));
  Ant_Event_SetField(js, event, ANT_EVENT_FIELD_CLOSE_wasClean, Ant_Value_FromBool(was_clean));
  
  Ant_EventTarget_Dispatch(js, ws->obj, event);
  js_maybe_drain_microtasks(js);
}

static void websocket_client_close_cb(uv_handle_t *handle) {
  ant_t *js = Ant_Loop_Isolate(handle->loop);
  websocket_state_t *ws = websocket_from_client((tlsuv_websocket_t *)handle);
  
  if (ws->close_received) websocket_emit_close(js, ws, ws->close_code, ws->close_reason, ws->close_sent);
  else if (!ws->close_emitted) {
    ws->ready_state = WS_CLOSED;
    websocket_sync_state(js, ws);
    websocket_emit_simple(js, ws, WS_HANDLER_ERROR);
    websocket_emit_close(js, ws, 1006, "", false);
  }
  
  Ant_List_Remove(ws);
}

static void websocket_close_client(websocket_state_t *ws) {
  if (!ws || ws->client_close_started) return;
  ws->client_close_started = true;
  ws->read_stopped = true;
  tlsuv_websocket_close(&ws->client, websocket_client_close_cb);
}

static void websocket_client_connect_cb(uv_connect_t *req, int status) {
  ant_t *js = Ant_Loop_Isolate(req->handle->loop);
  websocket_state_t *ws = websocket_from_client((tlsuv_websocket_t *)req->handle);
  if (!ws) return;

  if (status == 0) {
    ant_http_header_t upgrade = { "Upgrade", "websocket", NULL };
    ant_http_header_t connection = { "Connection", "Upgrade", &upgrade };
    
    ant_inspector_websocket_response(ws->inspector_request_id, 101, "Switching Protocols", &connection);
    ws->ready_state = WS_OPEN;
    
    websocket_sync_state(js, ws);
    websocket_emit_simple(js, ws, WS_HANDLER_OPEN);
    
    return;
  }

  ant_inspector_websocket_error(ws->inspector_request_id, uv_strerror(status));
  websocket_close_client(ws);
}

static void websocket_write_cb(uv_write_t *req, int status) {
  free(req->data);
  free(req);
}

static void websocket_close_write_cb(uv_write_t *req, int status) {
  websocket_state_t *ws = websocket_from_client((tlsuv_websocket_t *)req->handle->data);
  websocket_write_cb(req, status);
  websocket_close_client(ws);
}

static int websocket_client_write_frame(
  websocket_state_t *ws, ant_ws_opcode_t opcode,
  const uint8_t *bytes, size_t len, uv_write_cb cb
) {
  if (!ws || !ws->client.tr || !ws->client.tr_write) return UV_ENOTCONN;

  size_t frame_len = 0;
  uint8_t *frame = ant_ws_encode_frame(opcode, bytes, len, true, false, &frame_len);
  if (!frame) return UV_ENOMEM;

  uv_write_t *wr = calloc(1, sizeof(*wr));
  if (!wr) {
    free(frame);
    return UV_ENOMEM;
  }

  wr->data = frame;
  uv_buf_t buf = uv_buf_init((char *)frame, (unsigned int)frame_len);
  int rc = ws->client.tr_write(wr, ws->client.tr, &buf, 1, cb);
  if (rc != 0) {
    free(frame);
    free(wr);
  }
  
  return rc;
}

static void websocket_client_send_close(websocket_state_t *ws, const uint8_t *payload, size_t len, bool then_close) {
  int rc = websocket_client_write_frame(
    ws, ANT_WS_OPCODE_CLOSE, payload, len,
    then_close ? websocket_close_write_cb : websocket_write_cb
  );
  if (rc == 0) ws->close_sent = true;
  else websocket_close_client(ws);
}

static void websocket_server_close_with_code(websocket_state_t *ws, ant_conn_t *conn, uint16_t code, const char *reason) {
  size_t frame_len = 0;
  uint8_t *frame = ant_ws_encode_close_frame(code, reason, false, &frame_len);
  if (frame && conn && !ant_conn_is_closing(conn)) ant_conn_write(conn, (char *)frame, frame_len, NULL, NULL);
  if (conn) ant_conn_shutdown(conn);
}

static void websocket_send_control(websocket_state_t *ws, ant_ws_opcode_t opcode, const uint8_t *payload, size_t len) {
  if (ws->is_client) {
    websocket_client_write_frame(ws, opcode, payload, len, websocket_write_cb);
    return;
  }

  ant_conn_t *conn = ws->server_conn;
  if (!conn || ant_conn_is_closing(conn)) return;
  
  size_t out_len = 0;
  uint8_t *out = ant_ws_encode_frame(opcode, payload, len, false, false, &out_len);
  if (out && ant_conn_write(conn, (char *)out, out_len, NULL, NULL) != 0) free(out);
}

static bool websocket_fail(ant_t *js, websocket_state_t *ws, uint16_t code, const char *reason) {
  websocket_fragment_clear(ws);
  ws->read_stopped = true;

  if (ws->is_client) {
    uint8_t payload[2] = { (uint8_t)(code >> 8), (uint8_t)(code & 0xffu) };
    ws->ready_state = WS_CLOSING;
    websocket_sync_state(js, ws);
    websocket_client_send_close(ws, payload, sizeof(payload), true);
    return false;
  }

  ant_conn_t *conn = ws->server_conn;
  if (code != 1002) websocket_server_close_with_code(ws, conn, code, reason);
  else {
    websocket_emit_simple(js, ws, WS_HANDLER_ERROR);
    if (conn) ant_conn_close(conn);
  }
  
  return false;
}

static bool websocket_fail_parse(ant_t *js, websocket_state_t *ws, ant_ws_frame_result_t result) {
  if (result == ANT_WS_FRAME_TOO_BIG) return websocket_fail(js, ws, 1009, "Message Too Big");
  return websocket_fail(js, ws, 1002, "Protocol Error");
}

static ant_ws_frame_result_t websocket_parse_frame(websocket_state_t *ws, uint8_t *data, size_t len, ant_ws_frame_t *frame) {
  size_t budget = ws->max_payload_len;
  if (ws->fragmenting && len > 0 && (data[0] & 0x0fu) == ANT_WS_OPCODE_CONTINUATION)
    budget = ws->fragment_len < budget ? budget - ws->fragment_len : 0;
  return ant_ws_parse_frame(data, len, !ws->is_client, ws->per_message_deflate, true, budget, frame);
}

static bool websocket_deliver_message(
  ant_t *js, websocket_state_t *ws,
  const uint8_t *data, size_t len, ant_ws_opcode_t opcode, bool compressed
) {
  bool binary = opcode == ANT_WS_OPCODE_BINARY;
  uint8_t *inflated = NULL;

  if (compressed) {
    size_t inflated_len = 0;
    if (!websocket_inflate_message(ws, data, len, ws->max_payload_len, &inflated, &inflated_len))
      return websocket_fail(js, ws, 1002, "Protocol Error");
    data = inflated;
    len = inflated_len;
  }

  bool valid = true;
  if (!ws->is_client || ws->ready_state == WS_OPEN) {
    if (ws->is_client) ant_inspector_websocket_frame_received(ws->inspector_request_id, data, len, binary);
    valid = websocket_emit_message(js, ws, data, len, binary);
  } else if (!binary) valid = utf8_validate_bytes((const char *)data, len);

  free(inflated);
  if (!valid) return websocket_fail(js, ws, 1007, "Invalid frame payload data");
  return !ws->read_stopped;
}

static bool websocket_close_code_valid(uint16_t code) {
  if (code >= 1000 && code <= 1014) return code != 1004 && code != 1005 && code != 1006;
  return code >= 3000 && code <= 4999;
}

static bool websocket_handle_close(ant_t *js, websocket_state_t *ws, const ant_ws_frame_t *frame) {
  uint16_t code = ws->is_client ? 1005 : 1000;
  size_t reason_len = 0;

  if (frame->payload_len == 1) return websocket_fail(js, ws, 1002, "Protocol Error");
  if (frame->payload_len >= 2) {
    code = (uint16_t)(((uint16_t)frame->payload[0] << 8) | frame->payload[1]);
    reason_len = frame->payload_len - 2;
    if (!websocket_close_code_valid(code)) return websocket_fail(js, ws, 1002, "Protocol Error");
    if (reason_len >= sizeof(ws->close_reason)) return websocket_fail(js, ws, 1002, "Protocol Error");
    if (!utf8_validate_bytes((const char *)frame->payload + 2, reason_len))
      return websocket_fail(js, ws, 1007, "Invalid frame payload data");
  }

  if (reason_len > 0) memcpy(ws->close_reason, frame->payload + 2, reason_len);
  ws->close_reason[reason_len] = '\0';
  ws->close_code = code;
  ws->close_received = true;
  ws->read_stopped = true;

  if (ws->is_client) {
    ws->ready_state = WS_CLOSING;
    websocket_sync_state(js, ws);
    if (ws->close_sent) websocket_close_client(ws);
    else websocket_client_send_close(ws, frame->payload, frame->payload_len >= 2 ? 2 : 0, true);
    return false;
  }

  ant_conn_t *conn = ws->server_conn;
  websocket_send_control(ws, ANT_WS_OPCODE_CLOSE, frame->payload, frame->payload_len);
  websocket_emit_close(js, ws, code, ws->close_reason, true);
  if (conn) ant_conn_shutdown(conn);
  
  return false;
}

static bool websocket_handle_frame(ant_t *js, websocket_state_t *ws, const ant_ws_frame_t *frame) {
  const uint8_t *data = frame->payload;
  size_t len = frame->payload_len;
  
  ant_ws_opcode_t opcode = frame->opcode;
  bool compressed = frame->rsv1;
  bool fragmented = false;

  switch (frame->opcode) {
    case ANT_WS_OPCODE_TEXT:
    case ANT_WS_OPCODE_BINARY:
      if (ws->fragmenting) return websocket_fail(js, ws, 1002, "Protocol Error");
      if (frame->fin) break;
      ws->fragmenting = true;
      ws->fragment_opcode = frame->opcode;
      ws->fragment_compressed = frame->rsv1;
      if (!websocket_fragment_append(ws, data, len)) return websocket_fail(js, ws, 1009, "Message Too Big");
      return true;

    case ANT_WS_OPCODE_CONTINUATION:
      if (!ws->fragmenting || frame->rsv1) return websocket_fail(js, ws, 1002, "Protocol Error");
      if (!websocket_fragment_append(ws, data, len)) return websocket_fail(js, ws, 1009, "Message Too Big");
      if (!frame->fin) return true;
      data = ws->fragment_buf;
      len = ws->fragment_len;
      opcode = ws->fragment_opcode;
      compressed = ws->fragment_compressed;
      fragmented = true;
      break;

    case ANT_WS_OPCODE_PING:
      websocket_send_control(ws, ANT_WS_OPCODE_PONG, data, len);
      return true;

    case ANT_WS_OPCODE_CLOSE:
      return websocket_handle_close(js, ws, frame);

    default:
      return true;
  }

  bool more = websocket_deliver_message(js, ws, data, len, opcode, compressed);
  if (fragmented) websocket_fragment_reset(ws);
  return more;
}

static size_t websocket_feed(ant_t *js, websocket_state_t *ws, uint8_t *data, size_t len) {
  size_t used = 0;
  
  while (used < len && !ws->read_stopped) {
    ant_ws_frame_t frame = {0};
    ant_ws_frame_result_t result = websocket_parse_frame(ws, data + used, len - used, &frame);
    if (result == ANT_WS_FRAME_INCOMPLETE) break;
    if (result != ANT_WS_FRAME_OK) {
      websocket_fail_parse(js, ws, result);
      break;
    }
    used += frame.consumed_len;
    if (!websocket_handle_frame(js, ws, &frame)) break;
  }
  
  return used;
}

static void websocket_client_read_cb(uv_stream_t *handle, ssize_t nread, const uv_buf_t *buf) {
  ant_t *js = Ant_Loop_Isolate(handle->loop);
  websocket_state_t *ws = websocket_from_client((tlsuv_websocket_t *)handle);
  if (!ws) return;

  if (nread < 0) {
    if (nread != UV_EOF) ant_inspector_websocket_error(ws->inspector_request_id, uv_strerror((int)nread));
    ws->ready_state = WS_CLOSING;
    websocket_sync_state(js, ws);
    websocket_close_client(ws);
    return;
  }

  if (ws->read_stopped || nread == 0) return;
  
  uint8_t *data = (uint8_t *)buf->base;
  size_t len = (size_t)nread;
  bool buffered = ws->read_len > 0;

  if (buffered) {
    if (!websocket_buf_append(&ws->read_buf, &ws->read_len, &ws->read_cap, data, len)) goto oom;
    data = ws->read_buf;
    len = ws->read_len;
  }

  size_t used = websocket_feed(js, ws, data, len);
  if (ws->read_stopped) {
    ws->read_len = 0;
    return;
  }

  if (!buffered) {
    if (used < len && !websocket_buf_append(&ws->read_buf, &ws->read_len, &ws->read_cap, data + used, len - used)) goto oom;
    return;
  }

  if (used > 0) memmove(ws->read_buf, ws->read_buf + used, len - used);
  ws->read_len = len - used;
  return;

oom:
  websocket_fail(js, ws, 1009, "Message Too Big");
}

static void websocket_finalize(ant_t *js, ant_object_t *obj) {
  (void)js;
  ant_value_t value = js_obj_from_ptr(obj);
  websocket_state_t *ws = websocket_data(value);
  if (!ws) return;
  js_clear_native(value, WS_NATIVE_TAG);
  websocket_free_state(ws);
}

static websocket_state_t *websocket_state_new(ant_t *js, ant_value_t obj) {
  websocket_state_t *ws = calloc(1, sizeof(*ws));
  if (!ws) return NULL;
  ws->obj = obj;
  ws->ready_state = WS_CONNECTING;
  ws->max_payload_len = WS_DEFAULT_MAX_PAYLOAD_LEN;
  Ant_List_Insert(&js->active_websockets, ws);
  return ws;
}

static ant_value_t websocket_create_object(ant_t *js, ant_value_t new_target) {
  ant_value_t obj = Ant_Object_CreateBare(js);
  
  js_set_proto_init(obj, js_instance_proto_from_new_target(js, js->builtins.websocket_proto, new_target));
  js_set_slot(obj, SLOT_BRAND, Ant_Value_FromNumber(BRAND_EVENTTARGET));
  
  js_set(js, obj, "bufferedAmount", Ant_Value_FromNumber(0));
  js_set(js, obj, "extensions", js_mkstr(js, "", 0));
  js_set(js, obj, "protocol", js_mkstr(js, "", 0));
  js_set_finalizer(obj, websocket_finalize);
  
  return obj;
}

static ant_value_t websocket_resolve_url(ant_t *js, ant_value_t input) {
  const char *text = js_getstr(js, input, NULL);
  url_state_t parsed = {0};
  
  if (!text || Ant_URL_ParseDocumentRelative(js, text, &parsed) != 0) {
    url_state_clear(&parsed);
    return js_mkerr_typed(js, JS_ERR_SYNTAX, "Failed to construct 'WebSocket': The URL '%s' is invalid.", text ? text : "");
  }

  const char *protocol = parsed.protocol ? parsed.protocol : "";
  const char *scheme = NULL;
  size_t skip = 0;
  
  if (strcmp(protocol, "ws:") == 0 || strcmp(protocol, "wss:") == 0) scheme = "";
  else if (strcmp(protocol, "http:") == 0) { scheme = "ws"; skip = 4; }
  else if (strcmp(protocol, "https:") == 0) { scheme = "wss"; skip = 5; }

  ant_value_t result;
  if (!scheme) result = js_mkerr_typed(
    js, JS_ERR_SYNTAX, "Failed to construct 'WebSocket': The URL's scheme must be either 'http', 'https', 'ws', or 'wss'. '%s' is not allowed.", protocol
  );
  else if (parsed.hash && parsed.hash[0]) result = js_mkerr_typed(
    js, JS_ERR_SYNTAX, "Failed to construct 'WebSocket': The URL contains a fragment identifier ('%s'). Fragment identifiers are not allowed in WebSocket URLs.", parsed.hash
  );
  else {
    char *href = build_href(&parsed);
    if (!href) result = js_mkerr(js, "oom");
    else {
      size_t scheme_len = strlen(scheme), rest_len = strlen(href) - skip;
      char *out = malloc(scheme_len + rest_len + 1);
      if (!out) result = js_mkerr(js, "oom");
      else {
        memcpy(out, scheme, scheme_len);
        memcpy(out + scheme_len, href + skip, rest_len + 1);
        result = js_mkstr(js, out, scheme_len + rest_len);
        free(out);
      }
      free(href);
    }
  }

  url_state_clear(&parsed);
  return result;
}

static ant_value_t js_websocket_ctor(ant_params_t) {
  if (vtype(call_new_target) == kTypeUndefined)
    return js_mkerr_typed(js, JS_ERR_TYPE, "WebSocket constructor requires 'new'");
  if (nargs < 1) return js_mkerr_typed(js, JS_ERR_TYPE, "WebSocket URL is required");

  ant_value_t url_val = js_tostring_val(js, args[0]);
  if (is_err(url_val)) return url_val;
  
  ant_value_t resolved = websocket_resolve_url(js, url_val);
  if (is_err(resolved)) return resolved;
  
  url_val = resolved;
  const char *url = js_getstr(js, url_val, NULL);

  ant_value_t obj = websocket_create_object(js, call_new_target);
  websocket_state_t *ws = websocket_state_new(js, obj);
  if (!ws) return Ant_Error_CreateOutOfMemory(js);
  
  ws->is_client = true;
  ws->max_payload_len = WS_CLIENT_MAX_PAYLOAD_LEN;
  js_set_native(obj, ws, WS_NATIVE_TAG);
  js_set(js, obj, "url", url_val);
  websocket_sync_state(js, ws);
  
  ws->inspector_request_id = ant_inspector_websocket_created(url);
  ant_inspector_websocket_request(ws->inspector_request_id, NULL);

  if (tlsuv_websocket_init(js->loop, &ws->client) != 0) {
    ws->ready_state = WS_CLOSED;
    ant_inspector_websocket_error(ws->inspector_request_id, "WebSocket initialization failed");
    websocket_sync_state(js, ws);
    Ant_List_Remove(ws);
    return obj;
  }

  int rc = tlsuv_websocket_connect(
    &ws->connect_req, &ws->client, url, 
    websocket_client_connect_cb, websocket_client_read_cb
  );
  
  if (rc != 0) {
    ant_inspector_websocket_error(ws->inspector_request_id, uv_strerror(rc));
    websocket_close_client(ws);
  }

  return obj;
}

static ant_value_t js_websocket_get_binary_type(ant_params_t) {
  websocket_state_t *ws = websocket_data(call_this);
  if (!ws) return js_mkerr_typed(js, JS_ERR_TYPE, "Invalid WebSocket");
  return ws->binary_type_blob ? js_mkstr(js, "blob", 4) : js_mkstr(js, "arraybuffer", 11);
}

static ant_value_t js_websocket_set_binary_type(ant_params_t) {
  websocket_state_t *ws = websocket_data(call_this);
  if (!ws) return js_mkerr_typed(js, JS_ERR_TYPE, "Invalid WebSocket");
  if (nargs < 1) return Ant_Value_Undefined;
  
  ant_value_t str = js_tostring_val(js, args[0]);
  if (is_err(str)) return str;
  
  const char *value = js_getstr(js, str, NULL);
  if (value && strcmp(value, "blob") == 0) ws->binary_type_blob = true;
  else if (value && strcmp(value, "arraybuffer") == 0) ws->binary_type_blob = false;
  
  return Ant_Value_Undefined;
}

static bool websocket_bytes_from_value(ant_t *js, ant_value_t value, const uint8_t **bytes, size_t *len, ant_value_t *owned_str) {
  if (buffer_source_get_bytes(js, value, bytes, len)) {
    if (owned_str) *owned_str = Ant_Value_Undefined;
    return true;
  }

  ant_value_t str = js_tostring_val(js, value);
  if (is_err(str)) return false;
  if (owned_str) *owned_str = str;
  *bytes = (const uint8_t *)js_getstr(js, str, len);
  return *bytes != NULL;
}

static ant_value_t js_websocket_send(ant_params_t) {
  websocket_state_t *ws = websocket_data(call_this);
  const uint8_t *bytes = NULL;
  size_t len = 0;
  ant_value_t keepalive = Ant_Value_Undefined;
  bool binary = false;

  if (!ws) return js_mkerr_typed(js, JS_ERR_TYPE, "Invalid WebSocket");
  if (ws->ready_state != WS_OPEN) return js_mkerr_typed(js, JS_ERR_TYPE, "WebSocket is not open");
  if (nargs < 1) return Ant_Value_Undefined;
  binary = buffer_source_get_bytes(js, args[0], &bytes, &len);
  if (!binary && !websocket_bytes_from_value(js, args[0], &bytes, &len, &keepalive))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Invalid WebSocket message");

  if (ws->is_client) {
    int rc = websocket_client_write_frame(ws, binary ? ANT_WS_OPCODE_BINARY : ANT_WS_OPCODE_TEXT, bytes, len, websocket_write_cb);
    if (rc != 0) return js_mkerr_typed(js, JS_ERR_TYPE, "%s", uv_strerror(rc));
    ant_inspector_websocket_frame_sent(ws->inspector_request_id, bytes, len, binary);
    return Ant_Value_Undefined;
  }

  if (ws->server_conn) {
    size_t frame_len = 0;
    uint8_t *frame = NULL;
    uint8_t *compressed = NULL;
    size_t compressed_len = 0;
    bool compressed_frame = false;
    if (ws->per_message_deflate) {
      if (!websocket_deflate_message(ws, bytes, len, &compressed, &compressed_len))
        return Ant_Error_CreateOutOfMemory(js);
      bytes = compressed;
      len = compressed_len;
      compressed_frame = true;
    }
    frame = ant_ws_encode_frame(
      binary ? ANT_WS_OPCODE_BINARY : ANT_WS_OPCODE_TEXT,
      bytes, len, false, compressed_frame, &frame_len
    );
    free(compressed);
    if (!frame) return Ant_Error_CreateOutOfMemory(js);
    int rc = ant_conn_write(ws->server_conn, (char *)frame, frame_len, NULL, NULL);
    if (rc != 0) {
      free(frame);
      return js_mkerr_typed(js, JS_ERR_TYPE, "%s", uv_strerror(rc));
    }
  }
  return Ant_Value_Undefined;
}

static ant_value_t js_websocket_close(ant_params_t) {
  websocket_state_t *ws = websocket_data(call_this);
  bool has_code = nargs > 0 && vtype(args[0]) == kTypeNumber;
  uint16_t code = has_code ? (uint16_t)Ant_Value_AsNumberUnchecked(args[0]) : 1000;
  const char *reason = NULL;

  if (!ws) return js_mkerr_typed(js, JS_ERR_TYPE, "Invalid WebSocket");
  if (ws->ready_state == WS_CLOSED || ws->ready_state == WS_CLOSING) return Ant_Value_Undefined;
  if (nargs > 1 && vtype(args[1]) != kTypeUndefined && vtype(args[1]) != kTypeNull) {
    ant_value_t reason_val = js_tostring_val(js, args[1]);
    if (is_err(reason_val)) return reason_val;
    reason = js_getstr(js, reason_val, NULL);
  }

  bool connecting = ws->ready_state == WS_CONNECTING;
  ws->ready_state = WS_CLOSING;
  websocket_sync_state(js, ws);
  
  if (ws->is_client && connecting) websocket_close_client(ws);
  else if (ws->is_client) {
    uint8_t payload[125];
    size_t len = 0;
    if (has_code || reason) {
      size_t reason_len = reason ? strlen(reason) : 0;
      if (reason_len > sizeof(payload) - 2) reason_len = sizeof(payload) - 2;
      payload[0] = (uint8_t)(code >> 8);
      payload[1] = (uint8_t)(code & 0xffu);
      if (reason_len > 0) memcpy(payload + 2, reason, reason_len);
      len = 2 + reason_len;
    }
    websocket_client_send_close(ws, payload, len, false);
  } else if (ws->server_conn) {
    size_t frame_len = 0;
    uint8_t *frame = ant_ws_encode_close_frame(code, reason, false, &frame_len);
    if (frame) ant_conn_write(ws->server_conn, (char *)frame, frame_len, NULL, NULL);
    ant_conn_shutdown(ws->server_conn);
  }
  return Ant_Value_Undefined;
}

static ant_value_t websocket_event_ctor_init(
  ant_native_params_t, ant_value_t new_target,
  ant_value_t fallback_proto, ant_event_kind_t kind, const char *default_type
) {
  ant_value_t type = nargs > 0 ? js_tostring_val(js, args[0]) : js_mkstr(js, default_type, strlen(default_type));
  if (is_err(type)) return type;
  ant_value_t proto = js_instance_proto_from_new_target(js, fallback_proto, new_target);
  return Ant_Event_Create(js, proto, kind, type, 0);
}

static ant_value_t websocket_event_init_field(
  ant_t *js, ant_value_t event, ant_value_t init, const char *key,
  unsigned int index, ant_value_t fallback, ant_value_t (*convert)(ant_t *, ant_value_t)
) {
  ant_value_t value = is_object_type(init) ? js_get(js, init, key) : Ant_Value_Undefined;
  if (is_err(value)) return value;
  if (vtype(value) == kTypeUndefined) value = fallback;
  else if (convert) value = convert(js, value);
  if (is_err(value)) return value;
  Ant_Event_SetField(js, event, index, value);
  return Ant_Value_Undefined;
}

static ant_value_t websocket_to_bool(ant_t *js, ant_value_t value) {
  return Ant_Value_FromBool(js_truthy(js, value));
}

static ant_value_t websocket_to_number(ant_t *js, ant_value_t value) {
  double number = js_to_number(js, value);
  return Ant_Exception_Pending(js) ? Ant_Exception_Current(js) : Ant_Value_FromNumber(number);
}

static ant_value_t js_message_event_ctor(ant_params_t) {
  if (vtype(call_new_target) == kTypeUndefined)
    return js_mkerr_typed(js, JS_ERR_TYPE, "MessageEvent constructor requires 'new'");
  
  ant_value_t event = websocket_event_ctor_init(js, args, nargs, call_new_target, js->builtins.message_event_proto, ANT_EVENT_MESSAGE, "message");
  if (is_err(event)) return event;
  
  ant_value_t init = nargs > 1 ? args[1] : Ant_Value_Undefined;
  ant_value_t empty = js_mkstr(js, "", 0);
  ant_value_t r;
  
  if (is_err(r = websocket_event_init_field(js, event, init, "data", ANT_EVENT_FIELD_MESSAGE_data, Ant_Value_Null, NULL))) return r;
  if (is_err(r = websocket_event_init_field(js, event, init, "origin", ANT_EVENT_FIELD_MESSAGE_origin, empty, js_tostring_val))) return r;
  if (is_err(r = websocket_event_init_field(js, event, init, "lastEventId", ANT_EVENT_FIELD_MESSAGE_lastEventId, empty, js_tostring_val))) return r;
  if (is_err(r = websocket_event_init_field(js, event, init, "source", ANT_EVENT_FIELD_MESSAGE_source, Ant_Value_Null, NULL))) return r;
  if (is_err(r = websocket_event_init_field(js, event, init, "ports", ANT_EVENT_FIELD_MESSAGE_ports, Ant_Array_Create(js), NULL))) return r;
  
  return event;
}

static ant_value_t js_close_event_ctor(ant_params_t) {
  if (vtype(call_new_target) == kTypeUndefined)
    return js_mkerr_typed(js, JS_ERR_TYPE, "CloseEvent constructor requires 'new'");

  ant_value_t event = websocket_event_ctor_init(js, args, nargs, call_new_target, js->builtins.close_event_proto, ANT_EVENT_CLOSE, "close");
  if (is_err(event)) return event;
  
  ant_value_t init = nargs > 1 ? args[1] : Ant_Value_Undefined;
  ant_value_t r;
  
  if (is_err(r = websocket_event_init_field(js, event, init, "wasClean", ANT_EVENT_FIELD_CLOSE_wasClean, Ant_Value_False, websocket_to_bool))) return r;
  if (is_err(r = websocket_event_init_field(js, event, init, "code", ANT_EVENT_FIELD_CLOSE_code, Ant_Value_FromNumber(0), websocket_to_number))) return r;
  if (is_err(r = websocket_event_init_field(js, event, init, "reason", ANT_EVENT_FIELD_CLOSE_reason, js_mkstr(js, "", 0), js_tostring_val))) return r;
  
  return event;
}

ant_value_t ant_websocket_accept_server(
  ant_t *js, ant_conn_t *conn, ant_value_t request_obj, 
  const char *protocol, const ant_websocket_server_options_t *options
) {
  ant_value_t obj = websocket_create_object(js, Ant_Value_Undefined);
  websocket_state_t *ws = websocket_state_new(js, obj);
  if (!ws) return Ant_Error_CreateOutOfMemory(js);
  
  ws->server_conn = conn;
  ws->request_obj = request_obj;
  ws->ready_state = WS_CONNECTING;
  
  if (options) {
    ws->max_payload_len = options->max_payload_len;
    ws->per_message_deflate = options->per_message_deflate;
  }
  
  js_set_native(obj, ws, WS_NATIVE_TAG);
  js_set(js, obj, "url", js_mkstr(js, "", 0));
  
  if (protocol) js_set(js, obj, "protocol", js_mkstr(js, protocol, strlen(protocol)));
  websocket_sync_state(js, ws);
  
  return obj;
}

void ant_websocket_server_open(ant_t *js, ant_value_t socket_obj) {
  websocket_state_t *ws = websocket_data(socket_obj);
  if (!ws) return;
  
  ws->ready_state = WS_OPEN;
  websocket_sync_state(js, ws);
  websocket_emit_simple(js, ws, WS_HANDLER_OPEN);
}

void ant_websocket_server_on_read(ant_t *js, ant_value_t socket_obj, ant_conn_t *conn) {
  websocket_state_t *ws = websocket_data(socket_obj);
  if (!ws || !conn) return;

  size_t len = ant_conn_buffer_len(conn);
  size_t used = websocket_feed(js, ws, (uint8_t *)(uintptr_t)ant_conn_buffer(conn), len);
  ant_conn_consume(conn, ws->read_stopped ? len : used);
}

bool ant_websocket_server_ping(ant_value_t socket_obj) {
  websocket_state_t *ws = websocket_data(socket_obj);
  if (!ws || ws->ready_state != WS_OPEN) return false;
  websocket_send_control(ws, ANT_WS_OPCODE_PING, NULL, 0);
  return true;
}

bool ant_websocket_server_idle_close(ant_t *js, ant_value_t socket_obj) {
  static const char reason[] = "No response from ping frame.";
  websocket_state_t *ws = websocket_data(socket_obj);
  if (!ws || ws->ready_state != WS_OPEN) return false;

  ws->read_stopped = true;
  websocket_server_close_with_code(ws, ws->server_conn, 1001, reason);
  websocket_emit_simple(js, ws, WS_HANDLER_ERROR);
  websocket_emit_close(js, ws, 1001, reason, false);

  return true;
}

void ant_websocket_server_on_close(ant_t *js, ant_value_t socket_obj) {
  websocket_state_t *ws = websocket_data(socket_obj);
  if (!ws) return;
  ws->server_conn = NULL;
  websocket_emit_close(js, ws, 1000, "", true);
  Ant_List_Remove(ws);
}

void init_websocket_module(ant_t *js) {
  ant_value_t event_proto = js->builtins.event_proto;
  ant_value_t eventtarget_proto = js->builtins.eventtarget_proto;

  js->builtins.websocket_proto = Ant_Object_CreateBare(js);
  if (is_object_type(eventtarget_proto)) js_set_proto_init(js->builtins.websocket_proto, eventtarget_proto);
  js_set(js, js->builtins.websocket_proto, "send", Ant_Function_Create(js_websocket_send));
  js_set(js, js->builtins.websocket_proto, "close", Ant_Function_Create(js_websocket_close));
  js_set(js, js->builtins.websocket_proto, "on", Ant_Function_Create(js_websocket_on));
  js_set(js, js->builtins.websocket_proto, "once", Ant_Function_Create(js_websocket_once));
  js_set(js, js->builtins.websocket_proto, "off", Ant_Function_Create(js_websocket_off));
  
  js_set_accessor_desc(
    js, js->builtins.websocket_proto, "binaryType", 10,
    Ant_Function_Create(js_websocket_get_binary_type), Ant_Function_Create(js_websocket_set_binary_type),
    JS_DESC_E | JS_DESC_C
  );

  ANT_EVENT_HANDLER_DEFINE(js->builtins.websocket_proto, js_websocket, open);
  ANT_EVENT_HANDLER_DEFINE(js->builtins.websocket_proto, js_websocket, message);
  ANT_EVENT_HANDLER_DEFINE(js->builtins.websocket_proto, js_websocket, close);
  ANT_EVENT_HANDLER_DEFINE(js->builtins.websocket_proto, js_websocket, error);
  
  js_set(js, js->builtins.websocket_proto, "CONNECTING", Ant_Value_FromNumber(WS_CONNECTING));
  js_set(js, js->builtins.websocket_proto, "OPEN", Ant_Value_FromNumber(WS_OPEN));
  js_set(js, js->builtins.websocket_proto, "CLOSING", Ant_Value_FromNumber(WS_CLOSING));
  js_set(js, js->builtins.websocket_proto, "CLOSED", Ant_Value_FromNumber(WS_CLOSED));
  js_set_tostringtag(js, js->builtins.websocket_proto, js_mkstr(js, "WebSocket", 9));
  js->builtins.websocket_ctor = Ant_Function_CreateIntrinsicConstructor(js, js_websocket_ctor, js->builtins.websocket_proto, "WebSocket", 1);
  js_set(js, js->builtins.websocket_ctor, "CONNECTING", Ant_Value_FromNumber(WS_CONNECTING));
  js_set(js, js->builtins.websocket_ctor, "OPEN", Ant_Value_FromNumber(WS_OPEN));
  js_set(js, js->builtins.websocket_ctor, "CLOSING", Ant_Value_FromNumber(WS_CLOSING));
  js_set(js, js->builtins.websocket_ctor, "CLOSED", Ant_Value_FromNumber(WS_CLOSED));
  js_set_global_builtin(js, "WebSocket", js->builtins.websocket_ctor);

  js->builtins.message_event_proto = Ant_Object_CreateBare(js);
  if (is_object_type(event_proto)) js_set_proto_init(js->builtins.message_event_proto, event_proto);
  js_set_tostringtag(js, js->builtins.message_event_proto, js_mkstr(js, "MessageEvent", 12));
  Ant_Event_DefineFields(js, js->builtins.message_event_proto, ANT_EVENT_MESSAGE);
  ant_value_t message_ctor = Ant_Function_CreateIntrinsicConstructor(js, js_message_event_ctor, js->builtins.message_event_proto, "MessageEvent", 1);
  js_set_global_builtin(js, "MessageEvent", message_ctor);

  js->builtins.close_event_proto = Ant_Object_CreateBare(js);
  if (is_object_type(event_proto)) js_set_proto_init(js->builtins.close_event_proto, event_proto);
  js_set_tostringtag(js, js->builtins.close_event_proto, js_mkstr(js, "CloseEvent", 10));
  Ant_Event_DefineFields(js, js->builtins.close_event_proto, ANT_EVENT_CLOSE);
  ant_value_t close_ctor = Ant_Function_CreateIntrinsicConstructor(js, js_close_event_ctor, js->builtins.close_event_proto, "CloseEvent", 1);
  js_set_global_builtin(js, "CloseEvent", close_ctor);
}

void cleanup_websocket_module(ant_t *js) {
  for (websocket_state_t *ws = js->active_websockets, *next; ws; ws = next) {
    next = ws->next;
    if (!ws->is_client) continue;
    ws->close_emitted = true;
    websocket_close_client(ws);
  }
}

void gc_mark_websocket(ant_t *js, gc_mark_fn mark) {
  for (websocket_state_t *ws = js->active_websockets; ws; ws = ws->next) {
    mark(js, ws->obj);
    if (is_object_type(ws->request_obj)) mark(js, ws->request_obj);
  }
}
