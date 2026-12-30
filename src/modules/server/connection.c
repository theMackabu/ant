#include <compat.h> // IWYU pragma: keep

#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "ant.h"
#include "errors.h"
#include "internal.h"
#include "list.h"
#include "silver/call.h"

#include "modules/headers.h"
#include "modules/http.h"
#include "modules/websocket.h"
#include "server_internal.h"

static constexpr size_t PIPELINE_BUFFER_MAX = 64 * 1024;
static constexpr uint64_t REJECTED_IDLE_MS = 2000;
static constexpr uint64_t REJECTED_TOTAL_MS = 30000;
static constexpr uintptr_t WRITE_ACTION_MASK = 7;

static_assert(alignof(server_request_t) > WRITE_ACTION_MASK, "write actions are packed into request pointers");
static_assert(SERVER_WRITE_UPGRADE <= WRITE_ACTION_MASK, "write actions are packed into request pointers");

static void conn_on_read(ant_conn_t *conn, ssize_t nread, void *user_data);

void server_conn_maybe_free(server_conn_t *cs) {
  if (cs->conn || cs->active_req || cs->request.refs > 0) return;
  free(cs);
}

void server_drain(uv_timer_t *timer) {
  server_runtime_t *server = timer->data;
  server_conn_t *batch = server->draining;

  server->draining = NULL;
  if (batch) batch->pprev = &batch;

  while (batch) {
    server_conn_t *cs = batch;
    ant_conn_t *conn = cs->conn;

    Ant_List_Remove(cs);
    if (cs->active_req || ant_conn_is_closing(conn) || ant_conn_buffer_len(conn) == 0) continue;
    conn_on_read(conn, (ssize_t)ant_conn_buffer_len(conn), server);
  }
}

static void conn_schedule_drain(server_conn_t *cs) {
  server_runtime_t *server = cs->server;
  if (Ant_List_IsLinked(cs)) return;

  Ant_List_Insert(&server->draining, cs);
  if (!uv_is_active((uv_handle_t *)&server->drain_timer))
    uv_timer_start(&server->drain_timer, server_drain, 0, 0);
}

void server_conn_request_complete(server_conn_t *cs, server_request_t *req) {
  ant_conn_t *conn = cs->conn;

  ant_conn_consume(conn, req->consumed_len);
  ant_http1_conn_parser_reset(&cs->parser);
  cs->active_req = NULL;

  ant_conn_set_timeout_ms(conn, cs->server->config.idle_timeout_ms);
  ant_conn_resume_read(conn);
  server_request_release(req);

  if (ant_conn_buffer_len(conn) > 0) conn_schedule_drain(cs);
}

static void conn_after_write(ant_conn_t *conn, server_request_t *req, server_write_action_t action) {
  server_conn_t *cs = ant_conn_get_user_data(conn);

  switch (action) {
  case SERVER_WRITE_NONE: break;

  case SERVER_WRITE_STREAM_READ:
    if (!server_response_resume_stream(req)) ant_conn_close(conn);
    break;

  case SERVER_WRITE_KEEP_ALIVE:
    server_network_finish(req);
    if (!cs) break;

    if (cs->server->stopping || cs->peer_ended) ant_conn_close(conn);
    else if (req->body_pending) server_body_response_done(cs, req);
    else server_conn_request_complete(cs, req);
    break;

  case SERVER_WRITE_UPGRADE:
    server_network_finish(req);
    if (cs) server_websocket_open(cs, req);
    break;

  case SERVER_WRITE_CLOSE:
    if (req) server_network_finish(req);
    if (!cs || cs->server->stopping) ant_conn_close(conn);
    else if (cs->rejected) ant_conn_shutdown_write(conn);
    else if (req && req->body_pending) {
      server_body_response_done(cs, req);
      if (!ant_conn_is_closing(conn)) ant_conn_shutdown_write(conn);
    } else ant_conn_close(conn);
    break;
  }
}

