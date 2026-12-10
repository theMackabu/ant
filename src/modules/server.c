#include <compat.h> // IWYU pragma: keep

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <signal.h>
#include <uv.h>

#include "silver/call.h"
#include "ant.h"
#include "cfunc.h"
#include "errors.h"
#include "inspector.h"
#include "internal.h"
#include "output.h"
#include "ptr.h"
#include "watch.h"

#include "gc/modules.h"
#include "net/connection.h"
#include "net/listener.h"
#include "net/listen_policy.h"
#include "streams/readable.h"

#include "http/http1_parser.h"
#include "http/http1_writer.h"
#include "http/eventsource.h"
#include "http/websocket.h"

#include "modules/assert.h"
#include "modules/abort.h"
#include "modules/blob.h"
#include "modules/buffer.h"
#include "modules/headers.h"
#include "modules/request.h"
#include "modules/response.h"
#include "modules/server.h"
#include "modules/domexception.h"
#include "modules/websocket.h"

static constexpr uint32_t SERVER_REQUEST_NATIVE_TAG = Ant_NativeTag("SREQ");
static constexpr uint32_t SERVER_RUNTIME_NATIVE_TAG = Ant_NativeTag("SRTM");
static constexpr uint32_t SERVER_SSE_NATIVE_TAG = Ant_NativeTag("SSER");

typedef struct stop_waiter_s {
  ant_value_t promise;
  struct stop_waiter_s *next;
} stop_waiter_t;

typedef enum {
  SERVER_WRITE_NONE = 0,
  SERVER_WRITE_CLOSE_CLIENT,
  SERVER_WRITE_STREAM_READ,
  SERVER_WRITE_KEEP_ALIVE,
  SERVER_WRITE_WEBSOCKET_UPGRADE,
} server_write_action_t;

typedef struct {
  server_request_t *request;
  ant_conn_t *conn;
  server_write_action_t action;
} server_write_req_t;

struct server_request_s {
  server_runtime_t *server;
  server_conn_state_t *conn_state;
  ant_conn_t *conn;
  
  ant_value_t request_obj;
  ant_value_t response_obj;
  ant_value_t response_promise;
  ant_value_t response_reader;
  ant_value_t response_read_promise;
  ant_value_t body_stream;
  ant_value_t body_pull;
  ant_value_t body_cancel;
  ant_value_t body_waiter;
  
  ant_http_header_t *raw_headers;
  ant_http1_buffer_t pending;
  ant_http1_buffer_t body_buf;
  
  struct server_request_s *next;
  size_t consumed_len;
  
  int refs;
  int body_waiter_mode;
  uint64_t network_request_id;
  size_t network_encoded_length;
  
  bool keep_alive;
  bool response_started;
  bool response_finishing;
  bool response_done;
  bool body_pending;
  bool body_discard;
  bool network_finished;
};

struct server_conn_state_s {
  server_runtime_t *server;
  ant_conn_t *conn;
  
  ant_http1_conn_parser_t parser;
  uv_timer_t drain_timer;
  server_request_t request;
  server_request_t *active_req;
  ant_value_t websocket_obj;
  
  uint64_t request_start_ms;
  bool request_started;
  bool drain_timer_closed;
  bool drain_scheduled;
  bool peer_ended;
};

struct server_runtime_s {
  ant_t *js;
  server_runtime_t *next;
  
  ant_value_t export_obj;
  ant_value_t fetch_fn;
  ant_value_t server_ctx;
  uv_loop_t *loop;
  
  ant_listener_t listener;
  uv_signal_t sigint_handle;
  uv_signal_t sigterm_handle;
  stop_waiter_t *stop_waiters;
  server_request_t *requests;
  
  char *hostname;
  char *unix_path;
  
  uint64_t request_timeout_ms;
  uint64_t idle_timeout_ms;
  uint64_t websocket_idle_timeout_ms;
  size_t websocket_max_payload_len;
  size_t max_request_body_size;
  
  int port;
  int fd;
  uint32_t generation;
  bool websocket_per_message_deflate;
  bool sigint_closed;
  bool sigterm_closed;
  bool stopping;
  bool force_stop;
  bool start_failed;
};

struct server_sse_state_s {
  ant_value_t obj;
  ant_value_t response_obj;
  ant_value_t stream_obj;
  ant_value_t controller_obj;
  bool closed;
};

static inline void server_request_retain(server_request_t *req) {
  if (req) req->refs++;
}

static inline server_request_t *server_current_request(ant_t *js, ant_value_t call_func) {
  return (server_request_t *)js_get_native(call_func, SERVER_REQUEST_NATIVE_TAG);
}

static inline server_runtime_t *server_current_runtime(ant_t *js, ant_value_t call_func) {
  return (server_runtime_t *)js_get_native(call_func, SERVER_RUNTIME_NATIVE_TAG);
}

static ant_value_t server_mkreqfun(
  ant_t *js,
  ant_cfunc_t fn,
  server_request_t *req
) {
  ant_value_t func = js_heavy_mkfun(js, fn, Ant_Value_Undefined);
  js_set_native(func, req, SERVER_REQUEST_NATIVE_TAG);
  return func;
}

static ant_value_t server_mkruntimefun(
  ant_t *js,
  ant_cfunc_t fn,
  server_runtime_t *server
) {
  ant_value_t func = js_heavy_mkfun(js, fn, server->server_ctx);
  js_set_native(func, server, SERVER_RUNTIME_NATIVE_TAG);
  return func;
}

static void server_runtime_link(server_runtime_t *server) {
  server->next = server->js->server_runtimes;
  server->js->server_runtimes = server;
}

static void server_runtime_unlink(server_runtime_t *server) {
  server_runtime_t **cursor = &server->js->server_runtimes;

  while (*cursor) {
    if (*cursor == server) {
      *cursor = server->next;
      server->next = NULL;
      return;
    }
    cursor = &(*cursor)->next;
  }
}

static void server_runtime_finalize(ant_t *js, ant_object_t *obj) {
  ant_value_t value = js_obj_from_ptr(obj);
  server_runtime_t *server = js_get_native(value, SERVER_RUNTIME_NATIVE_TAG);

  if (!server) return;
  js_clear_native(value, SERVER_RUNTIME_NATIVE_TAG);
  server_runtime_unlink(server);
  
  free(server->unix_path);
  free(server->hostname);
  free(server);
}

static void server_adopt_listener_address(server_runtime_t *server) {
  char name[1024];
  size_t len = sizeof(name);

  if (server->listener.kind == ANT_LISTENER_KIND_PIPE) {
    if (uv_pipe_getsockname(&server->listener.handle.pipe, name, &len) == 0 && len > 0)
      server->unix_path = strndup(name, len);
    return;
  }

  struct sockaddr_storage addr;
  int addr_len = sizeof(addr);
  if (uv_tcp_getsockname(&server->listener.handle.tcp, (struct sockaddr *)&addr, &addr_len) != 0) return;
  if (uv_ip_name((struct sockaddr *)&addr, name, sizeof(name)) != 0) return;

  char *hostname = strdup(name);
  if (!hostname) return;
  free(server->hostname);
  server->hostname = hostname;
}

static ant_value_t server_mk_listen_error(ant_t *js, int status, const server_runtime_t *server) {
  const char *code = uv_err_name(status);
  const char *message = uv_strerror(status);
  ant_value_t props = Ant_Object_CreateBare(js);

  if (!code) code = "UNKNOWN";
  if (!message) message = "unknown error";

  js_set(js, props, "code", js_mkstr(js, code, strlen(code)));
  js_set(js, props, "errno", Ant_Value_FromNumber((double)status));
  js_set(js, props, "syscall", js_mkstr(js, "listen", 6));

  if (server && server->unix_path) {
    js_set(js, props, "path", js_mkstr(js, server->unix_path, strlen(server->unix_path)));
    return js_mkerr_props(
      js, JS_ERR_GENERIC, props,
      "%s: %s, listen %s",
      code, message, server->unix_path
    );
  }

  if (server && server->hostname) {
    js_set(js, props, "address", js_mkstr(js, server->hostname, strlen(server->hostname)));
    js_set(js, props, "port", Ant_Value_FromNumber((double)server->port));
    return js_mkerr_props(
      js, JS_ERR_GENERIC, props,
      "%s: %s, listen %s:%d",
      code, message, server->hostname, server->port
    );
  }

  return js_mkerr_props(
    js, JS_ERR_GENERIC, props,
    "%s: %s, listen",
    code, message
  );
}

static void server_remove_request(server_runtime_t *server, server_request_t *req) {
  server_request_t **it = NULL;
  if (!server || !req) return;

  for (it = &server->requests; *it; it = &(*it)->next) {
  if (*it == req) {
    *it = req->next;
    return;
  }}
}

static void server_request_reset(server_request_t *req) {
  server_runtime_t *server = NULL;
  server_conn_state_t *conn_state = NULL;

  if (!req) return;
  server = req->server;
  conn_state = req->conn_state;
  
  ant_http_headers_free(req->raw_headers);
  ant_http1_buffer_free(&req->pending);
  ant_http1_buffer_free(&req->body_buf);
  
  if (is_object_type(req->body_pull)) js_clear_native(req->body_pull, SERVER_REQUEST_NATIVE_TAG);
  if (is_object_type(req->body_cancel)) js_clear_native(req->body_cancel, SERVER_REQUEST_NATIVE_TAG);
  
  *req = (server_request_t){
    .server = server,
    .conn_state = conn_state,
    .conn = conn_state ? conn_state->conn : NULL,
    .request_obj = Ant_Value_Undefined,
    .response_obj = Ant_Value_Undefined,
    .response_promise = Ant_Value_Undefined,
    .response_reader = Ant_Value_Undefined,
    .response_read_promise = Ant_Value_Undefined,
    .body_stream = Ant_Value_Undefined,
    .body_pull = Ant_Value_Undefined,
    .body_cancel = Ant_Value_Undefined,
    .body_waiter = Ant_Value_Undefined,
    .raw_headers = NULL,
  };
}

static void server_conn_state_maybe_free(server_conn_state_t *cs) {
  if (!cs) return;
  if (cs->conn) return;
  if (cs->active_req) return;
  if (cs->request.refs > 0) return;
  if (!cs->drain_timer_closed) return;
  free(cs);
}

static void server_request_release(server_request_t *req) {
  if (!req) return;
  if (--req->refs > 0) return;

  server_remove_request(req->server, req);
  server_request_reset(req);
  server_conn_state_maybe_free(req->conn_state);
}

static char *server_request_url(server_request_t *req) {
  request_data_t *data = req && is_object_type(req->request_obj) ? request_get_data(req->request_obj) : NULL;
  return data ? build_href(&data->url) : NULL;
}

static void server_network_start(server_request_t *req) {
  if (!ant_inspector_network_active()) return;

  request_data_t *data = req && is_object_type(req->request_obj) ? request_get_data(req->request_obj) : NULL;
  char *url = server_request_url(req);
  
  if (!req || !data || !url) {
    free(url);
    return;
  }
  
  req->network_request_id = ant_inspector_network_request(
    data->method, url,
    "Fetch", "Server",
    data->has_body && data->body_data && data->body_size > 0,
    req->raw_headers
  );
  
  req->network_encoded_length = 0;
  req->network_finished = false;
  
  if (data->has_body && data->body_data && data->body_size > 0) ant_inspector_network_set_request_body(
    req->network_request_id, 
    data->body_data, data->body_size
  );
  
  free(url);
}

