#include <compat.h> // IWYU pragma: keep

#include <stdlib.h>
#include <string.h>

#include "ant.h"
#include "cfunc.h"
#include "errors.h"
#include "internal.h"
#include "list.h"
#include "ptr.h"

#include "streams/readable.h"
#include "modules/abort.h"
#include "modules/buffer.h"
#include "modules/domexception.h"
#include "modules/http.h"
#include "modules/microtasks.h"
#include "server_internal.h"

static constexpr size_t BODY_RESERVE_MAX = 8u * 1024u * 1024u;

static inline void request_unbind(ant_value_t fn) {
  if (is_object_type(fn)) js_clear_native(fn, SERVER_REQUEST_NATIVE_TAG);
}

void server_request_reset(server_request_t *req) {
  server_conn_t *cs = req->cs;

  ant_http_headers_free(req->raw_headers);
  ant_http1_buffer_free(&req->pending);
  ant_http1_buffer_free(&req->body_buf);

  request_unbind(req->on_chunk);
  request_unbind(req->on_chunk_error);
  request_unbind(req->body_pull);
  request_unbind(req->body_cancel);

  *req = (server_request_t){
    .server = cs->server,
    .cs = cs,
    .conn = cs->conn,
    .request_obj = Ant_Value_Undefined,
    .response_obj = Ant_Value_Undefined,
    .response_promise = Ant_Value_Undefined,
    .response_reader = Ant_Value_Undefined,
    .response_read_promise = Ant_Value_Undefined,
    .on_chunk = Ant_Value_Undefined,
    .on_chunk_error = Ant_Value_Undefined,
    .body_stream = Ant_Value_Undefined,
    .body_pull = Ant_Value_Undefined,
    .body_cancel = Ant_Value_Undefined,
    .body_waiter = Ant_Value_Undefined,
  };
}

void server_request_release(server_request_t *req) {
  server_runtime_t *server = req->server;
  if (--req->refs > 0) return;

  Ant_List_Remove(req);
  server_request_reset(req);
  server_conn_maybe_free(req->cs);

  if (server->stopped) server_maybe_finish_stop(server);
}

server_request_t *server_request_find(server_runtime_t *server, ant_value_t request_obj) {
  if (!is_object_type(request_obj)) return NULL;
  for (server_request_t *req = server->requests; req; req = req->next)
    if (req->request_obj == request_obj) return req;
  return NULL;
}

ant_value_t server_make_chunk(ant_t *js, const char *data, size_t len) {
  ArrayBufferData *ab = create_array_buffer_data(js, len);
  if (!ab) return Ant_Error_CreateOutOfMemory(js);
  if (len > 0) memcpy(ab->data, data, len);
  return create_typed_array(js, TYPED_ARRAY_UINT8, ab, 0, len, js->builtins.typedarray_protos[TYPED_ARRAY_UINT8]);
}

enum {
  ABORT_TASK_SIGNAL,
  ABORT_TASK_REASON,
  ABORT_TASK_FIELD_COUNT,
};

static ant_value_t request_abort_task(ant_params_t) {
  if (nargs < ABORT_TASK_FIELD_COUNT) return Ant_Value_Undefined;

  ant_value_t signal = args[ABORT_TASK_SIGNAL];
  if (abort_signal_is_signal(signal) && !abort_signal_is_aborted(signal))
    signal_do_abort(js, signal, args[ABORT_TASK_REASON]);

  return Ant_Value_Undefined;
}

void server_request_abort(server_request_t *req, const char *message) {
  ant_t *js = req->server->js;

  if (!is_object_type(req->request_obj)) return;
  if (!is_undefined(js_get_slot(req->request_obj, SLOT_REQUEST_ABORT_REASON))) return;

  ant_value_t reason = make_dom_exception(js, message, "AbortError");
  js_set_slot_wb(js, req->request_obj, SLOT_REQUEST_ABORT_REASON, reason);

  ant_value_t signal = js_get_slot(req->request_obj, SLOT_REQUEST_SIGNAL);
  if (!abort_signal_is_signal(signal) || abort_signal_is_aborted(signal)) return;

  ant_value_t fields[ABORT_TASK_FIELD_COUNT] = {
    [ABORT_TASK_SIGNAL] = signal,
    [ABORT_TASK_REASON] = reason,
  };
  queue_microtask_with_args(js, Ant_Function_Create(request_abort_task), fields, ABORT_TASK_FIELD_COUNT);
}