static void conn_on_write(ant_conn_t *conn, int status, void *user_data) {
  uintptr_t packed = (uintptr_t)user_data;
  server_request_t *req = (server_request_t *)(packed & ~WRITE_ACTION_MASK);
  server_write_action_t action = (server_write_action_t)(packed & WRITE_ACTION_MASK);

  if (status < 0) {
    if (!ant_conn_is_closing(conn)) ant_conn_close(conn);
    if (req) server_network_fail(req, uv_strerror(status));
  } else if (!ant_conn_is_closing(conn)) conn_after_write(conn, req, action);

  if (req) server_request_release(req);
}

bool server_conn_write(ant_conn_t *conn, server_request_t *req, char *data, size_t len, server_write_action_t action) {
  if (!conn || ant_conn_is_closing(conn)) {
    if (req) server_network_fail(req, "connection closed");
    free(data);
    return false;
  }

  if (req) {
    req->refs++;
    req->network_encoded_length += len;
    if (action == SERVER_WRITE_KEEP_ALIVE || action == SERVER_WRITE_CLOSE) req->response_finishing = true;
  }

  int rc = ant_conn_write(conn, data, len, conn_on_write, (void *)((uintptr_t)req | action));
  if (rc == 0) return true;

  if (req) {
    server_network_fail(req, uv_strerror(rc));
    server_request_release(req);
  }

  ant_conn_close(conn);
  return false;
}

void server_conn_discard_input(server_conn_t *cs) {
  uint64_t now = uv_now(cs->server->loop);
  if (!cs->rejected) cs->request_start_ms = now;
  cs->rejected = true;

  ant_conn_consume(cs->conn, ant_conn_buffer_len(cs->conn));
  ant_conn_set_timeout_ms(cs->conn, REJECTED_IDLE_MS);
  if (now - cs->request_start_ms >= REJECTED_TOTAL_MS) ant_conn_close(cs->conn);
}

void server_conn_send_status(ant_conn_t *conn, int status) {
  const char *text = ant_http1_default_status_text(status);
  ant_http1_buffer_t buf;
  ant_http1_buffer_init(&buf);

  if (!ant_http1_write_basic_response(
    &buf, status, text, "text/plain;charset=UTF-8",
    (const uint8_t *)text, strlen(text), false
  )) {
    ant_http1_buffer_free(&buf);
    ant_conn_close(conn);
    return;
  }

  server_conn_discard_input(ant_conn_get_user_data(conn));
  ant_conn_resume_read(conn);

  size_t len = 0;
  char *out = ant_http1_buffer_take(&buf, &len);
  server_conn_write(conn, NULL, out, len, SERVER_WRITE_CLOSE);
}

static void conn_send_continue(server_request_t *req) {
  static const char head[] = "HTTP/1.1 100 Continue\r\n\r\n";
  char *out = malloc(sizeof(head) - 1);
  if (!out) return;

  memcpy(out, head, sizeof(head) - 1);
  server_conn_write(req->conn, req, out, sizeof(head) - 1, SERVER_WRITE_NONE);
}

static bool conn_expects_continue(const ant_http1_parsed_request_t *parsed) {
  if (parsed->http_major != 1 || parsed->http_minor < 1) return false;
  for (const ant_http_header_t *hdr = parsed->headers; hdr; hdr = hdr->next)
    if (strcasecmp(hdr->name, "expect") == 0) return strcasecmp(hdr->value, "100-continue") == 0;
  return false;
}