static void server_network_response(
  server_request_t *req, int status,
  const char *status_text,
  const char *mime_type,
  const ant_http_header_t *headers
) {
  if (!req || req->network_request_id == 0) return;

  char *url = server_request_url(req);
  if (!req || !url) {
    free(url);
    return;
  }
  
  ant_inspector_network_response(
    req->network_request_id, url,
    status, status_text,
    mime_type, "Fetch", headers
  );
  
  free(url);
}

static void server_network_finish(server_request_t *req) {
  if (!req || req->network_finished) return;
  ant_inspector_network_finish(req->network_request_id, req->network_encoded_length);
  req->network_finished = true;
}

static void server_network_fail(server_request_t *req, const char *message) {
  if (!req || req->network_finished) return;
  ant_inspector_network_fail(req->network_request_id, message ? message : "server request failed", false, "Fetch");
  req->network_finished = true;
}

static server_request_t *server_find_request(server_runtime_t *server, ant_value_t request_obj) {
  server_request_t *req = NULL;
  if (!server || !is_object_type(request_obj)) return NULL;

  for (req = server->requests; req; req = req->next) {
    if (req->request_obj == request_obj) return req;
  }
  return NULL;
}
static void stop_waiters_resolve(server_runtime_t *server) {
  stop_waiter_t *waiter = server->stop_waiters;
  server->stop_waiters = NULL;

  while (waiter) {
    stop_waiter_t *next = waiter->next;
    js_resolve_promise(server->js, waiter->promise, Ant_Value_Undefined);
    free(waiter);
    waiter = next;
  }
}

static void server_maybe_finish_stop(server_runtime_t *server) {
  if (server && server->start_failed) {
    if (!ant_listener_is_closed(&server->listener) || !server->sigint_closed || !server->sigterm_closed) return;
    free(server->unix_path);
    free(server->hostname);
    free(server);
    return;
  }

  if (!server || !server->stopping) return;
  if (ant_listener_has_connections(&server->listener)) return;
  if (!ant_listener_is_closed(&server->listener) || !server->sigint_closed || !server->sigterm_closed) return;
  stop_waiters_resolve(server);
  server_runtime_unlink(server);
}

static void server_signal_close_cb(uv_handle_t *handle) {
  server_runtime_t *server = (server_runtime_t *)handle->data;
  if (!server) return;

  if (handle == (uv_handle_t *)&server->sigint_handle) server->sigint_closed = true;
  if (handle == (uv_handle_t *)&server->sigterm_handle) server->sigterm_closed = true;
  server_maybe_finish_stop(server);
}

static void server_abort_start(server_runtime_t *server) {
  server->start_failed = true;
  if (!ant_listener_abort(&server->listener)) server->listener.closed = true;
  uv_close((uv_handle_t *)&server->sigint_handle, server_signal_close_cb);
  uv_close((uv_handle_t *)&server->sigterm_handle, server_signal_close_cb);
}

static void server_close_idle_connections(server_runtime_t *server) {
  for (ant_conn_t *conn = server->listener.connections, *next; conn; conn = next) {
    next = conn->next;
    server_conn_state_t *cs = (server_conn_state_t *)ant_conn_get_user_data(conn);
    if (!cs || cs->active_req || is_object_type(cs->websocket_obj) || ant_conn_buffer_len(conn) > 0) continue;
    if (!ant_conn_is_closing(conn)) ant_conn_close(conn);
  }
}

static void server_begin_stop(server_runtime_t *server, bool force) {
  if (!server) return;
  if (force) server->force_stop = true;
  
  server->stopping = true;
  ant_listener_stop(&server->listener, server->force_stop);
  if (!server->force_stop) server_close_idle_connections(server);

  if (!uv_is_closing((uv_handle_t *)&server->sigint_handle))
    uv_close((uv_handle_t *)&server->sigint_handle, server_signal_close_cb);
  else server->sigint_closed = true;

  if (!uv_is_closing((uv_handle_t *)&server->sigterm_handle))
    uv_close((uv_handle_t *)&server->sigterm_handle, server_signal_close_cb);
  else server->sigterm_closed = true;

  server_maybe_finish_stop(server);
}

static void server_signal_cb(uv_signal_t *handle, int signum) {
  server_runtime_t *server = (server_runtime_t *)handle->data;
  server_begin_stop(server, false);
}

static ant_value_t server_headers_from_parsed(
  ant_t *js, ant_http1_parsed_request_t *parsed
) {
  headers_data_t *data = headers_data_take_http_headers(&parsed->headers);
  if (!data) return Ant_Error_CreateOutOfMemory(js);
  return headers_create_from_data(js, data);
}

static ant_http_header_t *server_copy_raw_headers(const ant_http_header_t *headers) {
  ant_http_header_t *head = NULL;
  ant_http_header_t **tail = &head;

  for (const ant_http_header_t *hdr = headers; hdr; hdr = hdr->next) {
    ant_http_header_t *copy = calloc(1, sizeof(*copy));
    if (!copy) {
      ant_http_headers_free(head);
      return NULL;
    }
    copy->name = strdup(hdr->name ? hdr->name : "");
    copy->value = strdup(hdr->value ? hdr->value : "");
    if (!copy->name || !copy->value) {
      free(copy->name);
      free(copy->value);
      free(copy);
      ant_http_headers_free(head);
      return NULL;
    }
    *tail = copy;
    tail = &copy->next;
  }

  return head;
}

typedef struct {
  ant_http_header_t *head;
  ant_http_header_t **tail;
  bool failed;
} server_header_capture_t;

static void server_capture_header(const char *name, const char *value, void *ctx) {
  server_header_capture_t *capture = (server_header_capture_t *)ctx;
  ant_http_header_t *header = NULL;

  if (!capture || capture->failed || !name || !value) return;
  header = calloc(1, sizeof(*header));
  if (!header) {
    capture->failed = true;
    return;
  }

  header->name = strdup(name);
  header->value = strdup(value);
  
  if (!header->name || !header->value) {
    free(header->name);
    free(header->value);
    free(header);
    capture->failed = true;
    return;
  }

  *capture->tail = header;
  capture->tail = &header->next;
}

static bool server_capture_response_headers(
  const headers_data_t *headers, bool body_is_stream,
  size_t body_size, bool keep_alive, ant_http_header_t **out
) {
  server_header_capture_t capture = {0};
  char content_length[64];

  *out = NULL;
  capture.tail = &capture.head;
  headers_data_for_each(headers, server_capture_header, &capture);
  
  if (!capture.failed) {
  if (body_is_stream) server_capture_header("transfer-encoding", "chunked", &capture);
  else {
    snprintf(content_length, sizeof(content_length), "%zu", body_size);
    server_capture_header("content-length", content_length, &capture);
  }}
  
  if (!capture.failed) 
    server_capture_header("connection", keep_alive ? "keep-alive" : "close", &capture);

  if (capture.failed) {
    ant_http_headers_free(capture.head);
    return false;
  }

  *out = capture.head;
  return true;
}

static ant_value_t server_call_fetch(server_runtime_t *server, ant_value_t request_obj) {
  ant_t *js = server->js;
  ant_value_t args[2] = { request_obj, server->server_ctx };
  return sv_call_value(js, server->fetch_fn, server->export_obj, args, 2);
}

static server_sse_state_t *server_sse_data(ant_value_t value) {
  return (server_sse_state_t *)js_get_native(value, SERVER_SSE_NATIVE_TAG);
}

static void server_sse_finalize(ant_t *js, ant_object_t *obj) {
  ant_value_t value = js_obj_from_ptr(obj);
  server_sse_state_t *state = server_sse_data(value);
  if (!state) return;
  js_clear_native(value, SERVER_SSE_NATIVE_TAG);
  free(state);
}

static ant_value_t server_make_chunk(ant_t *js, const char *data, size_t len) {
  ArrayBufferData *ab = create_array_buffer_data(js, len);
  if (!ab) return Ant_Error_CreateOutOfMemory(js);
  if (len > 0 && data) memcpy(ab->data, data, len);
  return create_typed_array(js, TYPED_ARRAY_UINT8, ab, 0, len, js->builtins.typedarray_protos[TYPED_ARRAY_UINT8]);
}

static ant_value_t server_sse_enqueue(ant_t *js, server_sse_state_t *state, char *data, size_t len) {
  if (!state || state->closed) {
    free(data);
    return Ant_Value_Undefined;
  }
  ant_value_t chunk = server_make_chunk(js, data, len);
  free(data);
  if (is_err(chunk)) return chunk;
  return rs_controller_enqueue(js, state->controller_obj, chunk);
}

static ant_value_t server_sse_send(ant_params_t) {
  server_sse_state_t *state = (server_sse_state_t *)js_get_native(call_func, SERVER_SSE_NATIVE_TAG);
  ant_value_t input = nargs > 0 ? args[0] : Ant_Value_Undefined;
  
  ant_value_t data_v = input;
  ant_value_t event_v = Ant_Value_Undefined;
  ant_value_t id_v = Ant_Value_Undefined;
  ant_value_t retry_v = Ant_Value_Undefined;
  ant_value_t data_s = 0;
  ant_value_t event_s = Ant_Value_Undefined;
  ant_value_t id_s = Ant_Value_Undefined;
  ant_value_t retry_s = Ant_Value_Undefined;
  
  const char *data = "";
  const char *event = NULL;
  const char *id = NULL;
  const char *retry = NULL;
  size_t out_len = 0;
  char *out = NULL;

  if (!state || state->closed) return Ant_Value_Undefined;
  if (is_object_type(input)) {
    data_v = js_get(js, input, "data");
    event_v = js_get(js, input, "event");
    id_v = js_get(js, input, "id");
    retry_v = js_get(js, input, "retry");
  }

  if (vtype(data_v) != kTypeUndefined && vtype(data_v) != kTypeNull) {
    data_s = js_tostring_val(js, data_v);
    if (is_err(data_s)) return data_s;
    data = js_getstr(js, data_s, NULL);
  }
  
  if (vtype(event_v) != kTypeUndefined && vtype(event_v) != kTypeNull) {
    event_s = js_tostring_val(js, event_v);
    if (is_err(event_s)) return event_s;
    event = js_getstr(js, event_s, NULL);
  }
  
  if (vtype(id_v) != kTypeUndefined && vtype(id_v) != kTypeNull) {
    id_s = js_tostring_val(js, id_v);
    if (is_err(id_s)) return id_s;
    id = js_getstr(js, id_s, NULL);
  }
  
  if (vtype(retry_v) != kTypeUndefined && vtype(retry_v) != kTypeNull) {
    retry_s = js_tostring_val(js, retry_v);
    if (is_err(retry_s)) return retry_s;
    retry = js_getstr(js, retry_s, NULL);
  }

  out = ant_sse_format_event(data, event, id, retry, &out_len);
  if (!out) return Ant_Error_CreateOutOfMemory(js);
  return server_sse_enqueue(js, state, out, out_len);
}

static ant_value_t server_sse_comment(ant_params_t) {
  server_sse_state_t *state = (server_sse_state_t *)js_get_native(call_func, SERVER_SSE_NATIVE_TAG);
  ant_value_t text_v = nargs > 0 ? js_tostring_val(js, args[0]) : js_mkstr(js, "", 0);
  const char *text = NULL;
  size_t out_len = 0;
  char *out = NULL;

  if (!state || state->closed) return Ant_Value_Undefined;
  if (is_err(text_v)) return text_v;
  text = js_getstr(js, text_v, NULL);
  out = ant_sse_format_comment(text, &out_len);
  if (!out) return Ant_Error_CreateOutOfMemory(js);
  return server_sse_enqueue(js, state, out, out_len);
}

