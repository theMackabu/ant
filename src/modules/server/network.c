#include <compat.h> // IWYU pragma: keep

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ant.h"
#include "internal.h"
#include "inspector.h"

#include "modules/headers.h"
#include "modules/http.h"
#include "modules/response.h"
#include "modules/url.h"
#include "server_internal.h"

typedef struct {
  ant_http_header_t *head;
  ant_http_header_t **tail;
  bool failed;
} header_list_t;

static void header_list_add(const char *name, const char *value, void *ctx) {
  header_list_t *list = ctx;
  if (list->failed) return;

  ant_http_header_t *header = calloc(1, sizeof(*header));
  if (header) {
    header->name = strdup(name ? name : "");
    header->value = strdup(value ? value : "");
  }

  if (!header || !header->name || !header->value) {
    ant_http_headers_free(header);
    list->failed = true;
    return;
  }

  *list->tail = header;
  list->tail = &header->next;
}

static bool header_list_take(header_list_t *list, ant_http_header_t **out) {
  if (list->failed) {
    ant_http_headers_free(list->head);
    return false;
  }

  *out = list->head;
  return true;
}

static char *network_request_url(const server_request_t *req) {
  request_data_t *data = is_object_type(req->request_obj) ? request_get_data(req->request_obj) : NULL;
  return data ? build_href(&data->url) : NULL;
}

bool server_network_capture_request(const ant_http_header_t *headers, ant_http_header_t **out) {
  *out = NULL;
  if (!ant_inspector_network_active()) return true;

  header_list_t list = { .tail = &list.head };
  for (const ant_http_header_t *hdr = headers; hdr; hdr = hdr->next)
    header_list_add(hdr->name, hdr->value, &list);

  return header_list_take(&list, out);
}

void server_network_start(server_request_t *req) {
  if (!ant_inspector_network_active()) return;

  request_data_t *data = request_get_data(req->request_obj);
  char *url = network_request_url(req);
  if (!data || !url) {
    free(url);
    return;
  }

  bool has_body = data->has_body && data->body_data && data->body_size > 0;
  req->network_request_id = ant_inspector_network_request(
    data->method, url, "Fetch", "Server", has_body, req->raw_headers
  );

  if (has_body) ant_inspector_network_set_request_body(
    req->network_request_id, data->body_data, data->body_size
  );

  free(url);
}

void server_network_status_slow(server_request_t *req, int status, const char *status_text, const char *mime_type) {
  char *url = network_request_url(req);
  if (!url) return;

  ant_inspector_network_response(req->network_request_id, url, status, status_text, mime_type, "Fetch", NULL);
  free(url);
}

bool server_network_response_slow(
  server_request_t *req, const response_data_t *resp,
  const headers_data_t *headers, const char *status_text, bool chunked
) {
  header_list_t list = { .tail = &list.head };
  ant_http_header_t *captured = NULL;
  char content_length[32];

  headers_data_for_each(headers, header_list_add, &list);
  if (chunked) header_list_add("transfer-encoding", "chunked", &list);
  else {
    snprintf(content_length, sizeof(content_length), "%zu", resp->body_size);
    header_list_add("content-length", content_length, &list);
  }
  header_list_add("connection", req->keep_alive ? "keep-alive" : "close", &list);

  if (!header_list_take(&list, &captured)) {
    server_network_fail_slow(req, "out of memory while serializing response headers");
    return false;
  }

  char *url = network_request_url(req);
  if (url) ant_inspector_network_response(
    req->network_request_id, url, resp->status,
    status_text, resp->body_type, "Fetch", captured
  );

  free(url);
  ant_http_headers_free(captured);

  if (!chunked && !req->head_only && resp->body_data && resp->body_size > 0)
    ant_inspector_network_append_response_body(req->network_request_id, resp->body_data, resp->body_size);

  return true;
}

void server_network_body_slow(server_request_t *req, const uint8_t *data, size_t len) {
  ant_inspector_network_append_response_body(req->network_request_id, data, len);
}

void server_network_finish_slow(server_request_t *req) {
  if (req->network_finished) return;
  ant_inspector_network_finish(req->network_request_id, req->network_encoded_length);
  req->network_finished = true;
}

void server_network_fail_slow(server_request_t *req, const char *message) {
  if (req->network_finished) return;
  ant_inspector_network_fail(req->network_request_id, message, false, "Fetch");
  req->network_finished = true;
}
