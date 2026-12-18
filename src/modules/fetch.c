#include <compat.h> // IWYU pragma: keep

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stddefer.h>
#include <strings.h>
#include <uv.h>

#include "ant.h"
#include "list.h"
#include "cfunc.h"
#include "ptr.h"
#include "common.h"
#include "errors.h"
#include "inspector.h"
#include "internal.h"
#include "esm/remote.h"
#include "gc/modules.h"
#include "gc/roots.h"
#include "modules/abort.h"
#include "modules/blob.h"
#include "modules/buffer.h"
#include "modules/fetch.h"
#include "modules/headers.h"
#include "modules/http.h"
#include "modules/request.h"
#include "modules/response.h"
#include "modules/url.h"
#include "streams/readable.h"
#include "modules/content_decoder.h"

struct fetch_request_s {
  fetch_request_t *next;
  fetch_request_t **pprev;
  
  ant_t *js;
  ant_value_t promise;
  ant_value_t request_obj;
  ant_value_t response_obj;
  ant_value_t abort_listener;
  ant_value_t body_cancel;
  ant_value_t body_holder;
  ant_value_t body_stream;
  ant_value_t upload_reader;
  ant_value_t upload_read_promise;
  ant_http_request_t *http_req;
  
  int refs;
  int redirect_count;
  
  bool settled;
  bool aborted;
  bool restart_pending;
  bool response_started;
  bool lazy_body;
  
  uint64_t network_request_id;
  size_t network_encoded_length;
};

static constexpr uint32_t FETCH_REQUEST_NATIVE_TAG = Ant_NativeTag("FREQ");
static constexpr uint32_t FETCH_BODY_NATIVE_TAG = Ant_NativeTag("FBDY");

static constexpr int FETCH_MAX_REDIRECTS = 20;
static constexpr double FETCH_BODY_HIGH_WATER_CHUNKS = 16.0;
static constexpr size_t FETCH_BODY_CHUNK_SIZE = 64 * 1024;

typedef struct {
  fetch_request_t *req;
  ant_content_decoder_t *decoder;
  uint8_t *scratch;
  bool pumping;
} fetch_body_t;

static void destroy_fetch_request(fetch_request_t *req) {
  ant_value_t signal = 0;

  if (!req) return;
  signal = request_get_signal(req->js, req->request_obj);

  if (abort_signal_is_signal(signal) && is_callable(req->abort_listener))
    abort_signal_remove_listener(req->js, signal, req->abort_listener);
  
  if (is_object_type(req->body_cancel)) 
    js_clear_native(req->body_cancel, FETCH_REQUEST_NATIVE_TAG);

  fetch_body_t *body = js_get_native(req->body_holder, FETCH_BODY_NATIVE_TAG);
  if (body) body->req = NULL;

  Ant_List_Remove(req);
  free(req);
}

static void fetch_request_release(fetch_request_t *req) {
  if (!req) return;
  if (--req->refs == 0) destroy_fetch_request(req);
}

static ant_value_t fetch_type_error(ant_t *js, const char *message) {
  return js_mkerr_typed(js, JS_ERR_TYPE, "%s", message ? message : "fetch failed");
}

static const char *fetch_network_syscall(int error_code) {
  switch (error_code) {
    case UV_ECONNREFUSED:
    case UV_EHOSTUNREACH:
    case UV_ENETUNREACH:
    case UV_EADDRNOTAVAIL:
    case UV_ETIMEDOUT: return "connect";
    default: return NULL;
  }
}

static ant_value_t fetch_network_error(fetch_request_t *req, int error_code, const char *error_message) {
  ant_t *js = req->js;
  if (error_code == 0 && !error_message) return Ant_Error_Create(js, JS_ERR_TYPE, "fetch failed");

  request_data_t *request = request_get_data(req->request_obj);
  const char *hostname = request && request->url.hostname && request->url.hostname[0] ? request->url.hostname : NULL;
  const char *port = request && request->url.port && request->url.port[0] ? request->url.port : NULL;

  char code_buf[64];
  const char *code = NULL;
  const char *syscall = NULL;
  const char *detail = error_message ? error_message : "request failed";

  if (error_code < 0) {
    uv_err_name_r(error_code, code_buf, sizeof(code_buf));
    bool resolver = strncmp(code_buf, "EAI_", 4) == 0;
    bool known = code_buf[0] == 'E';
    if (error_code == UV_EAI_NONAME || error_code == UV_EAI_NODATA) code = "ENOTFOUND";
    else if (known) code = code_buf;
    syscall = resolver ? "getaddrinfo" : fetch_network_syscall(error_code);
    if (!error_message) detail = uv_strerror(error_code);
  }

  char message[1280];
  if (code && syscall && hostname && port && strcmp(syscall, "connect") == 0)
    snprintf(message, sizeof(message), "%s %s %s:%s", syscall, code, hostname, port);
  else if (code && syscall && hostname) snprintf(message, sizeof(message), "%s %s %s", syscall, code, hostname);
  else if (code) snprintf(message, sizeof(message), "%s: %s", code, detail);
  else snprintf(message, sizeof(message), "%s", detail);

  GC_ROOT_SCOPE(root_mark, js);
  ant_value_t cause_props = Ant_Object_CreateBare(js);
  GC_ROOT_PIN(js, cause_props);

  if (error_code < 0) js_set(js, cause_props, "errno", Ant_Value_FromNumber((double)error_code));
  if (code) js_set(js, cause_props, "code", js_mkstr(js, code, strlen(code)));
  if (syscall) js_set(js, cause_props, "syscall", js_mkstr(js, syscall, strlen(syscall)));
  if (hostname) js_set(js, cause_props, "hostname", js_mkstr(js, hostname, strlen(hostname)));

  ant_value_t cause = Ant_Error_CreateWithProps(js, JS_ERR_GENERIC, cause_props, message);
  GC_ROOT_PIN(js, cause);

  ant_value_t props = Ant_Object_CreateBare(js);
  GC_ROOT_PIN(js, props);
  js_set(js, props, "cause", cause);

  ant_value_t error = Ant_Error_CreateWithProps(js, JS_ERR_TYPE, props, "fetch failed");
  return error;
}