static ant_value_t server_sse_close(ant_params_t) {
  server_sse_state_t *state = (server_sse_state_t *)js_get_native(call_func, SERVER_SSE_NATIVE_TAG);
  if (!state || state->closed) return Ant_Value_Undefined;
  state->closed = true;
  rs_controller_close(js, state->controller_obj);
  return Ant_Value_Undefined;
}

static ant_value_t server_event_source(ant_params_t) {
  server_sse_state_t *state = calloc(1, sizeof(*state));
  ant_value_t stream = 0;
  ant_value_t controller = 0;
  ant_value_t headers = 0;
  ant_value_t response = 0;
  ant_value_t obj = 0;

  if (!state) return Ant_Error_CreateOutOfMemory(js);

  stream = rs_create_stream(js, Ant_Value_Undefined, Ant_Value_Undefined, 1);
  if (is_err(stream)) { free(state); return stream; }
  controller = rs_stream_controller(js, stream);
  if (!is_object_type(controller)) { free(state); return js_mkerr_typed(js, JS_ERR_TYPE, "Failed to create EventSource stream"); }

  headers = headers_create_empty(js);
  if (is_err(headers)) { free(state); return headers; }
  headers_append_literal(js, headers, "Content-Type", "text/event-stream");
  headers_append_literal(js, headers, "Cache-Control", "no-cache");
  headers_append_literal(js, headers, "Connection", "keep-alive");

  response = response_create_fetched(js, &(response_fetched_init_t){
    .status = 200,
    .status_text = "OK",
    .headers = headers,
    .body_stream = stream,
    .body_type = "text/event-stream",
  });
  
  if (is_err(response)) { 
    free(state); 
    return response; 
  }

  obj = Ant_Object_CreateBare(js);
  state->obj = obj;
  state->response_obj = response;
  state->stream_obj = stream;
  state->controller_obj = controller;
  
  js_set_native(obj, state, SERVER_SSE_NATIVE_TAG);
  js_set_finalizer(obj, server_sse_finalize);
  js_set(js, obj, "response", response);
  js_set(js, obj, "_stream", stream);
  js_set(js, obj, "_controller", controller);
  
  ant_value_t send_fn = js_heavy_mkfun_native(js, server_sse_send, state, SERVER_SSE_NATIVE_TAG);
  ant_value_t comment_fn = js_heavy_mkfun_native(js, server_sse_comment, state, SERVER_SSE_NATIVE_TAG);
  ant_value_t close_fn = js_heavy_mkfun_native(js, server_sse_close, state, SERVER_SSE_NATIVE_TAG);
  
  js_set_slot_wb(js, send_fn, SLOT_ENTRIES, obj);
  js_set_slot_wb(js, comment_fn, SLOT_ENTRIES, obj);
  js_set_slot_wb(js, close_fn, SLOT_ENTRIES, obj);
  
  js_set(js, obj, "send", send_fn);
  js_set(js, obj, "comment", comment_fn);
  js_set(js, obj, "close", close_fn);
  
  return obj;
}

static ant_value_t server_upgrade_websocket_protocol(
  ant_t *js, ant_value_t options, const ant_http_header_t *request_headers, char **out
) {
  ant_value_t protocol_v = 0;
  ant_value_t protocol_s = 0;
  const char *protocol = NULL;
  const char *offered = NULL;

  *out = NULL;
  if (!is_object_type(options)) return Ant_Value_Undefined;

  protocol_v = js_get(js, options, "protocol");
  if (vtype(protocol_v) == kTypeUndefined || vtype(protocol_v) == kTypeNull) return Ant_Value_Undefined;

  protocol_s = js_tostring_val(js, protocol_v);
  if (is_err(protocol_s)) return protocol_s;

  protocol = js_getstr(js, protocol_s, NULL);
  if (!protocol || !*protocol) return Ant_Value_Undefined;

  offered = ant_ws_find_header(request_headers, "sec-websocket-protocol");
  if (!ant_ws_header_contains_token(offered, protocol))
    return js_mkerr_typed(js, JS_ERR_TYPE, "WebSocket subprotocol was not offered by the client");

  *out = strdup(protocol);
  if (!*out) return Ant_Error_CreateOutOfMemory(js);
  return Ant_Value_Undefined;
}

static ant_value_t server_upgrade_websocket(ant_params_t) {
  server_runtime_t *server = server_current_runtime(js, call_func);
  server_request_t *req = NULL;
  
  ant_value_t request_obj = nargs > 0 ? args[0] : Ant_Value_Undefined;
  ant_value_t options_obj = nargs > 1 ? args[1] : Ant_Value_Undefined;
  
  const ant_http_header_t *request_headers = NULL;
  const char *key = NULL;
  const char *extensions = NULL;
  
  char *accept = NULL;
  char *protocol = NULL;
  ant_value_t protocol_err = 0;
  bool per_message_deflate = false;
  ant_websocket_server_options_t ws_options = {0};
  
  ant_value_t socket = 0;
  ant_value_t response_headers = 0;
  ant_value_t response = 0;
  ant_value_t result = 0;

  if (!server || !is_object_type(request_obj)) return js_mkerr_typed(js, JS_ERR_TYPE, "upgradeWebSocket requires a Request");
  req = server_find_request(server, request_obj);
  if (!req || !req->conn) return js_mkerr_typed(js, JS_ERR_TYPE, "Request is no longer upgradeable");
  request_headers = headers_data_http_view(
    headers_get_data(request_get_headers(request_obj)));

  if (!ant_ws_validate_client_handshake(request_headers, &key)) {
    return js_mkerr_typed(js, JS_ERR_TYPE, "Invalid WebSocket upgrade request");
  }

  protocol_err = server_upgrade_websocket_protocol(js, options_obj, request_headers, &protocol);
  if (is_err(protocol_err)) return protocol_err;

  accept = ant_ws_accept_key(key);
  if (!accept) { free(protocol); return js_mkerr_typed(js, JS_ERR_TYPE, "Invalid WebSocket key"); }
  
  extensions = ant_ws_find_header(request_headers, "sec-websocket-extensions");
  per_message_deflate = server->websocket_per_message_deflate &&
    ant_ws_header_contains_extension(extensions, "permessage-deflate");
  
  ws_options.max_payload_len = server->websocket_max_payload_len;
  ws_options.per_message_deflate = per_message_deflate;
  
  socket = ant_websocket_accept_server(js, req->conn, request_obj, protocol, &ws_options);
  if (is_err(socket)) { free(accept); free(protocol); return socket; }

  response_headers = headers_create_empty(js);
  if (is_err(response_headers)) { free(accept); free(protocol); return response_headers; }
  headers_append_literal(js, response_headers, "Upgrade", "websocket");
  headers_append_literal(js, response_headers, "Connection", "Upgrade");
  headers_append_literal(js, response_headers, "Sec-WebSocket-Accept", accept);
  
  if (protocol) headers_append_literal(js, response_headers, "Sec-WebSocket-Protocol", protocol);
  if (per_message_deflate) headers_append_literal(
    js, response_headers,
    "Sec-WebSocket-Extensions",
    "permessage-deflate; server_no_context_takeover; client_no_context_takeover"
  );
  
  free(accept);
  free(protocol);

  response = response_create_fetched(js, &(response_fetched_init_t){
    .status = 101,
    .status_text = "Switching Protocols",
    .headers = response_headers,
  });
  
  if (is_err(response)) return response;
  response_set_websocket(response, socket);

  result = Ant_Object_CreateBare(js);
  js_set(js, result, "socket", socket);
  js_set(js, result, "response", response);
  
  return result;
}

static ant_value_t server_abort_signal_task(ant_params_t) {
  ant_value_t payload = js_get_slot(call_func, SLOT_DATA);
  ant_value_t signal = 0; ant_value_t reason = 0;
  if (vtype(payload) != kTypeObject) return Ant_Value_Undefined;

  signal = js_get(js, payload, "signal");
  reason = js_get(js, payload, "reason");

  if (abort_signal_is_signal(signal) && !abort_signal_is_aborted(signal))
    signal_do_abort(js, signal, reason);

  return Ant_Value_Undefined;
}

static void server_queue_abort_signal(ant_t *js, ant_value_t signal, ant_value_t reason) {
  ant_value_t callback = 0;
  ant_value_t payload = 0;

  if (!abort_signal_is_signal(signal) || abort_signal_is_aborted(signal)) return;
  payload = Ant_Object_CreateBare(js);
  if (is_err(payload)) return;

  js_set(js, payload, "signal", signal);
  js_set(js, payload, "reason", reason);
  callback = js_heavy_mkfun(js, server_abort_signal_task, payload);
  
  queue_microtask(js, callback);
}

static void server_abort_request(server_request_t *req, const char *message) {
  ant_t *js = NULL;
  
  ant_value_t signal = 0; ant_value_t reason = 0; ant_value_t abort_reason = 0;
  if (!req || !req->server || !is_object_type(req->request_obj)) return;

  js = req->server->js;
  abort_reason = js_get_slot(req->request_obj, SLOT_REQUEST_ABORT_REASON);
  if (vtype(abort_reason) != kTypeUndefined) return;

  reason = make_dom_exception(js, 
    message ? message : "The request was aborted", "AbortError"
  );
  
  js_set_slot_wb(js, req->request_obj, SLOT_REQUEST_ABORT_REASON, reason);
  signal = js_get_slot(req->request_obj, SLOT_REQUEST_SIGNAL);
  
  if (!abort_signal_is_signal(signal) || abort_signal_is_aborted(signal)) return;
  server_queue_abort_signal(js, signal, reason);
}

static bool server_response_chunk(server_request_t *req, ant_value_t value, const uint8_t **out, size_t *len) {
  blob_data_t *blob = NULL;

  if (vtype(value) == kTypeString) {
    *out = (const uint8_t *)js_getstr(req->server->js, value, len);
    if (!*out) *len = 0;
    return true;
  }

  if (is_object_type(value) && blob_is_blob(req->server->js, value)) {
    blob = blob_get_data(value);
    *out = blob ? blob->data : NULL;
    *len = blob ? blob->size : 0;
    return true;
  }

  return buffer_source_get_bytes(req->server->js, value, out, len);
}

static void server_cancel_response_body(server_request_t *req, const char *message) {
  ant_t *js = NULL;
  
  ant_value_t stream = 0;
  ant_value_t reason = 0;
  ant_value_t result = 0;

  if (!req || !req->server || !is_object_type(req->response_obj)) return;

  js = req->server->js;
  stream = js_get_slot(req->response_obj, SLOT_RESPONSE_BODY_STREAM);
  if (!rs_is_stream(stream)) return;

  reason = make_dom_exception(
    js, message ? message : "The response body was canceled",
    "AbortError"
  );
  
  result = readable_stream_cancel(js, stream, reason);
  if (vtype(result) == kTypePromise) promise_mark_handled(result);
}

static void server_start_stream_read(server_request_t *req);
static bool server_request_ensure_reader(server_request_t *req);
static void server_on_read(ant_conn_t *conn, ssize_t nread, void *user_data);
static void server_write_cb(ant_conn_t *conn, int status, void *user_data);

static void server_on_deferred_drain(uv_timer_t *handle) {
  server_conn_state_t *cs = handle ? (server_conn_state_t *)handle->data : NULL;

  if (!cs) return;
  cs->drain_scheduled = false;

  if (!cs->conn || cs->active_req) return;
  if (ant_conn_is_closing(cs->conn)) return;
  if (ant_conn_buffer_len(cs->conn) == 0) return;

  server_on_read(cs->conn, (ssize_t)ant_conn_buffer_len(cs->conn), cs->server);
}

static void server_on_drain_timer_close(uv_handle_t *handle) {
  server_conn_state_t *cs = handle ? (server_conn_state_t *)handle->data : NULL;

  if (!cs) return;
  cs->drain_timer_closed = true;
  cs->drain_scheduled = false;
  server_conn_state_maybe_free(cs);
}

