#include <compat.h> // IWYU pragma: keep

#include <stdlib.h>
#include <string.h>

#include "ant.h"
#include "cfunc.h"
#include "errors.h"
#include "internal.h"
#include "ptr.h"

#include "streams/readable.h"
#include "modules/assert.h"
#include "modules/blob.h"
#include "modules/buffer.h"
#include "modules/domexception.h"
#include "modules/response.h"
#include "server_internal.h"

static constexpr size_t STREAM_COALESCE_MAX = 64 * 1024;
static void response_read_next(server_request_t *req);

void server_response_cancel_body(server_request_t *req, const char *message) {
  ant_t *js = req->server->js;
  if (!is_object_type(req->response_obj)) return;

  ant_value_t stream = js_get_slot(req->response_obj, SLOT_RESPONSE_BODY_STREAM);
  if (!rs_is_stream(stream)) return;

  ant_value_t reason = make_dom_exception(js, message, "AbortError");
  ant_value_t result = readable_stream_cancel(js, stream, reason);
  if (vtype(result) == kTypePromise) promise_mark_handled(result);
}

static void response_internal_error(server_request_t *req) {
  static const char text[] = "Internal Server Error";
  static const char type[] = "text/plain;charset=UTF-8";
  size_t text_len = sizeof(text) - 1;

  if (!server_conn_writable(req) || req->response_finishing) return;

  server_network_status(req, 500, text, type);
  server_network_body(req, (const uint8_t *)text, text_len);

  ant_http1_buffer_t buf;
  ant_http1_buffer_init(&buf);

  if (!ant_http1_write_basic_response(&buf, 500, text, type, (const uint8_t *)text, text_len, false)) {
    ant_http1_buffer_free(&buf);
    server_network_fail(req, "failed to write internal error response");
    ant_conn_close(req->conn);
    return;
  }

  size_t len = 0;
  char *out = ant_http1_buffer_take(&buf, &len);
  server_conn_write(req->conn, req, out, len, SERVER_WRITE_CLOSE);
}

static void response_reject_invalid(server_request_t *req) {
  server_log_error("fetch handler must return a Response");
  response_internal_error(req);
}

static void response_reject_thrown(server_request_t *req, ant_value_t reason) {
  print_error_value(req->server->js, reason, Ant_Value_Undefined, NULL);
  response_internal_error(req);
}

static bool response_flush(server_request_t *req, server_write_action_t action) {
  if (!server_conn_writable(req)) return false;

  size_t len = 0;
  char *out = ant_http1_buffer_take(&req->pending, &len);
  return server_conn_write(req->conn, req, out, len, action);
}

static bool response_end_stream(server_request_t *req, server_write_action_t action) {
  if (!server_conn_writable(req)) return false;

  if (!ant_http1_write_final_chunk(&req->pending)) {
    ant_conn_close(req->conn);
    return false;
  }

  return response_flush(req, action);
}

static bool response_chunk_ready(server_request_t *req) {
  ant_t *js = req->server->js;
  ant_value_t stream = js_get_slot(req->response_obj, SLOT_RESPONSE_BODY_STREAM);
  rs_stream_t *state = rs_get_stream(stream);

  if (!state) return false;
  if (state->state != RS_STATE_READABLE) return true;
  return rs_ctrl_queue_len(js, rs_stream_controller(js, stream)) > 0;
}

static bool response_chunk_bytes(ant_t *js, ant_value_t value, const uint8_t **out, size_t *len) {
  if (vtype(value) == kTypeString) {
    *out = (const uint8_t *)Ant_String_ToUTF8(js, &value, len);
    if (!*out) *len = 0;
    return true;
  }

  if (is_object_type(value) && blob_is_blob(js, value)) {
    blob_data_t *blob = blob_get_data(value);
    *out = blob ? blob->data : NULL;
    *len = blob ? blob->size : 0;
    return true;
  }

  return buffer_source_get_bytes(js, value, out, len);
}