static bool fetch_is_redirect_status(int status) {
  return 
    status == 301 ||
    status == 302 ||
    status == 303 ||
    status == 307 ||
    status == 308;
}

static void fetch_cancel_request_body(fetch_request_t *req, ant_value_t reason) {
  request_data_t *data = request_get_data(req->request_obj);
  ant_value_t stream = js_get_slot(req->request_obj, SLOT_REQUEST_BODY_STREAM);

  if (!data || !data->body_is_stream || !rs_is_stream(stream)) return;
  readable_stream_cancel(req->js, stream, reason);
}

static void fetch_error_response_body(fetch_request_t *req, ant_value_t reason) {
  reason = Ant_Error_ConsumeMarker(req->js, reason);
  if (rs_is_stream(req->body_stream)) readable_stream_error(req->js, req->body_stream, reason);
}

static void fetch_reject(fetch_request_t *req, ant_value_t reason) {
  if (!req) return;

  GC_ROOT_SCOPE(root_mark, req->js);
  reason = Ant_Error_ConsumeMarker(req->js, reason);
  GC_ROOT_PIN(req->js, reason);

  if (!req->settled) {
    req->settled = true;
    js_reject_promise(req->js, req->promise, reason);
  }

  fetch_cancel_request_body(req, reason);
  if (is_object_type(req->response_obj)) fetch_error_response_body(req, reason);
}

static void fetch_resolve(fetch_request_t *req, ant_value_t response_obj) {
  if (!req || req->settled) return;
  req->settled = true;
  req->response_started = true;
  req->response_obj = response_obj;
  js_resolve_promise(req->js, req->promise, response_obj);
}

static bool fetch_is_http_url(const char *url) {
  return strncmp(url, "http://", 7) == 0 || strncmp(url, "https://", 8) == 0;
}

static char *fetch_build_request_url(request_data_t *request) {
  if (!request) return NULL;
  return build_href(&request->url);
}

static const char *fetch_find_header_value(const ant_http_header_t *headers, const char *name) {
  for (const ant_http_header_t *entry = headers; entry; entry = entry->next) {
    if (entry->name && strcasecmp(entry->name, name) == 0) return entry->value;
  }
  return NULL;
}

static const char *fetch_response_mime_type(const ant_http_response_t *resp) {
  const char *content_type = resp ? fetch_find_header_value(resp->headers, "content-type") : NULL;
  return content_type ? content_type : "";
}

static bool fetch_redirect_rewrites_to_get(int status, const char *method) {
  if (!method) return false;
  if (status == 303) return strcasecmp(method, "HEAD") != 0;
  return (status == 301 || status == 302) && strcasecmp(method, "POST") == 0;
}

static const char *const fetch_body_headers[] = {
  "content-encoding", "content-language", "content-location", "content-type", NULL
};

static const char *const fetch_credential_headers[] = {
  "authorization", "proxy-authorization", "cookie", "host", NULL
};

static void fetch_drop_request_headers(fetch_request_t *req, const char *const *names) {
  headers_data_t *data = headers_get_data(request_get_headers(req->request_obj));
  for (; *names; names++) headers_data_delete_literal(data, *names);
}

static ant_value_t fetch_clear_redirect_request_body(fetch_request_t *req) {
  request_data_t *request = request_get_data(req->request_obj);
  
  if (!request)
    return fetch_type_error(req->js, "Invalid Request object");
  
  free(request->body_data);
  free(request->body_type);
  request->body_data = NULL;
  request->body_size = 0;
  request->body_type = NULL;
  request->body_is_stream = false;
  request->has_body = false;
  request->body_used = false;
  js_set_slot_wb(req->js, req->request_obj, SLOT_REQUEST_BODY_STREAM, Ant_Value_Undefined);
  
  return Ant_Value_Undefined;
}

static ant_value_t fetch_set_redirect_method(fetch_request_t *req, const char *method) {
  request_data_t *request = request_get_data(req->request_obj);
  char *dup = NULL;

  if (!request) return fetch_type_error(req->js, "Invalid Request object");
  dup = strdup(method);
  if (!dup) return Ant_Error_CreateOutOfMemory(req->js);
  
  free(request->method);
  request->method = dup;
  js_set_slot(req->request_obj, SLOT_REQUEST_METHOD, Ant_Value_Undefined);
  
  return Ant_Value_Undefined;
}

static bool fetch_str_eq(const char *a, const char *b) {
  return strcmp(a ? a : "", b ? b : "") == 0;
}

static bool fetch_same_origin(const url_state_t *a, const url_state_t *b) {
  return
    fetch_str_eq(a->protocol, b->protocol) &&
    fetch_str_eq(a->hostname, b->hostname) &&
    fetch_str_eq(a->port, b->port);
}

static ant_value_t fetch_parse_redirect_url(fetch_request_t *req, const char *location, url_state_t *next) {
  request_data_t *request = request_get_data(req->request_obj);
  char *base = NULL;
  int rc = 0;

  if (!request || !location) return fetch_type_error(req->js, "Invalid redirect URL");
  base = fetch_build_request_url(request);
  if (!base) return fetch_type_error(req->js, "Invalid request URL");

  rc = parse_url_to_state(location, base, next);
  free(base);

  if (rc != 0) {
    url_state_clear(next);
    return fetch_type_error(req->js, "Invalid redirect URL");
  }

  if (!fetch_str_eq(next->protocol, "http:") && !fetch_str_eq(next->protocol, "https:")) {
    url_state_clear(next);
    return fetch_type_error(req->js, "fetch failed: redirect location is not an HTTP(S) URL");
  }

  return Ant_Value_Undefined;
}