static void server_schedule_drain(server_conn_state_t *cs) {
  if (!cs || !cs->conn) return;
  if (cs->drain_scheduled) return;

  cs->drain_scheduled = true;
  if (uv_timer_start(&cs->drain_timer, server_on_deferred_drain, 0, 0) != 0)
    cs->drain_scheduled = false;
}

static constexpr size_t SERVER_PIPELINE_BUFFER_MAX = 64 * 1024;
static constexpr size_t SERVER_STREAM_COALESCE_MAX = 64 * 1024;

static bool server_queue_write(ant_conn_t *conn, server_request_t *req, char *data, size_t len, server_write_action_t action) {
  server_write_req_t *wr = calloc(1, sizeof(*wr));
  int rc = 0;

  if (!conn || ant_conn_is_closing(conn)) {
    if (req) server_network_fail(req, "connection closed");
    free(data);
    return false;
  }

  if (!wr) {
    free(data);
    return false;
  }

  wr->request = req;
  wr->conn = conn;
  wr->action = action;
  
  if (req) server_request_retain(req);
  if (req) req->network_encoded_length += len;
  if (req && (action == SERVER_WRITE_KEEP_ALIVE || action == SERVER_WRITE_CLOSE_CLIENT)) req->response_finishing = true;

  rc = ant_conn_write(conn, data, len, server_write_cb, wr);
  if (rc != 0) {
    if (req) server_network_fail(req, uv_strerror(rc));
    if (req) server_request_release(req);
    
    free(wr);
    ant_conn_close(conn);
    
    return false;
  }

  return true;
}

static bool server_flush_pending(server_request_t *req, server_write_action_t action) {
  char *out = NULL;
  size_t out_len = 0;

  if (!req || !req->conn || ant_conn_is_closing(req->conn)) return false;

  out = ant_http1_buffer_take(&req->pending, &out_len);
  return server_queue_write(req->conn, req, out, out_len, action);
}

static bool server_queue_final_chunk(server_request_t *req, server_write_action_t action) {
  if (!req || !req->conn || ant_conn_is_closing(req->conn)) return false;

  if (!ant_http1_write_final_chunk(&req->pending)) {
    ant_conn_close(req->conn);
    return false;
  }

  return server_flush_pending(req, action);
}

static bool server_stream_chunk_ready(server_request_t *req) {
  ant_t *js = req->server->js;
  ant_value_t stream = js_get_slot(req->response_obj, SLOT_RESPONSE_BODY_STREAM);
  rs_stream_t *state = rs_get_stream(stream);

  if (!state) return false;
  if (state->state != RS_STATE_READABLE) return true;
  return rs_ctrl_queue_len(js, rs_stream_controller(js, stream)) > 0;
}

typedef struct {
  ant_http1_buffer_t *buf;
} server_upgrade_header_ctx_t;

static void server_append_upgrade_header(const char *name, const char *value, void *ctx) {
  server_upgrade_header_ctx_t *state = (server_upgrade_header_ctx_t *)ctx;
  if (!state || !state->buf || !name || !value) return;
  if (strcasecmp(name, "content-length") == 0) return;
  if (strcasecmp(name, "transfer-encoding") == 0) return;
  ant_http1_buffer_append_header(state->buf, name, value);
}

static bool server_finish_websocket_upgrade(server_request_t *req, ant_value_t response_obj, ant_value_t websocket_obj) {
  response_data_t *resp = response_get_data(response_obj);
  const headers_data_t *headers = response_get_header_data(response_obj);
  
  ant_http1_buffer_t buf;
  server_upgrade_header_ctx_t ctx;
  
  char *out = NULL;
  size_t out_len = 0;
  const char *status_text = NULL;

  if (!req->conn || ant_conn_is_closing(req->conn) || !resp || !is_object_type(websocket_obj)) return false;

  req->response_obj = response_obj;
  req->response_started = true;
  status_text = (resp->status_text && resp->status_text[0]) ? resp->status_text : "Switching Protocols";

  ant_http1_buffer_init(&buf);
  ant_http1_buffer_append_status_line(&buf, resp->status, status_text);
  ctx.buf = &buf;
  
  headers_data_for_each(headers, server_append_upgrade_header, &ctx);
  ant_http1_buffer_append_cstr(&buf, "\r\n");
  if (buf.failed) {
    ant_http1_buffer_free(&buf);
    ant_conn_close(req->conn);
    return false;
  }

  out = ant_http1_buffer_take(&buf, &out_len);
  server_queue_write(req->conn, req, out, out_len, SERVER_WRITE_WEBSOCKET_UPGRADE);
  
  return true;
}

static void server_send_basic_response(
  ant_conn_t *conn, int status, const char *status_text, 
  const char *content_type, const uint8_t *body, size_t body_len
) {
  ant_http1_buffer_t buf;
  char *out = NULL;
  size_t out_len = 0;

  ant_http1_buffer_init(&buf);
  if (!ant_http1_write_basic_response(&buf, status, status_text, content_type, body, body_len, false)) {
    ant_http1_buffer_free(&buf);
    ant_conn_close(conn);
    return;
  }

  out = ant_http1_buffer_take(&buf, &out_len);
  server_queue_write(conn, NULL, out, out_len, SERVER_WRITE_CLOSE_CLIENT);
}

static inline void server_send_text_response(
  ant_conn_t *conn,
  int status,
  const char *status_text,
  const char *body
) {
  if (!body) body = "";
  server_send_basic_response(
    conn, status,
    status_text,
    "text/plain;charset=UTF-8",
    (const uint8_t *)body,
    strlen(body)
  );
}

static inline void server_send_internal_error(ant_conn_t *conn, const char *body) {
  server_send_text_response(
    conn, 500,
    "Internal Server Error",
    body ? body : "Internal Server Error"
  );
}

static void server_send_request_internal_error(server_request_t *req, const char *body) {
  ant_http1_buffer_t buf;
  char *out = NULL;
  size_t out_len = 0;
  
  const char *text = body ? body : "Internal Server Error";
  if (!req || !req->conn || ant_conn_is_closing(req->conn) || req->response_finishing) return;

  server_network_response(req, 500, "Internal Server Error", "text/plain;charset=UTF-8", NULL);
  ant_inspector_network_append_response_body(req->network_request_id, (const uint8_t *)text, strlen(text));
  ant_http1_buffer_init(&buf);
  
  if (!ant_http1_write_basic_response(
    &buf, 500,
    "Internal Server Error",
    "text/plain;charset=UTF-8",
    (const uint8_t *)text, strlen(text), false
  )) {
    ant_http1_buffer_free(&buf);
    server_network_fail(req, "failed to write internal error response");
    ant_conn_close(req->conn);
    return;
  }

  out = ant_http1_buffer_take(&buf, &out_len);
  server_queue_write(req->conn, req, out, out_len, SERVER_WRITE_CLOSE_CLIENT);
}

static void server_finish_with_response(server_request_t *req, ant_value_t response_obj) {
  response_data_t *resp = response_get_data(response_obj);
  const headers_data_t *headers = response_get_header_data(response_obj);
  ant_value_t websocket_obj = response_get_websocket(response_obj);
  
  ant_value_t stream = js_get_slot(response_obj, SLOT_RESPONSE_BODY_STREAM);
  bool body_is_stream = resp && resp->body_is_stream && rs_is_stream(stream);
  bool head_only = false;
  
  ant_http_header_t *network_headers = NULL;
  const char *status_text = NULL;
  ant_http1_buffer_t buf;
  
  char *out = NULL;
  size_t out_len = 0;

  if (!req->conn || ant_conn_is_closing(req->conn) || req->response_finishing) return;
  if (!resp) {
    fprintf(stderr, "fetch handler must return a Response\n");
    server_send_request_internal_error(req, NULL);
    return;
  }

  if (is_object_type(websocket_obj)) {
    server_network_response(req, resp->status, "Switching Protocols", "", NULL);
    server_finish_websocket_upgrade(req, response_obj, websocket_obj);
    return;
  }

  req->response_obj = response_obj;
  req->response_started = true;
  if (req->server && req->server->stopping) req->keep_alive = false;
  
  head_only = strcasecmp(request_get_data(req->request_obj)->method, "HEAD") == 0;
  status_text = (resp->status_text && resp->status_text[0]) ? resp->status_text : ant_http1_default_status_text(resp->status);
  
  if (req->network_request_id != 0) {
    if (
      !server_capture_response_headers(
      headers, body_is_stream && !head_only,
      resp->body_size, req->keep_alive, &network_headers)
    ) {
      server_network_fail(req, "out of memory while serializing response headers");
      ant_conn_close(req->conn);
      return;
    }
    
    server_network_response(req, resp->status, status_text, resp->body_type, network_headers);
    ant_http_headers_free(network_headers);
  }
  
  if (
    req->network_request_id != 0 &&
    !body_is_stream && !head_only &&
    resp->body_data && resp->body_size > 0
  ) ant_inspector_network_append_response_body(req->network_request_id, resp->body_data, resp->body_size);

  ant_http1_buffer_init(&buf);
  if (!ant_http1_write_response_head(&buf, resp->status, status_text, headers, body_is_stream, resp->body_size, req->keep_alive)) {
    ant_http1_buffer_free(&buf);
    ant_conn_close(req->conn);
    return;
  }
  
  if (!body_is_stream && !head_only && resp->body_size > 0) 
    ant_http1_buffer_append(&buf, resp->body_data, resp->body_size);
  
  if (buf.failed) {
    ant_http1_buffer_free(&buf);
    ant_conn_close(req->conn);
    return;
  }

  ant_conn_set_timeout_ms(req->conn, req->server->idle_timeout_ms);

  if (body_is_stream && !head_only && server_request_ensure_reader(req) && server_stream_chunk_ready(req)) {
    req->pending = buf;
    server_start_stream_read(req);
    return;
  }

  out = ant_http1_buffer_take(&buf, &out_len);
  if (body_is_stream && head_only) server_cancel_response_body(
    req, "The response body was canceled for a HEAD request"
  );
  
  server_queue_write(
    req->conn,
    req, out, out_len,
    body_is_stream && !head_only
      ? SERVER_WRITE_STREAM_READ
      : (req->keep_alive ? SERVER_WRITE_KEEP_ALIVE : SERVER_WRITE_CLOSE_CLIENT)
  );
}

static ant_value_t server_on_response_reject(ant_params_t) {
  server_request_t *req = server_current_request(js, call_func);
  ant_value_t reason = (nargs > 0) ? args[0] : Ant_Value_Undefined;

  if (!req) return Ant_Value_Undefined;
  req->response_promise = Ant_Value_Undefined;

  print_error_value(js, reason, Ant_Value_Undefined, NULL);
  server_send_request_internal_error(req, NULL);

  server_request_release(req);
  return Ant_Value_Undefined;
}

static ant_value_t server_on_response_fulfill(ant_params_t) {
  server_request_t *req = server_current_request(js, call_func);
  ant_value_t value = (nargs > 0) ? args[0] : Ant_Value_Undefined;

  if (!req) return Ant_Value_Undefined;
  req->response_promise = Ant_Value_Undefined;

  if (!response_get_data(value)) {
    fprintf(stderr, "fetch handler must return a Response\n");
    server_send_request_internal_error(req, NULL);
  } else if (req->conn && !ant_conn_is_closing(req->conn)) server_finish_with_response(req, value);

  server_request_release(req);
  return Ant_Value_Undefined;
}

