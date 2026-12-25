#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <llhttp.h>

#include "modules/http.h"
#include "http/http1_writer.h"

typedef struct {
  const char *method;
  char *target;
  char *host;
  char *content_type;
  ant_http_header_t *headers;
  uint8_t *body;
  size_t body_len;
  size_t content_length;
  size_t consumed_len;
  uint8_t http_major;
  uint8_t http_minor;
  bool canonical_host;
  bool target_borrowed;
  bool absolute_target;
  bool keep_alive;
  bool upgrade;
} ant_http1_parsed_request_t;

typedef struct {
  ant_http1_parsed_request_t req;
  ant_http1_buffer_t target;
  ant_http1_buffer_t header_field;
  ant_http1_buffer_t header_value;
  ant_http1_buffer_t body;
  ant_http_header_t **header_tail;
  const char *body_span;
  size_t body_span_len;
  size_t header_bytes;
  size_t header_limit;
  size_t header_count;
  size_t header_count_limit;
  size_t body_bytes;
  size_t body_limit;
  size_t chunk_extension_bytes;
  bool header_overflow;
  bool body_overflow;
  bool chunk_extension_overflow;
  bool message_begun;
  bool headers_complete;
  bool message_complete;
  bool stream_body;
  bool target_root_candidate;
} ant_http1_parser_ctx_t;

static constexpr size_t ANT_HTTP1_DEFAULT_MAX_HEADER_SIZE = 16 * 1024;
static constexpr size_t ANT_HTTP1_MAX_CHUNK_EXTENSIONS_SIZE = 16 * 1024;

typedef struct {
  llhttp_t parser;
  ant_http1_parser_ctx_t ctx;
  size_t fed_len;
} ant_http1_conn_parser_t;

typedef enum {
  ANT_HTTP1_PARSE_INCOMPLETE = 0,
  ANT_HTTP1_PARSE_OK,
  ANT_HTTP1_PARSE_ERROR,
} ant_http1_parse_result_t;

void ant_http1_free_parsed_request(ant_http1_parsed_request_t *req);
void ant_http1_conn_parser_init(ant_http1_conn_parser_t *cp);
void ant_http1_conn_parser_reset(ant_http1_conn_parser_t *cp);
void ant_http1_conn_parser_free(ant_http1_conn_parser_t *cp);

ant_http1_parse_result_t ant_http1_parse_request(
  const char *data, size_t len,
  size_t max_header_size,
  ant_http1_parsed_request_t *out,
  const char **error_reason,
  const char **error_code
);

ant_http1_parse_result_t ant_http1_conn_parser_execute(
  ant_http1_conn_parser_t *cp,
  const char *data, size_t len,
  ant_http1_parsed_request_t *out,
  size_t *consumed_out
);

bool ant_http1_conn_parser_begin_stream(
  ant_http1_conn_parser_t *cp,
  ant_http1_parsed_request_t *head
);

ant_http1_parse_result_t ant_http1_conn_parser_stream(
  ant_http1_conn_parser_t *cp,
  const char *data, size_t len,
  const char **body_out, size_t *body_len_out,
  size_t *consumed_out
);

ant_http1_parse_result_t ant_http1_conn_parser_feed(
  ant_http1_conn_parser_t *cp,
  const char *data, size_t len,
  ant_http1_parsed_request_t *head,
  size_t *consumed_out
);