static ant_value_t fetch_prepare_redirect(fetch_request_t *req, const ant_http_response_t *resp) {
  request_data_t *request = request_get_data(req->request_obj);
  const char *location = fetch_find_header_value(resp->headers, "location");
  
  ant_value_t step = 0;
  url_state_t next = {0};
  
  bool rewrite_to_get = false;
  bool cross_origin = false;

  if (!request || !location || location[0] == '\0') return Ant_Value_Undefined;
  if (req->redirect_count >= FETCH_MAX_REDIRECTS)
    return fetch_type_error(req->js, "fetch failed: too many redirects");

  rewrite_to_get = fetch_redirect_rewrites_to_get(resp->status, request->method);
  if (!rewrite_to_get && request->body_is_stream)
    return fetch_type_error(req->js, "fetch failed: cannot follow redirect with a streamed request body");

  step = fetch_parse_redirect_url(req, location, &next);
  if (is_err(step)) return step;
  cross_origin = !fetch_same_origin(&request->url, &next);

  if (rewrite_to_get) {
    step = fetch_set_redirect_method(req, strcasecmp(request->method, "HEAD") == 0 ? "HEAD" : "GET");
    if (!is_err(step)) step = fetch_clear_redirect_request_body(req);
    if (is_err(step)) { url_state_clear(&next); return step; }
  }

  if (rewrite_to_get) fetch_drop_request_headers(req, fetch_body_headers);
  if (cross_origin) fetch_drop_request_headers(req, fetch_credential_headers);

  url_state_clear(&request->url);
  request->url = next;
  js_set_slot(req->request_obj, SLOT_REQUEST_URL, Ant_Value_Undefined);

  req->redirect_count++;
  req->restart_pending = true;
  
  return Ant_Value_Undefined;
}

typedef struct {
  ant_http_header_t *head;
  ant_http_header_t **tail;
  bool failed;
  bool has_user_agent;
  bool has_accept;
  bool has_accept_language;
  bool has_sec_fetch_mode;
  bool has_accept_encoding;
  const char *content_length;
  const char *error;
} fetch_header_builder_t;

static bool fetch_header_is(const char *name, const char *expected) {
  return name && strcasecmp(name, expected) == 0;
}

static bool fetch_parse_content_length(const char *value, size_t *out) {
  size_t length = 0;
  if (!value || !*value) return false;

  for (const char *p = value; *p; p++) {
    if (*p < '0' || *p > '9') return false;
    if (length > (SIZE_MAX - (size_t)(*p - '0')) / 10) return false;
    length = length * 10 + (size_t)(*p - '0');
  }

  *out = length;
  return true;
}

static void fetch_collect_header(const char *name, const char *value, void *ctx) {
  fetch_header_builder_t *builder = (fetch_header_builder_t *)ctx;
  ant_http_header_t *header = NULL;

  if (!builder || builder->failed) return;
  if (name && strcasecmp(name, "user-agent") == 0) builder->has_user_agent = true;
  if (name && strcasecmp(name, "accept") == 0) builder->has_accept = true;
  if (name && strcasecmp(name, "accept-language") == 0) builder->has_accept_language = true;
  if (name && strcasecmp(name, "sec-fetch-mode") == 0) builder->has_sec_fetch_mode = true;
  if (name && strcasecmp(name, "accept-encoding") == 0) builder->has_accept_encoding = true;

  if (fetch_header_is(name, "connection")) return;
  if (fetch_header_is(name, "content-length")) {
    if (builder->content_length && strcmp(builder->content_length, value ? value : "") != 0)
      builder->error = "invalid content-length header";
    builder->content_length = value ? value : "";
    return;
  }

  if (fetch_header_is(name, "transfer-encoding")) builder->error = "invalid transfer-encoding header";
  else if (fetch_header_is(name, "keep-alive")) builder->error = "invalid keep-alive header";
  else if (fetch_header_is(name, "upgrade")) builder->error = "invalid upgrade header";

  header = calloc(1, sizeof(ant_http_header_t));
  if (!header) {
    builder->failed = true;
    return;
  }

  header->name = strdup(name ? name : "");
  header->value = strdup(value ? value : "");

  if (!header->name || !header->value) {
    free(header->name);
    free(header->value);
    free(header);
    builder->failed = true;
    return;
  }

  *builder->tail = header;
  builder->tail = &header->next;
}

static bool fetch_append_header(fetch_header_builder_t *builder, const char *name, const char *value) {
  ant_http_header_t *header = NULL;

  if (!builder || builder->failed) return false;
  header = calloc(1, sizeof(ant_http_header_t));
  if (!header) {
    builder->failed = true;
    return false;
  }

  header->name = strdup(name);
  header->value = strdup(value);
  if (!header->name || !header->value) {
    free(header->name);
    free(header->value);
    free(header);
    builder->failed = true;
    return false;
  }

  *builder->tail = header;
  builder->tail = &header->next;
  return true;
}