static void server_handle_fetch_result(server_request_t *req, ant_value_t result) {
  ant_t *js = req->server->js;

  if (is_err(result)) {
    ant_value_t reason = Ant_Error_ConsumeMarker(js, result);
    print_error_value(js, reason, Ant_Value_Undefined, NULL);
    server_send_request_internal_error(req, NULL);
    return;
  }

  result = js_promise_adopt_thenable(js, result);
  if (vtype(result) == kTypePromise) {
    ant_value_t fulfill = server_mkreqfun(js, server_on_response_fulfill, req);
    ant_value_t reject = server_mkreqfun(js, server_on_response_reject, req);

    req->response_promise = result;
    server_request_retain(req);
    Ant_Promise_Observe(js, result, fulfill, reject);

    return;
  }

  if (!response_get_data(result)) {
    fprintf(stderr, "fetch handler must return a Response\n");
    server_send_request_internal_error(req, NULL);
    return;
  }

  server_finish_with_response(req, result);
}

static ant_value_t server_stream_read_reject(ant_params_t) {
  server_request_t *req = server_current_request(js, call_func);
  if (!req) return Ant_Value_Undefined;
  
  req->response_read_promise = Ant_Value_Undefined;
  server_queue_final_chunk(req, SERVER_WRITE_CLOSE_CLIENT);
  server_request_release(req);
  
  return Ant_Value_Undefined;
}

static ant_value_t server_stream_read_fulfill(ant_params_t) {
  server_request_t *req = server_current_request(js, call_func);
  ant_value_t result = (nargs > 0) ? args[0] : Ant_Value_Undefined;
  
  ant_value_t done = 0;
  ant_value_t value = 0;
  
  const uint8_t *chunk = NULL;
  size_t chunk_len = 0;
  
  if (!req) return Ant_Value_Undefined;
  req->response_read_promise = Ant_Value_Undefined;

  if (!req->conn || ant_conn_is_closing(req->conn)) {
    server_request_release(req);
    return Ant_Value_Undefined;
  }

  done = js_get(js, result, "done");
  if (done == Ant_Value_True) {
    ant_conn_set_timeout_ms(req->conn, req->server->idle_timeout_ms);
    server_queue_final_chunk(
      req, req->keep_alive 
        ? SERVER_WRITE_KEEP_ALIVE 
        : SERVER_WRITE_CLOSE_CLIENT
    );
    
    server_request_release(req);
    return Ant_Value_Undefined;
  }

  value = js_get(js, result, "value");
  if (!server_response_chunk(req, value, &chunk, &chunk_len)) {
    fprintf(stderr, "Response body stream chunk must be a string, Blob, ArrayBuffer, DataView, or TypedArray\n");
    server_cancel_response_body(req, "Invalid response body chunk");
    server_queue_final_chunk(req, SERVER_WRITE_CLOSE_CLIENT);
    server_request_release(req);
    return Ant_Value_Undefined;
  }
  
  ant_inspector_network_append_response_body(req->network_request_id, chunk, chunk_len);
  if (!ant_http1_write_chunk(&req->pending, chunk, chunk_len)) {
    ant_conn_close(req->conn);
    server_request_release(req);
    return Ant_Value_Undefined;
  }

  ant_conn_set_timeout_ms(req->conn, req->server->idle_timeout_ms);
  if (req->pending.len == 0 || (req->pending.len < SERVER_STREAM_COALESCE_MAX && server_stream_chunk_ready(req))) server_start_stream_read(req);
  else server_flush_pending(req, SERVER_WRITE_STREAM_READ);

  server_request_release(req);
  return Ant_Value_Undefined;
}

static void server_start_stream_read(server_request_t *req) {
  ant_t *js = req->server->js;
  
  ant_value_t next_p = 0;
  ant_value_t fulfill = 0;
  ant_value_t reject = 0;

  if (!req->conn || ant_conn_is_closing(req->conn)) return;
  if (!is_object_type(req->response_reader)) return;

  next_p = rs_default_reader_read(js, req->response_reader);
  req->response_read_promise = next_p;
  fulfill = server_mkreqfun(js, server_stream_read_fulfill, req);
  reject = server_mkreqfun(js, server_stream_read_reject, req);

  server_request_retain(req);
  Ant_Promise_Observe(js, next_p, fulfill, reject);
}

static bool server_request_ensure_reader(server_request_t *req) {
  ant_t *js;

  if (!req || !is_object_type(req->response_obj)) return false;
  if (vtype(req->response_reader) != kTypeUndefined) return true;

  js = req->server->js;
  req->response_reader = rs_reader_create(js, js_get_slot(req->response_obj, SLOT_RESPONSE_BODY_STREAM), Ant_Value_Undefined);

  if (is_err(req->response_reader)) {
    js_take_thrown(js, req->response_reader);
    req->response_reader = Ant_Value_Undefined;
    return false;
  }

  return true;
}

static void server_request_complete(server_conn_state_t *cs, server_request_t *req) {
  ant_conn_t *conn = cs->conn;

  ant_conn_consume(conn, req->consumed_len);
  ant_http1_conn_parser_reset(&cs->parser);
  cs->active_req = NULL;

  ant_conn_set_timeout_ms(conn, cs->server->idle_timeout_ms);
  ant_conn_resume_read(conn);
  server_request_release(req);

  if (ant_conn_buffer_len(conn) > 0) server_schedule_drain(cs);
}

static void server_body_fail(server_request_t *req, const char *message) {
  ant_t *js = NULL;
  ant_value_t reason = 0;

  if (!req || !req->body_pending) return;
  req->body_pending = false;

  js = req->server->js;
  ant_http1_buffer_free(&req->body_buf);

  if (rs_is_stream(req->body_stream)) {
    reason = make_dom_exception(js, message, "AbortError");
    readable_stream_error(js, req->body_stream, reason);
  } else if (vtype(req->body_waiter) == kTypePromise) {
    reason = make_dom_exception(js, message, "AbortError");
    js_reject_promise(js, req->body_waiter, reason);
    req->body_waiter = Ant_Value_Undefined;
  } else request_fail_server_body(req->request_obj);
}

static void server_body_discard(server_request_t *req, const char *message) {
  ant_t *js = req->server->js;

  req->body_discard = true;
  ant_http1_buffer_free(&req->body_buf);

  if (rs_is_stream(req->body_stream))
    readable_stream_error(js, req->body_stream, make_dom_exception(js, message, "AbortError"));
  else request_fail_server_body(req->request_obj);
}

static void server_body_enqueue(server_request_t *req, const char *data, size_t len) {
  ant_t *js = req->server->js;
  ant_value_t controller = rs_stream_controller(js, req->body_stream);
  ant_value_t chunk = 0;
  ant_value_t step = 0;

  if (!rs_default_controller_can_close_or_enqueue(rs_get_controller(controller), rs_get_stream(req->body_stream))) return;

  chunk = server_make_chunk(js, data, len);
  if (is_err(chunk)) {
    readable_stream_error(js, req->body_stream, Ant_Error_ConsumeMarker(js, chunk));
    return;
  }

  step = rs_controller_enqueue(js, controller, chunk);
  if (is_err(step)) js_take_thrown(js, step);
}

static bool server_body_deliver(server_request_t *req, const char *data, size_t len) {
  if (!rs_is_stream(req->body_stream)) return ant_http1_buffer_append(&req->body_buf, data, len);
  server_body_enqueue(req, data, len);
  return true;
}

static bool server_body_backpressure(server_request_t *req) {
  ant_t *js = req->server->js;
  rs_stream_t *stream = rs_get_stream(req->body_stream);
  rs_controller_t *controller = NULL;

  if (!stream || stream->state != RS_STATE_READABLE) return false;
  controller = rs_get_controller(rs_stream_controller(js, req->body_stream));
  return controller && controller->queue_total_size >= controller->strategy_hwm;
}

static void server_body_finish(server_conn_state_t *cs, server_request_t *req) {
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
  if (cs->server->stopping) {
    ant_conn_close(cs->conn);
    return;
  }

  server_request_complete(cs, req);
}

static void server_body_reject(server_conn_state_t *cs, server_request_t *req) {
  ant_conn_t *conn = cs->conn;
  bool overflow = cs->parser.ctx.body_overflow;

  server_body_fail(req, overflow ? "Request body too large" : "Invalid request body");
  if (req->response_started || req->response_finishing) {
    ant_conn_close(conn);
    return;
  }

  req->response_finishing = true;
  if (overflow) server_send_text_response(conn, 413, "Content Too Large", "Content Too Large");
  else server_send_text_response(conn, 400, "Bad Request", "Bad Request");
}

static void server_feed_body(server_conn_state_t *cs) {
  server_request_t *req = cs->active_req;
  ant_conn_t *conn = cs->conn;
  ant_http1_parse_result_t result = ANT_HTTP1_PARSE_INCOMPLETE;

  const char *body = NULL;
  size_t body_len = 0;
  size_t consumed = 0;
  size_t len = ant_conn_buffer_len(conn);

  if (len == 0) return;
  result = ant_http1_conn_parser_stream(&cs->parser, ant_conn_buffer(conn), len, &body, &body_len, &consumed);

  if (result == ANT_HTTP1_PARSE_ERROR) {
    server_body_reject(cs, req);
    return;
  }

  if (body_len > 0 && !req->body_discard && !server_body_deliver(req, body, body_len)) {
    ant_conn_close(conn);
    return;
  }

  ant_conn_consume(conn, consumed);
  if (result == ANT_HTTP1_PARSE_OK) {
    server_body_finish(cs, req);
    return;
  }

  if (!req->body_discard && server_body_backpressure(req)) ant_conn_pause_read(conn);
}

static void server_response_done(server_conn_state_t *cs, server_request_t *req) {
  bool reading = rs_is_stream(req->body_stream)
    ? rs_stream_unusable(req->body_stream)
    : vtype(req->body_waiter) == kTypePromise;

  req->response_done = true;
  if (!reading && !req->body_discard)
    server_body_discard(req, "The request body was not read before the response completed");

  ant_conn_resume_read(cs->conn);
  server_feed_body(cs);
}

static ant_value_t server_body_pull(ant_params_t) {
  server_request_t *req = server_current_request(js, call_func);
  if (req && req->body_pending && req->conn) ant_conn_resume_read(req->conn);
  return Ant_Value_Undefined;
}

static ant_value_t server_body_cancel(ant_params_t) {
  server_request_t *req = server_current_request(js, call_func);
  if (!req || !req->body_pending) return Ant_Value_Undefined;

  req->body_discard = true;
  if (req->conn) ant_conn_resume_read(req->conn);
  return Ant_Value_Undefined;
}

static ant_value_t server_body_open_stream(ant_t *js, void *ctx) {
  server_request_t *req = (server_request_t *)ctx;
  ant_value_t stream = 0;

  req->body_pull = js_heavy_mkfun_native(js, server_body_pull, req, SERVER_REQUEST_NATIVE_TAG);
  req->body_cancel = js_heavy_mkfun_native(js, server_body_cancel, req, SERVER_REQUEST_NATIVE_TAG);
  stream = rs_create_stream(js, req->body_pull, req->body_cancel, 1.0);
  if (is_err(stream)) return stream;

  req->body_stream = stream;
  if (req->body_buf.len > 0) server_body_enqueue(req, req->body_buf.data, req->body_buf.len);
  ant_http1_buffer_free(&req->body_buf);

  return stream;
}

static void server_body_consume(ant_t *js, void *ctx, ant_value_t promise, int mode) {
  server_request_t *req = (server_request_t *)ctx;
  req->body_waiter = promise;
  req->body_waiter_mode = mode;
}

static const request_body_source_t server_body_source = {
  .open_stream = server_body_open_stream,
  .consume = server_body_consume,
};