static void conn_dispatch(server_conn_t *cs, ant_http1_parsed_request_t *parsed, size_t consumed_len, bool streaming) {
  server_runtime_t *server = cs->server;
  server_request_t *req = &cs->request;
  ant_conn_t *conn = cs->conn;
  ant_t *js = server->js;

  bool keep_alive = parsed->keep_alive;
  bool head_only = parsed->method && strcmp(parsed->method, "HEAD") == 0;
  bool expect_continue = streaming && conn_expects_continue(parsed);
  ant_http_header_t *raw_headers = NULL;

  if (!server_network_capture_request(parsed->headers, &raw_headers)) {
    ant_http1_free_parsed_request(parsed);
    server_conn_send_status(conn, 500);
    return;
  }

  headers_data_t *header_data = headers_data_take_http_headers(&parsed->headers);
  ant_value_t headers = header_data
    ? headers_create_from_data(js, header_data)
    : Ant_Error_CreateOutOfMemory(js);

  if (is_err(headers)) {
    js_take_thrown(js, headers);
    ant_http_headers_free(raw_headers);
    ant_http1_free_parsed_request(parsed);
    server_conn_send_status(conn, 500);
    return;
  }

  uint8_t *body = parsed->body;
  size_t body_len = parsed->body_len;
  size_t content_length = parsed->content_length;

  parsed->body = NULL;
  parsed->body_len = 0;

  ant_value_t request_obj = request_create_server(js, &(request_server_init_t){
    .method = parsed->method,
    .target = parsed->target,
    .host = parsed->host,
    .server_hostname = server->config.hostname,
    .content_type = parsed->content_type,
    .headers = headers,
    .body = streaming ? NULL : body,
    .body_len = streaming ? 0 : body_len,
    .body_source = streaming ? &server_body_source : NULL,
    .body_source_ctx = req,
    .server_port = server->config.port,
    .absolute_target = parsed->absolute_target,
    .canonical_host = parsed->canonical_host,
  });

  ant_http1_free_parsed_request(parsed);

  if (is_err(request_obj)) {
    js_take_thrown(js, request_obj);
    ant_http_headers_free(raw_headers);
    if (streaming) free(body);
    server_conn_send_status(conn, 500);
    return;
  }

  server_request_reset(req);
  req->raw_headers = raw_headers;
  req->request_obj = request_obj;
  req->consumed_len = consumed_len;
  req->keep_alive = keep_alive;
  req->head_only = head_only;
  req->refs = 1;

  Ant_List_Insert(&server->requests, req);
  cs->active_req = req;

  if (streaming) {
    server_body_begin(req, body, body_len, content_length);
    if (expect_continue) conn_send_continue(req);
  }

  server_network_start(req);
  ant_conn_set_timeout_ms(conn, server->config.request_timeout_ms);

  ant_value_t args[2] = { request_obj, server->server_ctx };
  server_respond(req, sv_call_value(js, server->fetch_fn, server->export_obj, args, 2));
}

static void conn_reject(server_conn_t *cs) {
  if (cs->parser.ctx.header_overflow)
    server_conn_send_status(cs->conn, 431);
  else if (cs->parser.ctx.body_overflow || cs->parser.ctx.chunk_extension_overflow)
    server_conn_send_status(cs->conn, 413);
  else server_conn_send_status(cs->conn, 400);
}

static void conn_on_read(ant_conn_t *conn, ssize_t nread, void *user_data) {
  server_conn_t *cs = ant_conn_get_user_data(conn);
  if (!cs) return;

  server_runtime_t *server = cs->server;
  if (is_object_type(cs->websocket_obj)) {
    cs->websocket_ping_sent = false;
    ant_websocket_server_on_read(server->js, cs->websocket_obj, conn);
    return;
  }

  if (cs->rejected) {
    server_conn_discard_input(cs);
    return;
  }

  server_request_t *req = cs->active_req;
  if (req) {
    if (req->body_pending) server_body_feed(cs);
    else if (ant_conn_buffer_len(conn) - req->consumed_len >= PIPELINE_BUFFER_MAX) ant_conn_pause_read(conn);
    return;
  }

  size_t len = ant_conn_buffer_len(conn);
  if (len == 0) return;

  uint64_t now = uv_now(server->loop);
  if (!cs->request_started) {
    cs->request_started = true;
    cs->request_start_ms = now;
  }

  uint64_t limit = server->config.request_timeout_ms;
  uint64_t elapsed = now - cs->request_start_ms;
  ant_conn_set_timeout_ms(conn, limit == 0 ? 0 : elapsed >= limit ? 1 : limit - elapsed);

  ant_http1_parsed_request_t parsed = {0};
  size_t consumed = 0;

  switch (ant_http1_conn_parser_execute(&cs->parser, ant_conn_buffer(conn), len, &parsed, &consumed)) {
  case ANT_HTTP1_PARSE_ERROR:
    ant_http1_free_parsed_request(&parsed);
    conn_reject(cs);
    return;

  case ANT_HTTP1_PARSE_OK:
    cs->request_started = false;
    conn_dispatch(cs, &parsed, consumed, false);
    return;

  case ANT_HTTP1_PARSE_INCOMPLETE:
    if (!cs->parser.ctx.headers_complete) return;
    if (!ant_http1_conn_parser_begin_stream(&cs->parser, &parsed)) {
      ant_http1_free_parsed_request(&parsed);
      server_conn_send_status(conn, 400);
      return;
    }

    ant_conn_consume(conn, ant_conn_buffer_len(conn));
    cs->request_started = false;
    conn_dispatch(cs, &parsed, 0, true);
    return;
  }
}