static ant_http_header_t *fetch_build_http_headers(ant_value_t request_obj, const char **error) {
  fetch_header_builder_t builder = {0};
  request_data_t *request = request_get_data(request_obj);
  bool sized_body = request && request->has_body && !request->body_is_stream;

  char user_agent[256] = {0};
  char content_length[32] = {0};

  builder.tail = &builder.head;
  headers_data_for_each(
    headers_get_data(request_get_headers(request_obj)), fetch_collect_header, &builder);

  if (builder.content_length && !builder.error) {
    size_t declared = 0;
    if (!fetch_parse_content_length(builder.content_length, &declared)) builder.error = "invalid content-length header";
    else if (sized_body && declared != request->body_size)
      builder.error = "Request body length does not match content-length header";
  }

  if (builder.failed || builder.error) {
    *error = builder.error;
    ant_http_headers_free(builder.head);
    return NULL;
  }

  if (!builder.has_accept && !fetch_append_header(&builder, "accept", "*/*")) {
    ant_http_headers_free(builder.head);
    return NULL;
  }
  if (!builder.has_accept_language && !fetch_append_header(&builder, "accept-language", "*")) {
    ant_http_headers_free(builder.head);
    return NULL;
  }
  if (!builder.has_sec_fetch_mode && !fetch_append_header(&builder, "sec-fetch-mode", "cors")) {
    ant_http_headers_free(builder.head);
    return NULL;
  }
  if (!builder.has_accept_encoding && !fetch_append_header(&builder, "accept-encoding", "br, gzip, deflate")) {
    ant_http_headers_free(builder.head);
    return NULL;
  }
  if (sized_body) {
    snprintf(content_length, sizeof(content_length), "%zu", request->body_size);
    if (!fetch_append_header(&builder, "content-length", content_length)) {
      ant_http_headers_free(builder.head);
      return NULL;
    }
  }
  if (builder.has_user_agent) return builder.head;

  snprintf(user_agent, sizeof(user_agent), "ant/%s", ANT_VERSION);
  if (!fetch_append_header(&builder, "user-agent", user_agent)) {
    ant_http_headers_free(builder.head);
    return NULL;
  }
  
  return builder.head;
}

static ant_value_t fetch_headers_from_http(ant_t *js, const ant_http_header_t *headers) {
  ant_value_t hdrs = headers_create_empty(js);
  if (is_err(hdrs)) return hdrs;

  for (const ant_http_header_t *entry = headers; entry; entry = entry->next) {
    ant_value_t step = headers_append_literal(js, hdrs, entry->name, entry->value);
    if (is_err(step)) return step;
  }

  return hdrs;
}

static ant_value_t fetch_create_chunk(ant_t *js, const uint8_t *data, size_t len) {
  ArrayBufferData *ab = create_array_buffer_data(js, len);
  if (!ab) return Ant_Error_CreateOutOfMemory(js);
  if (len > 0) memcpy(ab->data, data, len);
  return create_typed_array(js, TYPED_ARRAY_UINT8, ab, 0, len, js->builtins.typedarray_protos[TYPED_ARRAY_UINT8]);
}

static bool fetch_get_upload_chunk(ant_value_t value, const uint8_t **out, size_t *len) {
  TypedArrayData *ta = buffer_get_typedarray_data(value);

  if (!ta || ta->type != TYPED_ARRAY_UINT8) return false;
  Ant_Buffer_GetViewBytes(ta, out, len);
  return true;
}

static fetch_body_t *fetch_body_of(fetch_request_t *req) {
  return js_get_native(req->body_holder, FETCH_BODY_NATIVE_TAG);
}

static void fetch_body_release(fetch_body_t *body) {
  Ant_ContentDecoder_Destroy(body->decoder);
  free(body->scratch);
  body->decoder = NULL;
  body->scratch = NULL;
}

static void fetch_body_finalize(ant_t *js, ant_object_t *obj) {
  ant_value_t holder = js_obj_from_ptr(obj);
  fetch_body_t *body = js_get_native(holder, FETCH_BODY_NATIVE_TAG);
  if (!body) return;

  js_clear_native(holder, FETCH_BODY_NATIVE_TAG);
  fetch_body_release(body);
  free(body);
}

static void fetch_body_fail(ant_t *js, fetch_body_t *body, ant_value_t controller, ant_value_t reason) {
  rs_controller_error(js, controller, Ant_Error_ConsumeMarker(js, reason));
  fetch_body_release(body);
  if (body->req && body->req->http_req) ant_http_request_cancel(body->req->http_req);
}

static void fetch_body_pump(ant_t *js, fetch_body_t *body, ant_value_t controller) {
  if (body->pumping || !body->decoder) return;
  body->pumping = true;
  defer body->pumping = false;

  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, controller);

  if (!body->scratch) body->scratch = malloc(FETCH_BODY_CHUNK_SIZE);
  if (!body->scratch) {
    fetch_body_fail(js, body, controller, Ant_Error_CreateOutOfMemory(js));
    return;
  }

  while (rs_controller_wants_chunk(controller)) {
    size_t len = 0;
    ant_content_decoder_step_t step = Ant_ContentDecoder_Read(body->decoder, body->scratch, FETCH_BODY_CHUNK_SIZE, &len);

    if (step == ANT_CONTENT_DECODER_NEED_INPUT) break;
    if (step == ANT_CONTENT_DECODER_ERROR) {
      fetch_body_fail(js, body, controller, fetch_type_error(js, "fetch failed: response body could not be decoded"));
      return;
    }

    if (step == ANT_CONTENT_DECODER_DONE) {
      rs_controller_close(js, controller);
      fetch_body_release(body);
      break;
    }

    ant_value_t chunk = fetch_create_chunk(js, body->scratch, len);
    ant_value_t queued = is_err(chunk) ? chunk : rs_controller_enqueue(js, controller, chunk);
    if (is_err(queued)) {
      fetch_body_fail(js, body, controller, queued);
      return;
    }
  }
}