static constexpr size_t SERVER_BODY_RESERVE_MAX = 8u * 1024u * 1024u;

static void server_request_begin_body(server_request_t *req, uint8_t *initial, size_t initial_len, size_t content_length) {
  size_t reserve = content_length < SERVER_BODY_RESERVE_MAX ? content_length : SERVER_BODY_RESERVE_MAX;
  char *data = (char *)initial;

  if (reserve > initial_len) {
    char *grown = realloc(data, reserve);
    if (grown) data = grown;
    else reserve = initial_len;
  } else reserve = initial_len;

  req->body_buf = (ant_http1_buffer_t){ .data = data, .len = initial_len, .cap = reserve };
  req->body_pending = true;
}

static void server_send_continue(server_request_t *req) {
  static const char head[] = "HTTP/1.1 100 Continue\r\n\r\n";
  char *out = malloc(sizeof(head) - 1);

  if (!out) return;
  memcpy(out, head, sizeof(head) - 1);
  server_queue_write(req->conn, req, out, sizeof(head) - 1, SERVER_WRITE_NONE);
}

static void server_write_cb(ant_conn_t *conn, int status, void *user_data) {
  server_write_req_t *wr = (server_write_req_t *)user_data;
  server_request_t *req = wr->request;
  server_conn_state_t *cs = conn ? (server_conn_state_t *)ant_conn_get_user_data(conn) : NULL;

  if (status < 0 && conn && !ant_conn_is_closing(conn)) ant_conn_close(conn);
  if (status < 0 && req) server_network_fail(req, uv_strerror(status));

  if (status == 0 && conn && !ant_conn_is_closing(conn)) {
  switch (wr->action) {
  case SERVER_WRITE_STREAM_READ:
    if (!server_request_ensure_reader(req)) {
      ant_conn_close(conn);
      break;
    }
    server_start_stream_read(req);
    break;

  case SERVER_WRITE_KEEP_ALIVE:
    if (req) server_network_finish(req);
    
    if (cs && (cs->server->stopping || cs->peer_ended)) {
      ant_conn_close(conn);
      break;
    }
    
    if (cs && req) {
      if (req->body_pending) server_response_done(cs, req);
      else server_request_complete(cs, req);
    }
    break;

  case SERVER_WRITE_WEBSOCKET_UPGRADE:
    if (req) server_network_finish(req);
    
    if (cs && req) {
      ant_value_t websocket_obj = response_get_websocket(req->response_obj);
      ant_conn_consume(conn, req->consumed_len);
      ant_http1_conn_parser_free(&cs->parser);
      
      cs->websocket_obj = websocket_obj;
      cs->active_req = NULL;
      
      ant_conn_set_timeout_ms(conn, cs->server->websocket_idle_timeout_ms);
      ant_websocket_server_open(req->server->js, websocket_obj);
      server_request_release(req);
      ant_conn_resume_read(conn);
      
      if (ant_conn_buffer_len(conn) > 0)
        ant_websocket_server_on_read(req->server->js, websocket_obj, conn);
    }
    break;
    
  case SERVER_WRITE_CLOSE_CLIENT:
    if (req) server_network_finish(req);
    ant_conn_close(conn);
    break;
    
  default: break;
  }}

  if (req) server_request_release(req);
  free(wr);
}

static ant_value_t server_request_ip(ant_params_t) {
  server_runtime_t *server = server_current_runtime(js, call_func);
  server_request_t *req = NULL;
  ant_value_t out = 0;

  if (!server || nargs < 1) return Ant_Value_Null;
  req = server_find_request(server, args[0]);
  if (!req || !req->conn || !ant_conn_has_remote_addr(req->conn)) return Ant_Value_Null;

  out = Ant_Object_CreateBare(js);
  js_set(js, out, "address", js_mkstr(js, ant_conn_remote_addr(req->conn), strlen(ant_conn_remote_addr(req->conn))));
  js_set(js, out, "port", Ant_Value_FromNumber(ant_conn_remote_port(req->conn)));
  return out;
}

static ant_value_t server_timeout(ant_params_t) {
  server_runtime_t *server = server_current_runtime(js, call_func);
  server_request_t *req = NULL;
  int timeout = 0;

  if (!server || nargs < 2) return Ant_Value_Undefined;
  req = server_find_request(server, args[0]);
  if (!req || !req->conn) return Ant_Value_Undefined;

  timeout = (int)Ant_Value_AsNumberUnchecked(args[1]);
  ant_conn_set_timeout_ms(req->conn, (uint64_t)timeout * 1000ULL);
  
  return Ant_Value_Undefined;
}

static ant_value_t server_stop(ant_params_t) {
  server_runtime_t *server = server_current_runtime(js, call_func);
  stop_waiter_t *waiter = NULL;
  ant_value_t promise = js_mkpromise(js);
  bool force = (nargs > 0 && js_truthy(js, args[0]));

  if (!server) {
    js_resolve_promise(js, promise, Ant_Value_Undefined);
    return promise;
  }

  waiter = calloc(1, sizeof(*waiter));
  if (!waiter) {
    js_reject_promise(js, promise, Ant_Error_CreateOutOfMemory(js));
    return promise;
  }

  waiter->promise = promise;
  waiter->next = server->stop_waiters;
  server->stop_waiters = waiter;
  server_begin_stop(server, force);
  return promise;
}

static ant_value_t server_reload(ant_params_t) {
  server_runtime_t *server = server_current_runtime(js, call_func);
  ant_value_t fetch = 0;

  if (!server || server->stopping) return js_mkerr(js, "server is not running");
  if (nargs < 1 || !is_object_type(args[0]))
    return js_mkerr_typed(js, JS_ERR_TYPE, "server reload options must be an object");

  fetch = js_get(js, args[0], "fetch");
  if (!is_callable(fetch))
    return js_mkerr_typed(js, JS_ERR_TYPE, "server reload fetch must be a function");

  server->export_obj = args[0];
  server->fetch_fn = fetch;
  
  return Ant_Value_Undefined;
}

static void server_process_client_request(
  ant_conn_t *conn, ant_http1_parsed_request_t *parsed,
  size_t consumed_len, bool streaming, bool expect_continue
) {
  server_conn_state_t *cs = (server_conn_state_t *)ant_conn_get_user_data(conn);
  server_runtime_t *server = cs ? cs->server : NULL;
  server_request_t *req = NULL;
  
  ant_t *js = NULL;
  ant_value_t headers = 0;
  ant_value_t request_obj = 0;
  ant_value_t result = 0;
  
  ant_http_header_t *raw_headers = NULL;
  uint8_t *body = NULL;
  size_t body_len = 0;
  size_t content_length = 0;
  bool keep_alive = false;
  bool capture_network = false;

  if (!server || !cs) {
    ant_http1_free_parsed_request(parsed);
    ant_conn_close(conn);
    return;
  }

  js = server->js;
  req = &cs->request;
  keep_alive = parsed->keep_alive;
  capture_network = ant_inspector_network_active();
  
  raw_headers = capture_network
    ? server_copy_raw_headers(parsed->headers)
    : NULL;
  
  if (capture_network && parsed->headers && !raw_headers) {
    ant_http1_free_parsed_request(parsed);
    server_send_internal_error(conn, NULL);
    return;
  }

  headers = server_headers_from_parsed(js, parsed);
  
  if (is_err(headers)) {
    js_take_thrown(js, headers);
    ant_http_headers_free(raw_headers);
    ant_http1_free_parsed_request(parsed);
    server_send_internal_error(conn, NULL);
    return;
  }

  body = parsed->body;
  body_len = parsed->body_len;
  content_length = parsed->content_length;
  parsed->body = NULL;
  parsed->body_len = 0;

  request_obj = request_create_server(js, &(request_server_init_t){
    .method = parsed->method,
    .target = parsed->target,
    .host = parsed->host,
    .server_hostname = server->hostname,
    .content_type = parsed->content_type,
    .headers = headers,
    .body = streaming ? NULL : body,
    .body_len = streaming ? 0 : body_len,
    .body_source = streaming ? &server_body_source : NULL,
    .body_source_ctx = req,
    .server_port = server->port,
    .absolute_target = parsed->absolute_target,
    .canonical_host = parsed->canonical_host,
  });
  
  ant_http1_free_parsed_request(parsed);

  if (is_err(request_obj)) {
    js_take_thrown(js, request_obj);
    ant_http_headers_free(raw_headers);
    if (streaming) free(body);
    server_send_internal_error(conn, NULL);
    return;
  }

  server_request_reset(req);
  req->server = server;
  req->conn_state = cs;
  req->conn = conn;
  req->raw_headers = raw_headers;
  req->request_obj = request_obj;
  req->consumed_len = consumed_len;
  req->keep_alive = keep_alive;
  req->refs = 1;
  req->next = server->requests;
  server->requests = req;
  cs->active_req = req;
  
  if (streaming) {
    server_request_begin_body(req, body, body_len, content_length);
    if (expect_continue) server_send_continue(req);
  }

  server_network_start(req);
  ant_conn_set_timeout_ms(conn, server->request_timeout_ms);

  result = server_call_fetch(server, request_obj);
  server_handle_fetch_result(req, result);
}

static bool server_expects_continue(const ant_http1_parsed_request_t *parsed) {
  if (parsed->http_major != 1 || parsed->http_minor < 1) return false;
  for (const ant_http_header_t *hdr = parsed->headers; hdr; hdr = hdr->next)
    if (strcasecmp(hdr->name, "expect") == 0) return strcasecmp(hdr->value, "100-continue") == 0;
  return false;
}

static void server_on_read(ant_conn_t *conn, ssize_t nread, void *user_data) {
  server_conn_state_t *cs = (server_conn_state_t *)ant_conn_get_user_data(conn);
  ant_http1_parsed_request_t parsed = {0};
  
  ant_http1_parse_result_t parse_result = ANT_HTTP1_PARSE_INCOMPLETE;
  size_t consumed = 0;

  if (!conn || !cs) return;
  if (is_object_type(cs->websocket_obj)) {
    ant_websocket_server_on_read(cs->server->js, cs->websocket_obj, conn);
    return;
  }
  
  if (cs->active_req) {
    if (cs->active_req->body_pending) server_feed_body(cs);
    else if (ant_conn_buffer_len(conn) - cs->active_req->consumed_len >= SERVER_PIPELINE_BUFFER_MAX) ant_conn_pause_read(conn);
    return;
  }

  if (ant_conn_buffer_len(conn) == 0) return;

  uint64_t now = uv_now(cs->server->loop);
  if (!cs->request_started) {
    cs->request_started = true;
    cs->request_start_ms = now;
  }
  
  uint64_t limit = cs->server->request_timeout_ms;
  uint64_t elapsed = now - cs->request_start_ms;
  
  ant_conn_set_timeout_ms(conn, limit == 0 ? 0 : elapsed >= limit ? 1 : limit - elapsed);
  parse_result = ant_http1_conn_parser_execute(
    &cs->parser,
    ant_conn_buffer(conn),
    ant_conn_buffer_len(conn),
    &parsed, &consumed
  );
  
  if (parse_result == ANT_HTTP1_PARSE_ERROR) {
    ant_http1_free_parsed_request(&parsed);
    if (cs->parser.ctx.header_overflow)
      server_send_text_response(conn, 431, "Request Header Fields Too Large", "Request Header Fields Too Large");
    else if (cs->parser.ctx.body_overflow)
      server_send_text_response(conn, 413, "Content Too Large", "Content Too Large");
    else server_send_text_response(conn, 400, "Bad Request", "Bad Request");
    return;
  }

  if (parse_result != ANT_HTTP1_PARSE_OK) {
    if (!cs->parser.ctx.headers_complete) return;
    if (!ant_http1_conn_parser_begin_stream(&cs->parser, &parsed)) {
      ant_http1_free_parsed_request(&parsed);
      server_send_text_response(conn, 400, "Bad Request", "Bad Request");
      return;
    }

    ant_conn_consume(conn, ant_conn_buffer_len(conn));
    cs->request_started = false;
    server_process_client_request(conn, &parsed, 0, true, server_expects_continue(&parsed));
    return;
  }

  cs->request_started = false;
  server_process_client_request(conn, &parsed, consumed, false, false);
}