static void response_write_chunk(server_request_t *req, ant_value_t result) {
  ant_t *js = req->server->js;
  ant_conn_t *conn = req->conn;
  uint64_t idle_timeout_ms = req->server->config.idle_timeout_ms;

  if (!server_conn_writable(req)) return;

  if (js_get(js, result, "done") == Ant_Value_True) {
    ant_conn_set_timeout_ms(conn, idle_timeout_ms);
    response_end_stream(req, req->keep_alive ? SERVER_WRITE_KEEP_ALIVE : SERVER_WRITE_CLOSE);
    return;
  }

  const uint8_t *chunk = NULL;
  size_t chunk_len = 0;

  if (!response_chunk_bytes(js, js_get(js, result, "value"), &chunk, &chunk_len)) {
    server_log_error("Response body stream chunk must be a string, Blob, ArrayBuffer, DataView, or TypedArray");
    server_response_cancel_body(req, "Invalid response body chunk");
    response_end_stream(req, SERVER_WRITE_CLOSE);
    return;
  }

  server_network_body(req, chunk, chunk_len);
  if (!ant_http1_write_chunk(&req->pending, chunk, chunk_len)) {
    ant_conn_close(conn);
    return;
  }

  ant_conn_set_timeout_ms(conn, idle_timeout_ms);
  if (req->pending.len == 0 || (req->pending.len < STREAM_COALESCE_MAX && response_chunk_ready(req)))
    response_read_next(req);
  else response_flush(req, SERVER_WRITE_STREAM_READ);
}

static ant_value_t response_on_chunk(ant_params_t) {
  server_request_t *req = js_get_native(call_func, SERVER_REQUEST_NATIVE_TAG);
  if (!req) return Ant_Value_Undefined;

  req->response_read_promise = Ant_Value_Undefined;
  response_write_chunk(req, nargs > 0 ? args[0] : Ant_Value_Undefined);
  server_request_release(req);

  return Ant_Value_Undefined;
}

static ant_value_t response_on_chunk_error(ant_params_t) {
  server_request_t *req = js_get_native(call_func, SERVER_REQUEST_NATIVE_TAG);
  if (!req) return Ant_Value_Undefined;

  req->response_read_promise = Ant_Value_Undefined;
  response_end_stream(req, SERVER_WRITE_CLOSE);
  server_request_release(req);

  return Ant_Value_Undefined;
}

static void response_read_next(server_request_t *req) {
  ant_t *js = req->server->js;

  if (!server_conn_writable(req)) return;
  if (!is_object_type(req->response_reader)) return;

  if (!is_object_type(req->on_chunk)) {
    req->on_chunk = js_heavy_mkfun_native(js, response_on_chunk, req, SERVER_REQUEST_NATIVE_TAG);
    req->on_chunk_error = js_heavy_mkfun_native(js, response_on_chunk_error, req, SERVER_REQUEST_NATIVE_TAG);
  }

  req->response_read_promise = rs_default_reader_read(js, req->response_reader);
  req->refs++;
  Ant_Promise_Observe(js, req->response_read_promise, req->on_chunk, req->on_chunk_error);
}

static bool response_ensure_reader(server_request_t *req) {
  ant_t *js = req->server->js;

  if (!is_object_type(req->response_obj)) return false;
  if (!is_undefined(req->response_reader)) return true;

  ant_value_t stream = js_get_slot(req->response_obj, SLOT_RESPONSE_BODY_STREAM);
  ant_value_t reader = rs_reader_create(js, stream, Ant_Value_Undefined);

  if (is_err(reader)) {
    js_take_thrown(js, reader);
    return false;
  }

  req->response_reader = reader;
  return true;
}

bool server_response_resume_stream(server_request_t *req) {
  if (!response_ensure_reader(req)) return false;
  response_read_next(req);
  return true;
}