void server_body_begin(server_request_t *req, uint8_t *initial, size_t initial_len, size_t content_length) {
  size_t reserve = content_length < BODY_RESERVE_MAX ? content_length : BODY_RESERVE_MAX;
  char *data = (char *)initial;

  if (reserve > initial_len) {
    char *grown = realloc(data, reserve);
    if (grown) data = grown;
    else reserve = initial_len;
  } else reserve = initial_len;

  req->body_buf = (ant_http1_buffer_t){ .data = data, .len = initial_len, .cap = reserve };
  req->body_pending = true;
}

void server_body_fail(server_request_t *req, const char *message) {
  ant_t *js = req->server->js;

  if (!req->body_pending) return;
  req->body_pending = false;
  ant_http1_buffer_free(&req->body_buf);

  if (rs_is_stream(req->body_stream)) {
    readable_stream_error(js, req->body_stream, make_dom_exception(js, message, "AbortError"));
  } else if (vtype(req->body_waiter) == kTypePromise) {
    js_reject_promise(js, req->body_waiter, make_dom_exception(js, message, "AbortError"));
    req->body_waiter = Ant_Value_Undefined;
  } else request_fail_server_body(req->request_obj);
}

static void body_discard(server_request_t *req, const char *message) {
  ant_t *js = req->server->js;

  req->body_discard = true;
  ant_http1_buffer_free(&req->body_buf);

  if (rs_is_stream(req->body_stream))
    readable_stream_error(js, req->body_stream, make_dom_exception(js, message, "AbortError"));
  else request_fail_server_body(req->request_obj);
}

static void body_enqueue(server_request_t *req, const char *data, size_t len) {
  ant_t *js = req->server->js;
  ant_value_t controller = rs_stream_controller(js, req->body_stream);

  if (!rs_default_controller_can_close_or_enqueue(rs_get_controller(controller), rs_get_stream(req->body_stream))) return;

  ant_value_t chunk = server_make_chunk(js, data, len);
  if (is_err(chunk)) {
    readable_stream_error(js, req->body_stream, Ant_Error_ConsumeMarker(js, chunk));
    return;
  }

  ant_value_t step = rs_controller_enqueue(js, controller, chunk);
  if (is_err(step)) js_take_thrown(js, step);
}

static bool body_deliver(server_request_t *req, const char *data, size_t len) {
  if (!rs_is_stream(req->body_stream)) return ant_http1_buffer_append(&req->body_buf, data, len);
  body_enqueue(req, data, len);
  return true;
}

static bool body_backpressure(server_request_t *req) {
  ant_t *js = req->server->js;
  rs_stream_t *stream = rs_get_stream(req->body_stream);
  if (!stream || stream->state != RS_STATE_READABLE) return false;

  rs_controller_t *controller = rs_get_controller(rs_stream_controller(js, req->body_stream));
  return controller && controller->queue_total_size >= controller->strategy_hwm;
}

static void body_finish(server_conn_t *cs, server_request_t *req) {
  ant_t *js = req->server->js;
  req->body_pending = false;

  if (rs_is_stream(req->body_stream)) {
    rs_controller_close(js, rs_stream_controller(js, req->body_stream));
  } else if (!req->body_discard) {
    size_t len = 0;
    uint8_t *data = (uint8_t *)ant_http1_buffer_take(&req->body_buf, &len);
    ant_value_t waiter = req->body_waiter;

    req->body_waiter = Ant_Value_Undefined;
    request_complete_server_body(js, req->request_obj, data, len, waiter, req->body_waiter_mode);
  }

  if (!req->response_done) return;
  if (cs->server->stopping || !req->keep_alive) ant_conn_close(cs->conn);
  else server_conn_request_complete(cs, req);
}

