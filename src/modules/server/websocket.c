#include <compat.h> // IWYU pragma: keep

#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "ant.h"
#include "errors.h"
#include "internal.h"
#include "ptr.h"

#include "http/websocket.h"
#include "modules/headers.h"
#include "modules/http.h"
#include "modules/response.h"
#include "modules/websocket.h"
#include "server_internal.h"

static ant_value_t websocket_select_protocol(
  ant_t *js, ant_value_t options, const ant_http_header_t *request_headers, char **out
) {
  *out = NULL;
  if (!is_object_type(options)) return Ant_Value_Undefined;

  ant_value_t value = js_get(js, options, "protocol");
  if (is_nullish(value)) return Ant_Value_Undefined;

  ant_value_t str = js_tostring_val(js, value);
  if (is_err(str)) return str;

  const char *protocol = js_getstr(js, str, NULL);
  if (!protocol || !*protocol) return Ant_Value_Undefined;

  const char *offered = ant_ws_find_header(request_headers, "sec-websocket-protocol");
  if (!ant_ws_header_contains_token(offered, protocol))
    return js_mkerr_typed(js, JS_ERR_TYPE, "WebSocket subprotocol was not offered by the client");

  *out = strdup(protocol);
  return *out ? Ant_Value_Undefined : Ant_Error_CreateOutOfMemory(js);
}

static ant_value_t websocket_accept(
  ant_t *js, server_request_t *req, ant_value_t request_obj,
  const ant_http_header_t *request_headers, const char *accept, const char *protocol
) {
  const char *extensions = ant_ws_find_header(request_headers, "sec-websocket-extensions");
  const server_config_t *config = &req->server->config;

  ant_websocket_server_options_t options = {
    .max_payload_len = config->websocket_max_payload_len,
    .per_message_deflate = config->websocket_per_message_deflate &&
      ant_ws_header_contains_extension(extensions, "permessage-deflate"),
  };

  ant_value_t socket = ant_websocket_accept_server(js, req->conn, request_obj, protocol, &options);
  if (is_err(socket)) return socket;

  ant_value_t headers = headers_create_empty(js);
  if (is_err(headers)) return headers;

  headers_append_literal(js, headers, "Upgrade", "websocket");
  headers_append_literal(js, headers, "Connection", "Upgrade");
  headers_append_literal(js, headers, "Sec-WebSocket-Accept", accept);

  if (protocol) headers_append_literal(js, headers, "Sec-WebSocket-Protocol", protocol);
  if (options.per_message_deflate) headers_append_literal(
    js, headers, "Sec-WebSocket-Extensions",
    "permessage-deflate; server_no_context_takeover; client_no_context_takeover"
  );

  ant_value_t response = response_create_fetched(js, &(response_fetched_init_t){
    .status = 101,
    .status_text = "Switching Protocols",
    .headers = headers,
  });

  if (is_err(response)) return response;
  response_set_websocket(response, socket);

  ant_value_t result = Ant_Object_Create(js);
  js_set(js, result, "socket", socket);
  js_set(js, result, "response", response);

  return result;
}