static void response_send(server_request_t *req, ant_value_t response_obj) {
  response_data_t *resp = response_get_data(response_obj);
  ant_conn_t *conn = req->conn;

  if (!resp) {
    response_reject_invalid(req);
    return;
  }

  if (!server_conn_writable(req) || req->response_finishing) return;
  if (is_object_type(response_get_websocket(response_obj))) {
    server_websocket_send_upgrade(req, response_obj);
    return;
  }

  req->response_obj = response_obj;
  req->response_started = true;
  if (req->server->stopping) req->keep_alive = false;

  const headers_data_t *headers = response_get_header_data(response_obj);
  bool streaming = resp->body_is_stream && rs_is_stream(js_get_slot(response_obj, SLOT_RESPONSE_BODY_STREAM));
  bool chunked = streaming && !req->head_only;

  const char *status_text = (resp->status_text && resp->status_text[0])
    ? resp->status_text
    : ant_http1_default_status_text(resp->status);

  if (!server_network_response(req, resp, headers, status_text, chunked)) {
    ant_conn_close(conn);
    return;
  }

  ant_http1_buffer_t buf;
  ant_http1_buffer_init(&buf);

  bool ok = ant_http1_write_response_head(&buf, resp->status, status_text, headers, streaming, resp->body_size, req->keep_alive);
  if (ok && !streaming && !req->head_only && resp->body_size > 0)
    ant_http1_buffer_append(&buf, resp->body_data, resp->body_size);

  if (!ok || buf.failed) {
    ant_http1_buffer_free(&buf);
    ant_conn_close(conn);
    return;
  }

  ant_conn_set_timeout_ms(conn, req->server->config.idle_timeout_ms);

  if (chunked && response_ensure_reader(req) && response_chunk_ready(req)) {
    req->pending = buf;
    response_read_next(req);
    return;
  }

  if (streaming && req->head_only)
    server_response_cancel_body(req, "The response body was canceled for a HEAD request");

  server_write_action_t action = chunked
    ? SERVER_WRITE_STREAM_READ
    : req->keep_alive ? SERVER_WRITE_KEEP_ALIVE : SERVER_WRITE_CLOSE;

  size_t len = 0;
  char *out = ant_http1_buffer_take(&buf, &len);
  server_conn_write(conn, req, out, len, action);
}

static ant_value_t response_on_fulfill(ant_params_t) {
  server_request_t *req = js_get_native(call_func, SERVER_REQUEST_NATIVE_TAG);
  ant_value_t value = nargs > 0 ? args[0] : Ant_Value_Undefined;
  if (!req) return Ant_Value_Undefined;

  req->response_promise = Ant_Value_Undefined;
  response_send(req, value);

  server_request_release(req);
  return Ant_Value_Undefined;
}

static ant_value_t response_on_reject(ant_params_t) {
  server_request_t *req = js_get_native(call_func, SERVER_REQUEST_NATIVE_TAG);
  if (!req) return Ant_Value_Undefined;

  req->response_promise = Ant_Value_Undefined;
  response_reject_thrown(req, nargs > 0 ? args[0] : Ant_Value_Undefined);

  server_request_release(req);
  return Ant_Value_Undefined;
}

void server_respond(server_request_t *req, ant_value_t result) {
  ant_t *js = req->server->js;

  if (is_err(result)) {
    response_reject_thrown(req, Ant_Error_ConsumeMarker(js, result));
    return;
  }

  result = js_promise_adopt_thenable(js, result);
  if (vtype(result) != kTypePromise) {
    response_send(req, result);
    return;
  }

  req->response_promise = result;
  req->refs++;

  ant_value_t on_fulfill = js_heavy_mkfun_native(js, response_on_fulfill, req, SERVER_REQUEST_NATIVE_TAG);
  ant_value_t on_reject = js_heavy_mkfun_native(js, response_on_reject, req, SERVER_REQUEST_NATIVE_TAG);
  Ant_Promise_Observe(js, result, on_fulfill, on_reject);
}