static ant_value_t fetch_response_body_pull(ant_params_t) {
  fetch_body_t *body = js_get_native(js_get_slot(call_func, SLOT_DATA), FETCH_BODY_NATIVE_TAG);
  if (body && nargs > 0) fetch_body_pump(js, body, args[0]);
  return Ant_Value_Undefined;
}

static ant_value_t fetch_body_stream_create(ant_t *js, fetch_request_t *req, ant_content_encoding_t encoding) {
  fetch_body_t *body = calloc(1, sizeof(*body));
  if (!body) return Ant_Error_CreateOutOfMemory(js);

  body->decoder = Ant_ContentDecoder_Create(encoding);
  if (!body->decoder) {
    free(body);
    return Ant_Error_CreateOutOfMemory(js);
  }

  body->req = req;
  req->body_holder = Ant_Object_CreateBare(js);
  js_set_native(req->body_holder, body, FETCH_BODY_NATIVE_TAG);
  js_set_finalizer(req->body_holder, fetch_body_finalize);

  return rs_create_stream(
    js, js_heavy_mkfun(js, fetch_response_body_pull, req->body_holder),
    req->body_cancel, FETCH_BODY_HIGH_WATER_CHUNKS
  );
}

static ant_value_t fetch_response_body_cancel(ant_params_t) {
  fetch_request_t *req = (fetch_request_t *)js_get_native(call_func, FETCH_REQUEST_NATIVE_TAG);
  if (!req) return Ant_Value_Undefined;

  fetch_body_t *body = fetch_body_of(req);
  if (body) fetch_body_release(body);
  if (req->http_req) ant_http_request_cancel(req->http_req);
  return Ant_Value_Undefined;
}

static void fetch_http_on_response(ant_http_request_t *http_req, const ant_http_response_t *resp, void *user_data) {
  fetch_request_t *req = (fetch_request_t *)user_data;
  
  ant_t *js = req->js;
  request_data_t *request = request_get_data(req->request_obj);
  
  ant_value_t headers = 0;
  ant_value_t step = 0;
  ant_value_t stream = 0;
  ant_value_t response = 0;
  
  char *url = NULL;
  if (req->aborted) return;
  if (!request) {
    fetch_reject(req, fetch_type_error(js, "Invalid Request object"));
    ant_http_request_cancel(http_req);
    return;
  }

  url = fetch_build_request_url(request);
  ant_inspector_network_response(
    req->network_request_id, url,
    resp->status, resp->status_text,
    fetch_response_mime_type(resp),
    "Fetch", resp->headers
  );
  
  free(url);
  url = NULL;

  if (fetch_is_redirect_status(resp->status)) {
    const char *location = fetch_find_header_value(resp->headers, "location");
    const char *redirect_mode = request->redirect ? request->redirect : "follow";
    
    if (location && location[0] != '\0' && strcmp(redirect_mode, "error") == 0) {
      fetch_reject(req, fetch_type_error(js, "fetch failed: redirect mode is set to error"));
      ant_http_request_cancel(http_req);
      return;
    }
    
    if (strcmp(redirect_mode, "follow") == 0) {
    step = fetch_prepare_redirect(req, resp);
    
    if (is_err(step)) {
      fetch_reject(req, step);
      ant_http_request_cancel(http_req);
      return;
    }
    
    if (req->restart_pending) {
      ant_http_request_cancel(http_req);
      return;
    }}
  }

  headers = fetch_headers_from_http(js, resp->headers);
  if (is_err(headers)) {
    fetch_reject(req, headers);
    ant_http_request_cancel(http_req);
    return;
  }

  ant_content_encoding_t encoding = req->lazy_body
    ? Ant_ContentDecoder_EncodingOf(fetch_find_header_value(resp->headers, "content-encoding"))
    : ANT_CONTENT_ENCODING_NONE;

  req->body_cancel = js_heavy_mkfun_native(js, fetch_response_body_cancel, req, FETCH_REQUEST_NATIVE_TAG);
  stream = encoding == ANT_CONTENT_ENCODING_NONE
    ? rs_create_stream(js, Ant_Value_Undefined, req->body_cancel, 1.0)
    : fetch_body_stream_create(js, req, encoding);

  if (is_err(stream)) {
    fetch_reject(req, stream);
    ant_http_request_cancel(http_req);
    return;
  }

  req->body_stream = stream;
  url = fetch_build_request_url(request_get_data(req->request_obj));
  response = response_create_fetched(js, &(response_fetched_init_t){
    .status = resp->status,
    .status_text = resp->status_text,
    .url = url,
    .url_list_size = req->redirect_count + 1,
    .headers = headers,
    .body_stream = stream,
  });
  
  free(url);

  if (is_err(response)) {
    fetch_reject(req, response);
    ant_http_request_cancel(http_req);
    return;
  }

  fetch_resolve(req, response);
}

static void fetch_body_receive(
  fetch_request_t *req, fetch_body_t *body, ant_value_t controller, const uint8_t *chunk, size_t len
) {
  ant_t *js = req->js;
  if (!body->decoder) return;
  if (Ant_ContentDecoder_Push(body->decoder, chunk, len)) fetch_body_pump(js, body, controller);
  else fetch_body_fail(js, body, controller, Ant_Error_CreateOutOfMemory(js));
}