static void body_reject(server_conn_t *cs, server_request_t *req) {
  ant_conn_t *conn = cs->conn;
  bool overflow = cs->parser.ctx.body_overflow || cs->parser.ctx.chunk_extension_overflow;

  server_body_fail(req, overflow ? "Request body too large" : "Invalid request body");
  if (req->response_done && !cs->server->stopping) {
    server_conn_discard_input(cs);
    ant_conn_shutdown_write(conn);
    return;
  }

  if (req->response_started || req->response_finishing) {
    ant_conn_close(conn);
    return;
  }

  req->response_finishing = true;
  if (overflow) server_conn_send_status(conn, 413);
  else server_conn_send_status(conn, 400);
}

void server_body_feed(server_conn_t *cs) {
  server_request_t *req = cs->active_req;
  ant_conn_t *conn = cs->conn;

  const char *body = NULL;
  size_t body_len = 0;
  size_t consumed = 0;
  size_t len = ant_conn_buffer_len(conn);
  if (len == 0) return;

  ant_http1_parse_result_t result = ant_http1_conn_parser_stream(
    &cs->parser, ant_conn_buffer(conn), len,
    &body, &body_len, &consumed
  );

  if (result == ANT_HTTP1_PARSE_ERROR) {
    body_reject(cs, req);
    return;
  }

  if (body_len > 0 && !req->body_discard && !body_deliver(req, body, body_len)) {
    ant_conn_close(conn);
    return;
  }

  ant_conn_consume(conn, consumed);
  if (result == ANT_HTTP1_PARSE_OK) body_finish(cs, req);
  else if (!req->body_discard && body_backpressure(req)) ant_conn_pause_read(conn);
}

void server_body_response_done(server_conn_t *cs, server_request_t *req) {
  bool reading = rs_is_stream(req->body_stream)
    ? rs_stream_unusable(req->body_stream)
    : vtype(req->body_waiter) == kTypePromise;

  req->response_done = true;
  if (!reading && !req->body_discard)
    body_discard(req, "The request body was not read before the response completed");

  ant_conn_resume_read(cs->conn);
  server_body_feed(cs);
}

static ant_value_t body_pull(ant_params_t) {
  server_request_t *req = js_get_native(call_func, SERVER_REQUEST_NATIVE_TAG);
  if (req && req->body_pending && req->conn) ant_conn_resume_read(req->conn);
  return Ant_Value_Undefined;
}

static ant_value_t body_cancel(ant_params_t) {
  server_request_t *req = js_get_native(call_func, SERVER_REQUEST_NATIVE_TAG);
  if (!req || !req->body_pending) return Ant_Value_Undefined;

  req->body_discard = true;
  if (req->conn) ant_conn_resume_read(req->conn);
  return Ant_Value_Undefined;
}

static ant_value_t body_open_stream(ant_t *js, void *ctx) {
  server_request_t *req = ctx;

  req->body_pull = js_heavy_mkfun_native(js, body_pull, req, SERVER_REQUEST_NATIVE_TAG);
  req->body_cancel = js_heavy_mkfun_native(js, body_cancel, req, SERVER_REQUEST_NATIVE_TAG);

  ant_value_t stream = rs_create_stream(js, req->body_pull, req->body_cancel, 1.0);
  if (is_err(stream)) return stream;

  req->body_stream = stream;
  if (req->body_buf.len > 0) body_enqueue(req, req->body_buf.data, req->body_buf.len);
  ant_http1_buffer_free(&req->body_buf);

  return stream;
}

static void body_consume(ant_t *js, void *ctx, ant_value_t promise, int mode) {
  server_request_t *req = ctx;
  req->body_waiter = promise;
  req->body_waiter_mode = mode;
}

const request_body_source_t server_body_source = {
  .open_stream = body_open_stream,
  .consume = body_consume,
};