static void conn_on_end(ant_conn_t *conn, void *user_data) {
  server_conn_t *cs = ant_conn_get_user_data(conn);
  server_request_t *req = cs ? cs->active_req : NULL;

  if (cs && cs->rejected) ant_conn_mark_read_done(conn);
  else if (req && req->response_finishing && !req->body_pending) cs->peer_ended = true;
  else ant_conn_close(conn);
}

static void conn_on_accept(ant_listener_t *listener, ant_conn_t *conn, void *user_data) {
  server_runtime_t *server = user_data;
  server_conn_t *cs = calloc(1, sizeof(*cs));

  if (!cs) {
    ant_conn_close(conn);
    return;
  }

  cs->server = server;
  cs->conn = conn;
  cs->websocket_obj = Ant_Value_Undefined;
  cs->request.cs = cs;
  server_request_reset(&cs->request);

  ant_http1_conn_parser_init(&cs->parser);
  cs->parser.ctx.body_limit = server->config.max_request_body_size;

  ant_conn_set_user_data(conn, cs);
  ant_conn_set_no_delay(conn, true);
}

static void conn_on_close(ant_conn_t *conn, void *user_data) {
  server_runtime_t *server = user_data;
  server_conn_t *cs = ant_conn_get_user_data(conn);

  if (cs) {
    server_request_t *req = cs->active_req;

    ant_conn_set_user_data(conn, NULL);
    cs->conn = NULL;
    Ant_List_Remove(cs);

    if (is_object_type(cs->websocket_obj)) {
      ant_websocket_server_on_close(server->js, cs->websocket_obj);
      cs->websocket_obj = Ant_Value_Undefined;
    } else ant_http1_conn_parser_free(&cs->parser);

    if (req) {
      server_request_abort(req, "Client disconnected");
      server_body_fail(req, "Client disconnected");
      server_response_cancel_body(req, "Client disconnected");

      req->conn = NULL;
      cs->active_req = NULL;

      if (server->js->destroying) req->refs = 1;
      server_request_release(req);
    } else server_conn_maybe_free(cs);
  }

  server_maybe_finish_stop(server);
}

static void conn_on_timeout(ant_conn_t *conn, void *user_data) {
  server_conn_t *cs = ant_conn_get_user_data(conn);
  if (cs && is_object_type(cs->websocket_obj) && server_websocket_on_timeout(cs)) return;
  ant_conn_close(conn);
}

static void conn_on_listener_close(ant_listener_t *listener, void *user_data) {
  server_maybe_finish_stop(user_data);
}

const ant_listener_callbacks_t server_conn_callbacks = {
  .on_accept = conn_on_accept,
  .on_read = conn_on_read,
  .on_end = conn_on_end,
  .on_conn_close = conn_on_close,
  .on_timeout = conn_on_timeout,
  .on_listener_close = conn_on_listener_close,
};