static void server_on_end(ant_conn_t *conn, void *user_data) {
  server_conn_state_t *cs = conn ? (server_conn_state_t *)ant_conn_get_user_data(conn) : NULL;
  if (cs && cs->active_req && cs->active_req->response_finishing && !cs->active_req->body_pending) {
    cs->peer_ended = true;
    return;
  }

  if (conn) ant_conn_close(conn);
}

static void server_on_conn_close(ant_conn_t *conn, void *user_data) {
  server_runtime_t *server = (server_runtime_t *)user_data;
  server_conn_state_t *cs = (server_conn_state_t *)ant_conn_get_user_data(conn);

  if (cs) {
    ant_conn_set_user_data(conn, NULL);
    cs->conn = NULL;
    if (is_object_type(cs->websocket_obj)) {
      ant_websocket_server_on_close(server ? server->js : NULL, cs->websocket_obj);
      cs->websocket_obj = Ant_Value_Undefined;
    } else ant_http1_conn_parser_free(&cs->parser);
    
    if (!uv_is_closing((uv_handle_t *)&cs->drain_timer))
      uv_close((uv_handle_t *)&cs->drain_timer, server_on_drain_timer_close);
    
    if (cs->active_req) {
      server_abort_request(cs->active_req, "Client disconnected");
      server_body_fail(cs->active_req, "Client disconnected");
      server_cancel_response_body(cs->active_req, "Client disconnected");
      
      cs->active_req->conn = NULL;
      cs->active_req = NULL;
      
      if (server && server->js->destroying) cs->request.refs = 1;
      server_request_release(&cs->request);
      cs = NULL;
    }
    
    if (cs) server_conn_state_maybe_free(cs);
  }

  server_maybe_finish_stop(server);
}

static void server_on_listener_close(ant_listener_t *listener, void *user_data) {
  server_maybe_finish_stop((server_runtime_t *)user_data);
}

static char *server_make_url(const server_runtime_t *server) {
  const char *hostname = NULL;
  
  size_t hostname_len = 0;
  bool bracket_host = false;
  
  size_t cap = 0;
  char *url = NULL;
  int written = 0;

  if (!server || server->unix_path) return NULL;
  hostname = server->hostname ? server->hostname : "0.0.0.0";
  hostname_len = strlen(hostname);
  bracket_host = strchr(hostname, ':') != NULL && hostname[0] != '[';
  cap = sizeof("http://") - 1 + hostname_len + (bracket_host ? 2 : 0) + 1 + 16 + 1;

  url = malloc(cap);
  if (!url) return NULL;

  if (bracket_host) written = snprintf(url, cap, "http://[%s]:%d", hostname, server->port);
  else written = snprintf(url, cap, "http://%s:%d", hostname, server->port);

  if (written < 0 || (size_t)written >= cap) {
    free(url);
    return NULL;
  }

  return url;
}

static void server_on_accept(ant_listener_t *listener, ant_conn_t *conn, void *user_data) {
  server_runtime_t *server = (server_runtime_t *)user_data;
  server_conn_state_t *cs = NULL;

  (void)listener;
  if (!conn || !server) return;

  cs = calloc(1, sizeof(*cs));
  if (!cs) {
    ant_conn_close(conn);
    return;
  }

  cs->server = server;
  cs->conn = conn;
  cs->websocket_obj = Ant_Value_Undefined;
  cs->drain_timer_closed = true;
  cs->request.server = server;
  cs->request.conn_state = cs;
  server_request_reset(&cs->request);
  
  if (uv_timer_init(server->loop, &cs->drain_timer) != 0) {
    free(cs);
    ant_conn_close(conn);
    return;
  }
  
  cs->drain_timer.data = cs;
  cs->drain_timer_closed = false;
  ant_http1_conn_parser_init(&cs->parser);
  cs->parser.ctx.body_limit = server->max_request_body_size;
  ant_conn_set_user_data(conn, cs);
  ant_conn_set_no_delay(conn, true);
}

static bool server_export_has_fetch_handler(ant_t *js, ant_value_t default_export, bool *looks_like_config) {
  ant_value_t fetch = 0;
  
  if (looks_like_config) *looks_like_config = false;
  if (!is_object_type(default_export)) return false;

  fetch = js_get(js, default_export, "fetch");
  if (is_callable(fetch)) return true;

  if (looks_like_config) {
    ant_value_t port = js_get(js, default_export, "port");
    ant_value_t hostname = js_get(js, default_export, "hostname");
    ant_value_t idle_timeout = js_get(js, default_export, "idleTimeout");
    ant_value_t request_timeout = js_get(js, default_export, "requestTimeout");
    ant_value_t websocket = js_get(js, default_export, "websocket");
    ant_value_t unix_path = js_get(js, default_export, "unix");
    ant_value_t fd = js_get(js, default_export, "fd");
    ant_value_t tls = js_get(js, default_export, "tls");

    *looks_like_config =
      vtype(fetch)           != kTypeUndefined ||
      vtype(port)            != kTypeUndefined ||
      vtype(hostname)        != kTypeUndefined ||
      vtype(idle_timeout)    != kTypeUndefined ||
      vtype(request_timeout) != kTypeUndefined ||
      vtype(websocket)       != kTypeUndefined ||
      vtype(unix_path)       != kTypeUndefined ||
      vtype(fd)              != kTypeUndefined ||
      vtype(tls)             != kTypeUndefined;
  }

  return false;
}

static bool server_running_current(ant_t *js) {
  uint32_t generation = ant_watch_generation(js);
  for (server_runtime_t *server = js->server_runtimes; server; server = server->next)
    if (server->generation == generation) return true;
  return false;
}

static server_runtime_t *server_find_reloadable(ant_t *js, const server_runtime_t *next) {
  for (server_runtime_t *server = js->server_runtimes; server; server = server->next) {
    if (server->stopping || server->generation >= next->generation) continue;
    if (next->fd >= 0 || server->fd >= 0) {
      if (server->fd == next->fd) return server;
    } else if (next->unix_path) {
      if (server->unix_path && strcmp(server->unix_path, next->unix_path) == 0) return server;
    } else if (!server->unix_path && next->port != 0 && server->port == next->port && strcmp(server->hostname, next->hostname) == 0) return server;
  }
  return NULL;
}

static ant_value_t server_reload_in_place(server_runtime_t *server, server_runtime_t *next) {
  server->export_obj = next->export_obj;
  server->fetch_fn = next->fetch_fn;
  server->generation = next->generation;
  server->request_timeout_ms = next->request_timeout_ms;
  server->websocket_idle_timeout_ms = next->websocket_idle_timeout_ms;
  server->websocket_max_payload_len = next->websocket_max_payload_len;
  server->websocket_per_message_deflate = next->websocket_per_message_deflate;
  server->max_request_body_size = next->max_request_body_size;

  free(next->unix_path);
  free(next->hostname);
  free(next);
  
  return server->server_ctx;
}

int server_maybe_start_from_export(ant_t *js, ant_value_t default_export) {
  bool looks_like_server = false;
  
  ant_value_t server_result = 0;
  const char *error = NULL;

  if (server_running_current(js)) return EXIT_SUCCESS;
  if (!server_export_has_fetch_handler(js, default_export, &looks_like_server)) {
    if (!looks_like_server) return EXIT_SUCCESS;
    error = "Module does not export a fetch handler";
    goto fail;
  }

  server_result = server_start_from_export(js, default_export);
  if (is_err(server_result)) {
    print_error_value(js, server_result, Ant_Value_Undefined, NULL);
    return EXIT_FAILURE;
  }

  return EXIT_SUCCESS;

fail:
  ant_output_stream_t *out = ant_output_stream(stderr);
  ant_output_stream_begin(out);
  ant_output_stream_append_cstr(out, error);
  ant_output_stream_putc(out, '\n');
  ant_output_stream_flush(out);
  return EXIT_FAILURE;
}

