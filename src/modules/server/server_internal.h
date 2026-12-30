#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <uv.h>

#include "types.h"
#include "native_tag.h"
#include "gc/modules.h"
#include "net/connection.h"
#include "net/listener.h"
#include "http/http1_parser.h"
#include "http/http1_writer.h"
#include "modules/request.h"
#include "modules/response.h"

typedef struct server_request_s server_request_t;
typedef struct server_conn_s server_conn_t;

static constexpr uint32_t SERVER_REQUEST_NATIVE_TAG = Ant_NativeTag("SREQ");
static constexpr uint32_t SERVER_RUNTIME_NATIVE_TAG = Ant_NativeTag("SRTM");

typedef enum: uint8_t {
  SERVER_WRITE_NONE = 0,
  SERVER_WRITE_CLOSE,
  SERVER_WRITE_STREAM_READ,
  SERVER_WRITE_KEEP_ALIVE,
  SERVER_WRITE_UPGRADE,
} server_write_action_t;

typedef struct {
  char *hostname;
  char *unix_path;

  uint64_t request_timeout_ms;
  uint64_t idle_timeout_ms;
  uint64_t websocket_idle_timeout_ms;
  size_t websocket_max_payload_len;
  size_t max_request_body_size;

  int port;
  int fd;
  bool websocket_per_message_deflate;
} server_config_t;

struct server_request_s {
  server_runtime_t *server;
  server_conn_t *cs;
  ant_conn_t *conn;

  server_request_t *next;
  server_request_t **pprev;

  ant_value_t request_obj;
  ant_value_t response_obj;
  ant_value_t response_promise;
  ant_value_t response_reader;
  ant_value_t response_read_promise;
  ant_value_t on_chunk;
  ant_value_t on_chunk_error;
  ant_value_t body_stream;
  ant_value_t body_pull;
  ant_value_t body_cancel;
  ant_value_t body_waiter;

  ant_http_header_t *raw_headers;
  ant_http1_buffer_t pending;
  ant_http1_buffer_t body_buf;

  size_t consumed_len;
  size_t network_encoded_length;
  uint64_t network_request_id;
  uint64_t websocket_idle_timeout_ms;

  int refs;
  int body_waiter_mode;

  bool keep_alive;
  bool head_only;
  bool response_started;
  bool response_finishing;
  bool response_done;
  bool body_pending;
  bool body_discard;
  bool network_finished;
};

struct server_conn_s {
  server_runtime_t *server;
  ant_conn_t *conn;

  server_conn_t *next;
  server_conn_t **pprev;

  ant_http1_conn_parser_t parser;
  server_request_t request;
  server_request_t *active_req;
  ant_value_t websocket_obj;

  uint64_t request_start_ms;
  bool request_started;
  bool peer_ended;
  bool rejected;
  bool websocket_ping_sent;
};

struct server_runtime_s {
  ant_t *js;
  uv_loop_t *loop;

  server_runtime_t *next;
  server_runtime_t **pprev;

  ant_value_t export_obj;
  ant_value_t fetch_fn;
  ant_value_t server_ctx;

  ant_listener_t listener;
  uv_signal_t sigint_handle;
  uv_signal_t sigterm_handle;
  uv_timer_t drain_timer;

  server_request_t *requests;
  server_conn_t *draining;
  server_config_t config;

  uint32_t generation;
  uint8_t open_handles;

  bool stopping;
  bool force_stop;
  bool stopped;
  bool start_failed;
};

extern const ant_listener_callbacks_t server_conn_callbacks;
extern const request_body_source_t server_body_source;

ant_value_t server_config_parse(ant_t *js, ant_value_t options, server_config_t *out);
ant_value_t server_config_seconds(ant_t *js, ant_value_t value, const char *name, uint64_t *out_ms);
void server_config_free(server_config_t *config);

void server_log_error(const char *message);
void server_maybe_finish_stop(server_runtime_t *server);
void server_drain(uv_timer_t *timer);

void server_conn_maybe_free(server_conn_t *cs);
void server_conn_request_complete(server_conn_t *cs, server_request_t *req);
void server_conn_discard_input(server_conn_t *cs);
void server_conn_send_status(ant_conn_t *conn, int status);
bool server_conn_write(ant_conn_t *conn, server_request_t *req, char *data, size_t len, server_write_action_t action);

void server_request_reset(server_request_t *req);
void server_request_release(server_request_t *req);
void server_request_abort(server_request_t *req, const char *message);
server_request_t *server_request_find(server_runtime_t *server, ant_value_t request_obj);
ant_value_t server_make_chunk(ant_t *js, const char *data, size_t len);

void server_body_begin(server_request_t *req, uint8_t *initial, size_t initial_len, size_t content_length);
void server_body_feed(server_conn_t *cs);
void server_body_fail(server_request_t *req, const char *message);
void server_body_response_done(server_conn_t *cs, server_request_t *req);

void server_respond(server_request_t *req, ant_value_t result);
bool server_response_resume_stream(server_request_t *req);
void server_response_cancel_body(server_request_t *req, const char *message);

ant_value_t server_upgrade_websocket(ant_params_t);
void server_websocket_send_upgrade(server_request_t *req, ant_value_t response_obj);
void server_websocket_open(server_conn_t *cs, server_request_t *req);
bool server_websocket_on_timeout(server_conn_t *cs);

ant_value_t server_event_source(ant_params_t);

bool server_network_capture_request(const ant_http_header_t *headers, ant_http_header_t **out);
void server_network_start(server_request_t *req);
void server_network_status_slow(server_request_t *req, int status, const char *status_text, const char *mime_type);
void server_network_body_slow(server_request_t *req, const uint8_t *data, size_t len);
void server_network_finish_slow(server_request_t *req);
void server_network_fail_slow(server_request_t *req, const char *message);

bool server_network_response_slow(
  server_request_t *req, const response_data_t *resp,
  const headers_data_t *headers, const char *status_text, bool chunked
);

static inline void server_network_status(server_request_t *req, int status, const char *status_text, const char *mime_type) {
  if (req->network_request_id != 0) server_network_status_slow(req, status, status_text, mime_type);
}

static inline bool server_network_response(
  server_request_t *req, const response_data_t *resp,
  const headers_data_t *headers, const char *status_text, bool chunked
) {
  return req->network_request_id == 0 || server_network_response_slow(req, resp, headers, status_text, chunked);
}

static inline void server_network_finish(server_request_t *req) {
  if (req->network_request_id != 0) server_network_finish_slow(req);
}

static inline void server_network_fail(server_request_t *req, const char *message) {
  if (req->network_request_id != 0) server_network_fail_slow(req, message);
}

static inline void server_network_body(server_request_t *req, const uint8_t *data, size_t len) {
  if (req->network_request_id != 0) server_network_body_slow(req, data, len);
}

static inline bool server_conn_writable(const server_request_t *req) {
  return req->conn && !ant_conn_is_closing(req->conn);
}