static void fetch_http_on_body(ant_http_request_t *http_req, const uint8_t *chunk, size_t len, void *user_data) {
  fetch_request_t *req = (fetch_request_t *)user_data;
  ant_t *js = req->js;
  
  ant_value_t stream = 0;
  ant_value_t controller = 0;
  ant_value_t value = 0;
  ant_value_t step = 0;

  if (req->aborted || !is_object_type(req->response_obj)) return;
  req->network_encoded_length += len;

  ant_inspector_network_append_response_body(req->network_request_id, chunk, len);

  stream = req->body_stream;
  if (!rs_is_stream(stream)) return;

  controller = rs_stream_controller(js, stream);
  fetch_body_t *body = fetch_body_of(req);
  if (body) {
    fetch_body_receive(req, body, controller, chunk, len);
    return;
  }

  value = fetch_create_chunk(js, chunk, len);
  if (is_err(value)) {
    fetch_error_response_body(req, value);
    ant_http_request_cancel(http_req);
    return;
  }

  step = rs_controller_enqueue(js, controller, value);
  if (is_err(step)) {
    fetch_error_response_body(req, step);
    ant_http_request_cancel(http_req);
  }
}

static ant_value_t fetch_transport_reason(fetch_request_t *req, ant_http_result_t result, int error_code, const char *error_message) {
  if (result == ANT_HTTP_RESULT_ABORTED && req->aborted) {
    ant_value_t signal = request_get_signal(req->js, req->request_obj);
    return abort_signal_get_reason(signal);
  }

  return fetch_network_error(req, error_code, error_message);
}

static char *fetch_data_url_content_type(const char *url) {
  const char *header = url + 5;
  const char *comma = strchr(header, ',');
  const char *base64 = NULL;
  size_t len = 0;

  if (!comma) return strdup("text/plain;charset=US-ASCII");
  base64 = strstr(header, ";base64");
  len = base64 && base64 < comma ? (size_t)(base64 - header) : (size_t)(comma - header);
  if (len == 0) return strdup("text/plain;charset=US-ASCII");
  
  return strndup(header, len);
}

static bool fetch_handle_data_url(fetch_request_t *req) {
  ant_t *js = req->js;
  request_data_t *request = request_get_data(req->request_obj);
  
  char *url = fetch_build_request_url(request);
  size_t len = 0;
  char *body = NULL;
  char *content_type = NULL;
  
  ant_value_t headers = 0;
  ant_value_t response = 0;

  if (!url || !esm_is_data_url(url)) {
    free(url);
    return false;
  }

  body = esm_parse_data_url(url, &len);
  content_type = fetch_data_url_content_type(url);
  headers = headers_create_empty(js);

  if (!body || !content_type || is_err(headers)) {
    free(url);
    free(body);
    free(content_type);
    fetch_reject(req, fetch_type_error(js, "Failed to decode data URL"));
    fetch_request_release(req);
    return true;
  }

  headers_set_literal(headers, "content-type", content_type);
  response = response_create_fetched(js, &(response_fetched_init_t){
    .status = 200,
    .status_text = "OK",
    .url = url,
    .url_list_size = 1,
    .headers = headers,
    .body = (const uint8_t *)body,
    .body_len = len,
    .body_type = content_type,
  });

  free(url);
  free(body);
  free(content_type);

  if (is_err(response)) {
    fetch_reject(req, response);
  } else fetch_resolve(req, response);

  fetch_request_release(req);
  return true;
}

static bool fetch_handle_blob_url(fetch_request_t *req) {
  ant_t *js = req->js;
  request_data_t *request = request_get_data(req->request_obj);
  char *url = fetch_build_request_url(request);

  if (!url || strncmp(url, "blob:", 5) != 0) {
    free(url);
    return false;
  }

  ant_value_t blob = url_resolve_object_url(js, url);
  blob_data_t *data = blob_is_blob(js, blob) ? blob_get_data(blob) : NULL;
  
  if (!data) {
    free(url);
    fetch_reject(req, fetch_type_error(js, "Failed to fetch blob URL"));
    fetch_request_release(req);
    return true;
  }

  ant_value_t headers = headers_create_empty(js);
  const char *content_type = data->type && *data->type ? data->type : NULL;
  if (content_type) headers_set_literal(headers, "content-type", content_type);
  
  ant_value_t response = response_create_fetched(js, &(response_fetched_init_t){
    .status = 200,
    .status_text = "OK",
    .url = url,
    .url_list_size = 1,
    .headers = headers,
    .body = data->data,
    .body_len = data->size,
    .body_type = content_type,
  });
  free(url);

  if (is_err(response)) fetch_reject(req, response);
  else fetch_resolve(req, response);

  fetch_request_release(req);
  return true;
}

static ant_value_t fetch_upload_on_reject(ant_params_t) {
  fetch_request_t *req = (fetch_request_t *)js_get_native(call_func, FETCH_REQUEST_NATIVE_TAG);
  ant_value_t reason = (nargs > 0) ? args[0] : Ant_Value_Undefined;

  if (!req) return Ant_Value_Undefined;
  req->upload_read_promise = Ant_Value_Undefined;

  if (!req->aborted) {
    if (req->http_req) ant_http_request_cancel(req->http_req);
    fetch_reject(req, reason);
    if (!req->http_req) fetch_request_release(req);
  }

  fetch_request_release(req);
  return Ant_Value_Undefined;
}