ant_value_t server_start_from_export(ant_t *js, ant_value_t default_export) {
  server_runtime_t *server = NULL;
  
  ant_value_t port_v = 0;
  ant_value_t hostname_v = 0;
  ant_value_t idle_timeout_v = 0;
  ant_value_t request_timeout_v = 0;
  ant_value_t max_body_v = 0;
  ant_value_t websocket_v = 0;
  ant_value_t unix_v = 0;
  ant_value_t fd_v = 0;
  ant_value_t tls_v = 0;
  
  ant_listener_callbacks_t callbacks = {0};
  int rc = 0;

  if (!is_object_type(default_export)) return js_mkerr_typed(js, JS_ERR_TYPE, "Module does not export a fetch handler");

  server = malloc(sizeof(*server));
  if (!server) return Ant_Error_CreateOutOfMemory(js);

  *server = (server_runtime_t){
    .js = js,
    .export_obj = default_export,
    .fetch_fn = js_get(js, default_export, "fetch"),
    .hostname = strdup("0.0.0.0"),
    .unix_path = NULL,
    .fd = -1,
    .port = 3000,
    .request_timeout_ms = 30000,
    .idle_timeout_ms = 30000,
    .websocket_idle_timeout_ms = 120000,
    .websocket_max_payload_len = 16u * 1024u * 1024u,
    .max_request_body_size = 128u * 1024u * 1024u,
    .loop = js->loop,
    .generation = ant_watch_generation(js),
  };

  if (!server->hostname) {
    free(server);
    return Ant_Error_CreateOutOfMemory(js);
  }

  unix_v = js_get(js, default_export, "unix");
  tls_v = js_get(js, default_export, "tls");
  
  if (vtype(unix_v) != kTypeUndefined && vtype(unix_v) != kTypeNull) {
    if (vtype(unix_v) != kTypeString) {
      free(server->hostname);
      free(server);
      return js_mkerr_typed(js, JS_ERR_TYPE, "server unix must be a string");
    }

    server->unix_path = strdup(js_getstr(js, unix_v, NULL));
    if (!server->unix_path) {
      free(server->hostname);
      free(server);
      return Ant_Error_CreateOutOfMemory(js);
    }
  }
  
  if (vtype(tls_v) != kTypeUndefined && vtype(tls_v) != kTypeNull) {
    free(server->unix_path);
    free(server->hostname);
    free(server);
    return js_mkerr_typed(js, JS_ERR_TYPE, "tls server config is not implemented yet");
  }

  fd_v = js_get(js, default_export, "fd");
  if (vtype(fd_v) != kTypeUndefined && vtype(fd_v) != kTypeNull) {
    double fd = vtype(fd_v) == kTypeNumber ? Ant_Value_AsNumberUnchecked(fd_v) : -1;
    if (!(fd >= 0 && fd <= INT_MAX) || fd != (double)(int)fd) {
      free(server->unix_path);
      free(server->hostname);
      free(server);
      return js_mkerr_typed(js, JS_ERR_TYPE, "server fd must be a non-negative integer");
    }
    server->fd = (int)fd;
  }

  port_v = js_get(js, default_export, "port");
  hostname_v = js_get(js, default_export, "hostname");
  idle_timeout_v = js_get(js, default_export, "idleTimeout");
  request_timeout_v = js_get(js, default_export, "requestTimeout");
  max_body_v = js_get(js, default_export, "maxRequestBodySize");
  websocket_v = js_get(js, default_export, "websocket");

  if (vtype(port_v) != kTypeUndefined && vtype(port_v) != kTypeNull) {
    if (vtype(port_v) != kTypeNumber) {
      free(server->unix_path);
      free(server->hostname);
      free(server);
      return js_mkerr_typed(js, JS_ERR_TYPE, "server port must be a number");
    }
    server->port = (int)Ant_Value_AsNumberUnchecked(port_v);
    if (server->port < 0 || server->port > 65535) {
      free(server->unix_path);
      free(server->hostname);
      free(server);
      return js_mkerr_typed(js, JS_ERR_RANGE, "server port must be between 0 and 65535");
    }
  }

  if (vtype(hostname_v) != kTypeUndefined && vtype(hostname_v) != kTypeNull) {
    char *next_hostname = NULL;
    if (vtype(hostname_v) != kTypeString) {
      free(server->unix_path);
      free(server->hostname);
      free(server);
      return js_mkerr_typed(js, JS_ERR_TYPE, "server hostname must be a string");
    }
    next_hostname = strdup(js_getstr(js, hostname_v, NULL));
    if (!next_hostname) {
      free(server->unix_path);
      free(server->hostname);
      free(server);
      return Ant_Error_CreateOutOfMemory(js);
    }
    free(server->hostname);
    server->hostname = next_hostname;
  }

  if (vtype(idle_timeout_v) != kTypeUndefined && vtype(idle_timeout_v) != kTypeNull) {
    double timeout = 0;
    if (vtype(idle_timeout_v) != kTypeNumber) {
      free(server->unix_path);
      free(server->hostname);
      free(server);
      return js_mkerr_typed(js, JS_ERR_TYPE, "server idleTimeout must be a number");
    }
    timeout = Ant_Value_AsNumberUnchecked(idle_timeout_v);
    if (timeout < 0) {
      free(server->unix_path);
      free(server->hostname);
      free(server);
      return js_mkerr_typed(js, JS_ERR_RANGE, "server idleTimeout must be >= 0");
    }
    server->idle_timeout_ms = (uint64_t)(timeout * 1000.0);
  }

  if (vtype(request_timeout_v) != kTypeUndefined && vtype(request_timeout_v) != kTypeNull) {
    double timeout = 0;
    if (vtype(request_timeout_v) != kTypeNumber) {
      free(server->unix_path);
      free(server->hostname);
      free(server);
      return js_mkerr_typed(js, JS_ERR_TYPE, "server requestTimeout must be a number");
    }
    
    timeout = Ant_Value_AsNumberUnchecked(request_timeout_v);
    if (timeout < 0) {
      free(server->unix_path);
      free(server->hostname);
      free(server);
      return js_mkerr_typed(js, JS_ERR_RANGE, "server requestTimeout must be >= 0");
    }
    server->request_timeout_ms = (uint64_t)(timeout * 1000.0);
  }

  if (vtype(max_body_v) != kTypeUndefined && vtype(max_body_v) != kTypeNull) {
    double max_body = vtype(max_body_v) == kTypeNumber ? Ant_Value_AsNumberUnchecked(max_body_v) : 0;
    if (!(max_body >= 1)) {
      free(server->unix_path);
      free(server->hostname);
      free(server);
      return js_mkerr_typed(js, JS_ERR_RANGE, "server maxRequestBodySize must be a number > 0");
    }
    server->max_request_body_size = max_body >= (double)SIZE_MAX ? SIZE_MAX : (size_t)max_body;
  }

  if (vtype(websocket_v) != kTypeUndefined && vtype(websocket_v) != kTypeNull) {
    ant_value_t ws_idle_timeout_v = 0;
    ant_value_t ws_max_payload_v = 0;
    ant_value_t ws_deflate_v = 0;

    if (!is_object_type(websocket_v)) {
      free(server->unix_path);
      free(server->hostname);
      free(server);
      return js_mkerr_typed(js, JS_ERR_TYPE, "server websocket must be an object");
    }

    ws_idle_timeout_v = js_get(js, websocket_v, "idleTimeout");
    ws_max_payload_v = js_get(js, websocket_v, "maxPayloadLength");
    ws_deflate_v = js_get(js, websocket_v, "perMessageDeflate");

    if (vtype(ws_idle_timeout_v) != kTypeUndefined && vtype(ws_idle_timeout_v) != kTypeNull) {
      double timeout = 0;
      if (vtype(ws_idle_timeout_v) != kTypeNumber) {
        free(server->unix_path);
        free(server->hostname);
        free(server);
        return js_mkerr_typed(js, JS_ERR_TYPE, "server websocket.idleTimeout must be a number");
      }
      timeout = Ant_Value_AsNumberUnchecked(ws_idle_timeout_v);
      if (!isfinite(timeout) || timeout < 0) {
        free(server->unix_path);
        free(server->hostname);
        free(server);
        return js_mkerr_typed(js, JS_ERR_RANGE, "server websocket.idleTimeout must be >= 0");
      }
      server->websocket_idle_timeout_ms = (uint64_t)(timeout * 1000.0);
    }

    if (vtype(ws_max_payload_v) != kTypeUndefined && vtype(ws_max_payload_v) != kTypeNull) {
      double max_payload = 0;
      if (vtype(ws_max_payload_v) != kTypeNumber) {
        free(server->unix_path);
        free(server->hostname);
        free(server);
        return js_mkerr_typed(js, JS_ERR_TYPE, "server websocket.maxPayloadLength must be a number");
      }
      max_payload = Ant_Value_AsNumberUnchecked(ws_max_payload_v);
      if (!isfinite(max_payload) || max_payload < 1 || max_payload > (double)SIZE_MAX) {
        free(server->unix_path);
        free(server->hostname);
        free(server);
        return js_mkerr_typed(js, JS_ERR_RANGE, "server websocket.maxPayloadLength must be > 0");
      }
      server->websocket_max_payload_len = (size_t)max_payload;
    }

    if (vtype(ws_deflate_v) != kTypeUndefined && vtype(ws_deflate_v) != kTypeNull) {
      if (vtype(ws_deflate_v) != kTypeBool && !is_object_type(ws_deflate_v)) {
        free(server->unix_path);
        free(server->hostname);
        free(server);
        return js_mkerr_typed(js, JS_ERR_TYPE, "server websocket.perMessageDeflate must be a boolean or object");
      }
      server->websocket_per_message_deflate = is_object_type(ws_deflate_v) || js_truthy(js, ws_deflate_v);
    }
  }

  server_runtime_t *running = server_find_reloadable(js, server);
  if (running) return server_reload_in_place(running, server);

  uv_signal_init(server->loop, &server->sigint_handle);
  uv_signal_init(server->loop, &server->sigterm_handle);
  server->sigint_handle.data = server;
  server->sigterm_handle.data = server;

  callbacks.on_accept = server_on_accept;
  callbacks.on_read = server_on_read;
  callbacks.on_end = server_on_end;
  callbacks.on_conn_close = server_on_conn_close;
  callbacks.on_listener_close = server_on_listener_close;

  if (server->fd >= 0) {
    if (Ant_Net_ListenPolicy_Restricted(js)) {
      server_abort_start(server);
      return js_mkerr_typed(js, JS_ERR_TYPE | JS_ERR_NO_STACK,
        "sandbox listen on an inherited fd is not supported; use a fixed port with --forward <port>");
    }

    free(server->unix_path);
    server->unix_path = NULL;
    rc = ant_listener_listen_fd(
      &server->listener, server->loop, server->fd,
      512, server->idle_timeout_ms, &callbacks, server
    );
    if (rc == 0) server_adopt_listener_address(server);
  } else if (server->unix_path) rc = ant_listener_listen_pipe(
    &server->listener, server->loop, server->unix_path,
    512, server->idle_timeout_ms, &callbacks, server
  );
  else {
    if (!Ant_Net_ListenPolicy_PortAllowed(js, server->port)) {
      int port = server->port;
      server_abort_start(server);
      return js_mkerr_typed(
        js, JS_ERR_TYPE | JS_ERR_NO_STACK,
        "sandbox listen on port %d requires --forward %d or --forward <host>:%d",
        port, port, port
      );
    }

    rc = ant_listener_listen_tcp(
      &server->listener, server->loop,
      server->hostname, server->port,
      512, server->idle_timeout_ms, &callbacks, server
    );
  }
  
  if (rc != 0) {
    ant_value_t error = server_mk_listen_error(js, rc, server);
    server_abort_start(server);
    return error;
  }

  server->port = ant_listener_port(&server->listener);
  
  if (!js->worker) {
    uv_signal_start(&server->sigint_handle, server_signal_cb, SIGINT);
    uv_signal_start(&server->sigterm_handle, server_signal_cb, SIGTERM);
  }

  server->server_ctx = Ant_Object_CreateBare(js);
  js_set_native(server->server_ctx, server, SERVER_RUNTIME_NATIVE_TAG);
  js_set_finalizer(server->server_ctx, server_runtime_finalize);
  server_runtime_link(server);
  
  if (server->hostname) js_set(
    js, server->server_ctx, "hostname",
    js_mkstr(js, server->hostname, strlen(server->hostname))
  );
  
  js_set(js, server->server_ctx, "port", Ant_Value_FromNumber((double)server->port));
  if (server->unix_path) js_set(
    js, server->server_ctx, "unix",
    js_mkstr(js, server->unix_path, strlen(server->unix_path))
  ); else {
    char *url = server_make_url(server);
    if (url) {
      js_set(js, server->server_ctx, "url", js_mkstr(js, url, strlen(url)));
      free(url);
    }
  }
  
  js_set(js, server->server_ctx, "requestIP", server_mkruntimefun(js, server_request_ip, server));
  js_set(js, server->server_ctx, "timeout", server_mkruntimefun(js, server_timeout, server));
  js_set(js, server->server_ctx, "stop", server_mkruntimefun(js, server_stop, server));
  js_set(js, server->server_ctx, "reload", server_mkruntimefun(js, server_reload, server));
  js_set(js, server->server_ctx, "upgradeWebSocket", server_mkruntimefun(js, server_upgrade_websocket, server));
  js_set(js, server->server_ctx, "eventSource", Ant_Function_Create(server_event_source));

  return server->server_ctx;
}

void cleanup_server_module(ant_t *js) {
  for (server_runtime_t *server = js->server_runtimes, *next; server; server = next) {
    next = server->next;
    server_begin_stop(server, true);
  }
}

void gc_mark_server(ant_t *js, gc_mark_fn mark) {
  for (server_runtime_t *server = js->server_runtimes; server; server = server->next) {
    mark(js, server->export_obj);
    mark(js, server->fetch_fn);
    mark(js, server->server_ctx);

    for (server_request_t *req = server->requests; req; req = req->next) {
      mark(js, req->request_obj);
      mark(js, req->response_obj);
      mark(js, req->response_promise);
      mark(js, req->response_reader);
      mark(js, req->response_read_promise);
      mark(js, req->body_stream);
      mark(js, req->body_pull);
      mark(js, req->body_cancel);
      mark(js, req->body_waiter);
    }

    for (ant_conn_t *conn = server->listener.connections; conn; conn = conn->next) {
      server_conn_state_t *cs = (server_conn_state_t *)ant_conn_get_user_data(conn);
      if (cs && is_object_type(cs->websocket_obj)) mark(js, cs->websocket_obj);
    }

    for (
      stop_waiter_t *waiter = server->stop_waiters; 
      waiter; waiter = waiter->next
    ) mark(js, waiter->promise);
  }
}