ant_value_t server_upgrade_websocket(ant_params_t) {
  server_runtime_t *server = js_get_native(call_func, SERVER_RUNTIME_NATIVE_TAG);
  ant_value_t request_obj = nargs > 0 ? args[0] : Ant_Value_Undefined;
  ant_value_t options = nargs > 1 ? args[1] : Ant_Value_Undefined;

  if (!server || !is_object_type(request_obj))
    return js_mkerr_typed(js, JS_ERR_TYPE, "upgradeWebSocket requires a Request");

  server_request_t *req = server_request_find(server, request_obj);
  if (!req || !req->conn)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Request is no longer upgradeable");

  const ant_http_header_t *request_headers = headers_data_http_view(headers_get_data(request_get_headers(request_obj)));
  const char *key = NULL;

  if (!ant_ws_validate_client_handshake(request_headers, &key))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Invalid WebSocket upgrade request");

  uint64_t idle_timeout_ms = server->config.websocket_idle_timeout_ms;
  if (is_object_type(options)) {
    ant_value_t idle_timeout = js_get(js, options, "idleTimeout");
    if (is_err(idle_timeout)) return idle_timeout;

    ant_value_t error = server_config_seconds(js, idle_timeout, "websocket.idleTimeout", &idle_timeout_ms);
    if (is_err(error)) return error;
  }

  char *protocol = NULL;
  ant_value_t selected = websocket_select_protocol(js, options, request_headers, &protocol);
  if (is_err(selected)) return selected;

  char *accept = ant_ws_accept_key(key);
  ant_value_t result = accept
    ? websocket_accept(js, req, request_obj, request_headers, accept, protocol)
    : js_mkerr_typed(js, JS_ERR_TYPE, "Invalid WebSocket key");

  if (!is_err(result)) req->websocket_idle_timeout_ms = idle_timeout_ms;
  free(accept);
  free(protocol);

  return result;
}

static void websocket_append_header(const char *name, const char *value, void *ctx) {
  if (strcasecmp(name, "content-length") == 0) return;
  if (strcasecmp(name, "transfer-encoding") == 0) return;
  ant_http1_buffer_append_header(ctx, name, value);
}

void server_websocket_send_upgrade(server_request_t *req, ant_value_t response_obj) {
  response_data_t *resp = response_get_data(response_obj);
  const char *status_text = (resp->status_text && resp->status_text[0])
    ? resp->status_text
    : "Switching Protocols";

  server_network_status(req, resp->status, "Switching Protocols", "");
  req->response_obj = response_obj;
  req->response_started = true;

  ant_http1_buffer_t buf;
  ant_http1_buffer_init(&buf);
  ant_http1_buffer_append_status_line(&buf, resp->status, status_text);
  headers_data_for_each(response_get_header_data(response_obj), websocket_append_header, &buf);
  ant_http1_buffer_append_cstr(&buf, "\r\n");

  if (buf.failed) {
    ant_http1_buffer_free(&buf);
    ant_conn_close(req->conn);
    return;
  }

  size_t len = 0;
  char *out = ant_http1_buffer_take(&buf, &len);
  server_conn_write(req->conn, req, out, len, SERVER_WRITE_UPGRADE);
}

void server_websocket_open(server_conn_t *cs, server_request_t *req) {
  ant_t *js = cs->server->js;
  ant_conn_t *conn = cs->conn;
  ant_value_t socket = response_get_websocket(req->response_obj);

  ant_conn_consume(conn, req->consumed_len);
  ant_http1_conn_parser_free(&cs->parser);

  cs->websocket_obj = socket;
  cs->active_req = NULL;

  uint64_t idle_timeout_ms = req->websocket_idle_timeout_ms;
  ant_conn_set_timeout_reads_only(conn, true);
  ant_conn_set_timeout_ms(conn, idle_timeout_ms > 1 ? idle_timeout_ms / 2 : idle_timeout_ms);
  ant_websocket_server_open(js, socket);
  server_request_release(req);
  ant_conn_resume_read(conn);

  if (ant_conn_buffer_len(conn) > 0) ant_websocket_server_on_read(js, socket, conn);
}

bool server_websocket_on_timeout(server_conn_t *cs) {
  ant_t *js = cs->server->js;
  ant_conn_t *conn = cs->conn;
  ant_value_t socket = cs->websocket_obj;

  if (!cs->websocket_ping_sent) {
    if (!ant_websocket_server_ping(socket)) return false;
    cs->websocket_ping_sent = true;
    ant_conn_set_timeout_ms(conn, ant_conn_timeout_ms(conn));
    return true;
  }

  ant_conn_set_timeout_ms(conn, ant_conn_timeout_ms(conn));
  return ant_websocket_server_idle_close(js, socket);
}