static void fetch_upload_schedule_next_read(fetch_request_t *req);
static ant_value_t fetch_upload_on_read(ant_params_t) {
  fetch_request_t *req = (fetch_request_t *)js_get_native(call_func, FETCH_REQUEST_NATIVE_TAG);
  
  ant_value_t result = (nargs > 0) ? args[0] : Ant_Value_Undefined;
  ant_value_t done = 0;
  ant_value_t value = 0;
  
  const uint8_t *chunk = NULL;
  size_t chunk_len = 0;
  int rc = 0;

  if (!req) return Ant_Value_Undefined;
  req->upload_read_promise = Ant_Value_Undefined;

  if (req->aborted || !req->http_req) {
    fetch_request_release(req);
    return Ant_Value_Undefined;
  }

  done = js_get(js, result, "done");
  value = js_get(js, result, "value");
  if (done == Ant_Value_True) {
    ant_http_request_end(req->http_req);
    fetch_request_release(req);
    return Ant_Value_Undefined;
  }

  if (!fetch_get_upload_chunk(value, &chunk, &chunk_len)) {
    GC_ROOT_SAVE(root_mark, js);
    ant_value_t reason = Ant_Error_Create(js, JS_ERR_TYPE, "fetch request body stream chunk must be a Uint8Array");

    GC_ROOT_PIN(js, reason);
    ant_http_request_cancel(req->http_req);

    fetch_reject(req, reason);
    fetch_request_release(req);
    GC_ROOT_RESTORE(js, root_mark);

    return Ant_Value_Undefined;
  }

  rc = ant_http_request_write(req->http_req, chunk, chunk_len);
  if (rc != 0) {
    GC_ROOT_SAVE(root_mark, js);
    ant_value_t reason = fetch_network_error(req, rc, NULL);

    GC_ROOT_PIN(js, reason);
    ant_http_request_cancel(req->http_req);

    fetch_reject(req, reason);
    fetch_request_release(req);
    GC_ROOT_RESTORE(js, root_mark);

    return Ant_Value_Undefined;
  }

  fetch_upload_schedule_next_read(req);
  fetch_request_release(req);

  return Ant_Value_Undefined;
}

static void fetch_upload_schedule_next_read(fetch_request_t *req) {
  ant_t *js = req->js;
  
  ant_value_t next_p = 0;
  ant_value_t fulfill = 0;
  ant_value_t reject = 0;

  if (!req || !is_object_type(req->upload_reader)) return;
  next_p = rs_default_reader_read(js, req->upload_reader);
  req->upload_read_promise = next_p;
  
  fulfill = js_heavy_mkfun_native(js, fetch_upload_on_read, req, FETCH_REQUEST_NATIVE_TAG);
  reject = js_heavy_mkfun_native(js, fetch_upload_on_reject, req, FETCH_REQUEST_NATIVE_TAG);
  
  req->refs++;
  Ant_Promise_Observe(js, next_p, fulfill, reject);
}

static void fetch_start_upload(fetch_request_t *req) {
  ant_t *js = req->js;

  ant_value_t stream = js_get_slot(req->request_obj, SLOT_REQUEST_BODY_STREAM);
  if (!rs_is_stream(stream)) return;
  ant_value_t reader = rs_reader_create(js, stream, Ant_Value_Undefined);

  if (is_err(reader)) {
    GC_ROOT_SAVE(root_mark, js);
    ant_value_t reason = js_take_thrown(js, reader);
    GC_ROOT_PIN(js, reason);

    if (req->http_req) ant_http_request_cancel(req->http_req);
    fetch_reject(req, reason);

    if (!req->http_req) fetch_request_release(req);
    GC_ROOT_RESTORE(js, root_mark);

    return;
  }

  req->upload_reader = reader;
  fetch_upload_schedule_next_read(req);
}

static void fetch_http_on_complete(
  ant_http_request_t *http_req, ant_http_result_t result,
  int error_code, const char *error_message, void *user_data
) {
  fetch_request_t *req = (fetch_request_t *)user_data;
  
  ant_t *js = req->js;
  ant_value_t stream = 0;
  ant_value_t controller = 0;
  ant_value_t reason = 0;
  req->http_req = NULL;

  if (req->restart_pending) {
    ant_inspector_network_finish(req->network_request_id, req->network_encoded_length);
    req->network_request_id = 0;
    req->network_encoded_length = 0;
    req->restart_pending = false;
    fetch_start_http(req);
    return;
  }

  if (result != ANT_HTTP_RESULT_OK || error_code != 0) {
    ant_inspector_network_fail(
      req->network_request_id,
      error_message ? error_message : "fetch failed",
      result == ANT_HTTP_RESULT_ABORTED,
      "Fetch"
    );
    
    reason = fetch_transport_reason(req, result, error_code, error_message);
    if (is_object_type(req->response_obj)) fetch_error_response_body(req, reason);
    else fetch_reject(req, reason);
    
    fetch_request_release(req);
    return;
  }

  if (is_object_type(req->response_obj)) {
    fetch_body_t *body = fetch_body_of(req);
    stream = req->body_stream;
    if (rs_is_stream(stream)) {
      controller = rs_stream_controller(js, stream);
      if (!body) rs_controller_close(js, controller);
      else if (body->decoder) {
        Ant_ContentDecoder_End(body->decoder);
        fetch_body_pump(js, body, controller);
      }
    }
  } else fetch_reject(req, fetch_type_error(js, "fetch completed without a response"));

  ant_inspector_network_finish(req->network_request_id, req->network_encoded_length);
  fetch_request_release(req);
}

void fetch_start_http(fetch_request_t *req) {
  request_data_t *request = request_get_data(req->request_obj);
  
  ant_http_request_options_t options = {0};
  ant_http_header_t *headers = NULL;
  
  char *url = NULL;
  int rc = 0;

  if (!request) {
    fetch_reject(req, fetch_type_error(req->js, "Invalid Request object"));
    fetch_request_release(req);
    return;
  }

  url = fetch_build_request_url(request);
  if (!url) {
    fetch_reject(req, fetch_type_error(req->js, "Invalid request URL"));
    fetch_request_release(req);
    return;
  }

  if (esm_is_data_url(url)) {
    free(url);
    fetch_handle_data_url(req);
    return;
  }
  
  if (strncmp(url, "blob:", 5) == 0) {
    free(url);
    fetch_handle_blob_url(req);
    return;
  }
  
  if (!fetch_is_http_url(url)) {
    free(url);
    fetch_reject(req, fetch_type_error(req->js, "fetch only supports http:, https:, data:, and blob: URLs"));
    fetch_request_release(req);
    return;
  }

  const char *header_error = NULL;
  headers = fetch_build_http_headers(req->request_obj, &header_error);
  if (!headers) {
    free(url);
    fetch_reject(req, fetch_type_error(req->js, header_error ? header_error : "out of memory"));
    fetch_request_release(req);
    return;
  }

  options.method = request->method;
  options.url = url;
  options.headers = headers;
  options.body = request->body_data;
  options.body_len = request->body_size;
  options.chunked_body = request->body_is_stream;
  
  if (!req->js->http_pool) req->js->http_pool = ant_http_pool_create(req->js->loop);
  options.pool = req->js->http_pool;
  
  req->network_encoded_length = 0;
  req->network_request_id = ant_inspector_network_request(
    request->method, url,
    "Fetch", "Fetch",
    request->has_body && !request->body_is_stream && request->body_data && request->body_size > 0,
    headers
  );
  
  if (request->has_body && !request->body_is_stream && request->body_data && request->body_size > 0)
    ant_inspector_network_set_request_body(req->network_request_id, request->body_data, request->body_size);

  req->lazy_body = req->network_request_id == 0;
  options.raw_body = req->lazy_body;

  rc = ant_http_request_start(
    req->js->loop, &options,
    fetch_http_on_response, fetch_http_on_body, fetch_http_on_complete,
    req, &req->http_req
  );

  ant_http_headers_free(headers);
  free(url);

  if (rc != 0) {
    ant_inspector_network_fail(req->network_request_id, uv_strerror(rc), false, "Fetch");
    fetch_reject(req, fetch_network_error(req, rc, NULL));
    fetch_request_release(req);
    return;
  }

  if (request->body_is_stream) fetch_start_upload(req);
}

static ant_value_t fetch_abort_listener(ant_params_t) {
  fetch_request_t *req = (fetch_request_t *)js_get_native(call_func, FETCH_REQUEST_NATIVE_TAG);
  ant_value_t signal = 0;
  ant_value_t reason = 0;

  if (!req || req->aborted) return Ant_Value_Undefined;
  req->aborted = true;
  signal = request_get_signal(js, req->request_obj);
  reason = abort_signal_get_reason(signal);

  if (req->http_req) ant_http_request_cancel(req->http_req);
  fetch_reject(req, reason);
  if (!req->http_req) fetch_request_release(req);

  return Ant_Value_Undefined;
}

ant_value_t ant_fetch(ant_params_t) {
  ant_value_t input = (nargs >= 1) ? args[0] : Ant_Value_Undefined;
  ant_value_t init = (nargs >= 2) ? args[1] : Ant_Value_Undefined;
  
  ant_value_t promise = js_mkpromise(js);
  ant_value_t request_obj = 0;
  
  request_data_t *request = NULL;
  fetch_request_t *req = NULL;
  ant_value_t signal = 0;

  request_obj = request_create_from_input_init(js, input, init);
  if (is_err(request_obj)) {
    js_reject_promise(js, promise, request_obj);
    return promise;
  }

  request = request_get_data(request_obj);
  if (!request) {
    js_reject_promise(js, promise, fetch_type_error(js, "Invalid Request object"));
    return promise;
  }

  req = calloc(1, sizeof(fetch_request_t));
  if (!req) {
    js_reject_promise(js, promise, fetch_type_error(js, "out of memory"));
    return promise;
  }

  req->js = js;
  req->promise = promise;
  req->request_obj = request_obj;
  req->response_obj = Ant_Value_Undefined;
  req->abort_listener = Ant_Value_Undefined;
  req->body_cancel = Ant_Value_Undefined;
  req->body_holder = Ant_Value_Undefined;
  req->body_stream = Ant_Value_Undefined;
  req->upload_reader = Ant_Value_Undefined;
  req->upload_read_promise = Ant_Value_Undefined;
  req->refs = 1;
  Ant_List_Insert(&js->fetch_requests, req);

  signal = request_get_signal(js, request_obj);
  if (abort_signal_is_signal(signal)) {
    if (abort_signal_is_aborted(signal)) {
      fetch_reject(req, abort_signal_get_reason(signal));
      fetch_request_release(req);
      return promise;
    }
    
    req->abort_listener = js_heavy_mkfun_native(js, fetch_abort_listener, req, FETCH_REQUEST_NATIVE_TAG);
    abort_signal_add_listener(js, signal, req->abort_listener);
  }

  if (request->has_body) request->body_used = true;
  fetch_start_http(req);
  return promise;
}

void init_fetch_module(ant_t *js) {
  js_set(js, js->global, "fetch", Ant_Function_CreateEx(ant_fetch, 1, CFUNC_HAS_PROTOTYPE));
}

void cleanup_fetch_module(ant_t *js) {
  for (fetch_request_t *req = js->fetch_requests; req; req = req->next) {
    req->restart_pending = false;
    if (req->http_req) ant_http_request_abort(req->http_req);
  }
}

int has_pending_fetches(ant_t *js) {
  return js->fetch_requests != NULL;
}

void gc_mark_fetch(ant_t *js, gc_mark_fn mark) {
  for (fetch_request_t *req = js->fetch_requests; req; req = req->next) {
    mark(js, req->promise);
    mark(js, req->request_obj);
    mark(js, req->response_obj);
    mark(js, req->abort_listener);
    mark(js, req->body_cancel);
    mark(js, req->body_holder);
    mark(js, req->body_stream);
    mark(js, req->upload_reader);
    mark(js, req->upload_read_promise);
  }
}
