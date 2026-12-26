#include <compat.h> // IWYU pragma: keep

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ant.h"
#include "cfunc.h"
#include "errors.h"
#include "internal.h"
#include "silver/call.h"
#include "ptr.h"

#include "http/http1_parser.h"
#include "modules/buffer.h"
#include "modules/async_context.h"
#include "modules/http_parser.h"
#include "modules/net.h"
#include "modules/stream.h"
#include "modules/tls.h"

static constexpr uint32_t HTTP_REQUEST_PARSER_NATIVE_TAG = Ant_NativeTag("HRQP");

static ant_value_t http_parser_make_buffer(ant_t *js, const uint8_t *data, size_t len) {
  ArrayBufferData *ab = create_array_buffer_data(js, len);
  if (!ab) return Ant_Error_CreateOutOfMemory(js);
  if (len > 0 && data) memcpy(ab->data, data, len);
  return create_typed_array(js, TYPED_ARRAY_UINT8, ab, 0, len, js->builtins.buffer_proto);
}

static ant_value_t http_parser_make_error(
  ant_t *js, const char *message, const char *code, size_t bytes_parsed
) {
  ant_value_t props = Ant_Object_CreateBare(js);
  if (code) js_set(js, props, "code", js_mkstr(js, code, strlen(code)));
  js_set(js, props, "bytesParsed", Ant_Value_FromNumber((double)bytes_parsed));
  return js_mkerr_props(js, JS_ERR_SYNTAX, props, "%s", message ? message : "Invalid HTTP request");
}

static ant_value_t http_parser_raw_headers_array(ant_t *js, const ant_http1_parsed_request_t *parsed) {
  ant_value_t raw_headers = Ant_Array_Create(js);
  const ant_http_header_t *hdr = NULL;

  for (hdr = parsed->headers; hdr; hdr = hdr->next) {
    js_arr_push(js, raw_headers, js_mkstr(js, hdr->name, strlen(hdr->name)));
    js_arr_push(js, raw_headers, js_mkstr(js, hdr->value, strlen(hdr->value)));
  }

  return raw_headers;
}

static inline void http_parser_add_field(ant_t *js, ant_value_t obj, const char *name, ant_value_t value) {
  if (!is_err(value)) mkprop_append_fast(js, obj, name, strlen(name), value);
}

static ant_value_t http_parser_head_object(ant_t *js, const ant_http1_parsed_request_t *parsed) {
  const char version[3] = {(char)('0' + parsed->http_major), '.', (char)('0' + parsed->http_minor)};
  ant_value_t out = Ant_Object_CreateBare(js);
  if (is_err(out)) return out;

  http_parser_add_field(js, out, "method", js_mkstr(js, parsed->method, strlen(parsed->method)));
  http_parser_add_field(js, out, "target", js_mkstr(js, parsed->target, strlen(parsed->target)));
  http_parser_add_field(js, out, "host", parsed->host ? js_mkstr(js, parsed->host, strlen(parsed->host)) : Ant_Value_Null);
  http_parser_add_field(js, out, "rawHeaders", http_parser_raw_headers_array(js, parsed));
  http_parser_add_field(js, out, "keepAlive", Ant_Value_FromBool(parsed->keep_alive));
  http_parser_add_field(js, out, "upgrade", Ant_Value_FromBool(parsed->upgrade));
  http_parser_add_field(js, out, "httpVersionMajor", Ant_Value_FromNumber((double)parsed->http_major));
  http_parser_add_field(js, out, "httpVersionMinor", Ant_Value_FromNumber((double)parsed->http_minor));
  http_parser_add_field(js, out, "httpVersion", js_mkstr(js, version, sizeof(version)));

  return out;
}

static bool http_parser_input_bytes(ant_t *js, ant_value_t input, const uint8_t **bytes, size_t *len, ant_value_t *err) {
  if (buffer_source_get_bytes(js, input, bytes, len)) return true;

  ant_value_t str_value = js_tostring_val(js, input);
  if (is_err(str_value)) {
    *err = str_value;
    return false;
  }

  const char *str = js_getstr(js, str_value, len);
  if (!str) {
    *err = js_mkerr_typed(js, JS_ERR_TYPE, "HTTP parser input must be string or buffer-like");
    return false;
  }

  *bytes = (const uint8_t *)str;
  return true;
}

static ant_value_t js_http_parser_parse_request(ant_params_t) {
  ant_http1_parsed_request_t parsed = {0};
  
  const char *error_reason = NULL;
  const char *error_code = NULL;
  const uint8_t *bytes = NULL;
  
  size_t len = 0;
  ant_value_t err = Ant_Value_Undefined;

  if (nargs < 1) return js_mkerr_typed(js, JS_ERR_TYPE, "parseRequest requires 1 argument");
  if (!http_parser_input_bytes(js, args[0], &bytes, &len, &err)) return err;

  size_t max_header_size = 0;
  if (nargs > 1 && vtype(args[1]) == kTypeNumber && Ant_Value_AsNumberUnchecked(args[1]) >= 1)
    max_header_size = (size_t)Ant_Value_AsNumberUnchecked(args[1]);

  ant_http1_parse_result_t result = ant_http1_parse_request(
    (const char *)bytes, len, max_header_size, 
    &parsed, &error_reason, &error_code
  );
  
  if (result == ANT_HTTP1_PARSE_INCOMPLETE) return Ant_Value_Null;
  if (result == ANT_HTTP1_PARSE_ERROR) return http_parser_make_error(js, error_reason, error_code, parsed.consumed_len);

  ant_value_t body = http_parser_make_buffer(js, parsed.body, parsed.body_len);
  if (is_err(body)) {
    ant_http1_free_parsed_request(&parsed);
    return body;
  }

  ant_value_t out = http_parser_head_object(js, &parsed);
  js_set(js, out, "body", body);
  js_set(js, out, "bodyLength", Ant_Value_FromNumber((double)parsed.body_len));
  js_set(js, out, "consumed", Ant_Value_FromNumber((double)parsed.consumed_len));

  ant_http1_free_parsed_request(&parsed);
  return out;
}

static void http_request_parser_free(ant_value_t value) {
  ant_http1_conn_parser_t *cp = js_get_native(value, HTTP_REQUEST_PARSER_NATIVE_TAG);
  if (!cp) return;
  ant_http1_conn_parser_free(cp);
  free(cp);
  js_clear_native(value, HTTP_REQUEST_PARSER_NATIVE_TAG);
}

static void http_request_parser_finalize(ant_t *js, ant_object_t *obj) {
  http_request_parser_free(js_obj_from_ptr(obj));
}

static ant_value_t js_http_parser_create_request_parser(ant_params_t) {
  ant_http1_conn_parser_t *cp = malloc(sizeof(*cp));
  if (!cp) return Ant_Error_CreateOutOfMemory(js);

  ant_http1_conn_parser_init(cp);
  if (nargs > 0 && vtype(args[0]) == kTypeNumber && Ant_Value_AsNumberUnchecked(args[0]) >= 1)
    cp->ctx.header_limit = (size_t)Ant_Value_AsNumberUnchecked(args[0]);
  if (nargs > 1 && vtype(args[1]) == kTypeNumber && Ant_Value_AsNumberUnchecked(args[1]) >= 1)
    cp->ctx.header_count_limit = (size_t)Ant_Value_AsNumberUnchecked(args[1]);

  ant_value_t obj = Ant_Object_CreateBare(js);
  js_set_native(obj, cp, HTTP_REQUEST_PARSER_NATIVE_TAG);
  Ant_AsyncContext_Attach(js, obj);
  js_set_finalizer(obj, http_request_parser_finalize);
  
  return obj;
}

static ant_value_t js_http_parser_feed_request_parser(ant_params_t) {
  ant_http1_conn_parser_t *cp = nargs > 0 ? js_get_native(args[0], HTTP_REQUEST_PARSER_NATIVE_TAG) : NULL;
  if (!cp) return js_mkerr_typed(js, JS_ERR_TYPE, "Invalid HTTP request parser");

  const uint8_t *bytes = NULL;
  size_t len = 0;
  ant_value_t err = Ant_Value_Undefined;
  if (!http_parser_input_bytes(js, nargs > 1 ? args[1] : Ant_Value_Undefined, &bytes, &len, &err)) return err;

  ant_http1_parsed_request_t head;
  size_t consumed = 0;
  ant_http1_parse_result_t result = ant_http1_conn_parser_feed(cp, (const char *)bytes, len, &head, &consumed);

  if (result == ANT_HTTP1_PARSE_ERROR) {
    ant_http1_free_parsed_request(&head);
    bool overflow = cp->ctx.header_overflow;
    bool extensions = cp->ctx.chunk_extension_overflow;
    return http_parser_make_error(
      js, overflow ? "Header overflow" : extensions ? "Chunk extensions overflow" : llhttp_get_error_reason(&cp->parser),
      overflow ? "HPE_HEADER_OVERFLOW" : extensions ? "HPE_CHUNK_EXTENSIONS_OVERFLOW" : llhttp_errno_name(llhttp_get_errno(&cp->parser)), consumed
    );
  }

  ant_value_t out = Ant_Object_CreateBare(js);
  if (is_err(out)) {
    if (head.method) ant_http1_free_parsed_request(&head);
    return out;
  }

  http_parser_add_field(js, out, "consumed", Ant_Value_FromNumber((double)consumed));
  http_parser_add_field(js, out, "complete", Ant_Value_FromBool(result == ANT_HTTP1_PARSE_OK));

  if (head.method) {
    http_parser_add_field(js, out, "head", http_parser_head_object(js, &head));
    ant_http1_free_parsed_request(&head);
  } else if (cp->ctx.message_begun && !cp->ctx.headers_complete) http_parser_add_field(js, out, "begun", Ant_Value_True);

  if (cp->ctx.body_span) {
    size_t start = (size_t)((const uint8_t *)cp->ctx.body_span - bytes);
    http_parser_add_field(js, out, "bodyStart", Ant_Value_FromNumber((double)start));
    http_parser_add_field(js, out, "bodyEnd", Ant_Value_FromNumber((double)(start + cp->ctx.body_span_len)));
  } else if (cp->ctx.body.len > 0) {
    ant_value_t body = http_parser_make_buffer(js, (const uint8_t *)cp->ctx.body.data, cp->ctx.body.len);
    if (is_err(body)) return body;
    http_parser_add_field(js, out, "body", body);
  }

  return out;
}

static ant_value_t js_http_parser_free_request_parser(ant_params_t) {
  if (nargs > 0 && js_check_native_tag(args[0], HTTP_REQUEST_PARSER_NATIVE_TAG)) {
    if (js->async_resources) js_set_slot(args[0], SLOT_ASYNC_CONTEXT, Ant_Value_Undefined);
    http_request_parser_free(args[0]);
  }
  return Ant_Value_Undefined;
}

static ant_value_t js_http_parser_attach_raw_reader(ant_params_t) {
  if (nargs < 2 || !is_callable(args[1])) return Ant_Value_False;
  if (!net_is_socket(args[0]) && !tls_is_socket(args[0])) return Ant_Value_False;
  return Ant_Value_FromBool(stream_set_raw_reader(js, args[0], args[1]));
}

static ant_value_t js_http_parser_set_raw_paused(ant_params_t) {
  if (nargs < 2) return Ant_Value_Undefined;
  bool paused = js_truthy(js, args[1]);
  stream_set_raw_paused(args[0], paused);
  if (!net_socket_set_raw_paused(args[0], paused))
    tls_socket_set_raw_paused(args[0], paused);
  return Ant_Value_Undefined;
}

static ant_value_t js_http_parser_detach_raw_reader(ant_params_t) {
  if (nargs < 1) return Ant_Value_Undefined;
  ant_value_t extra = nargs > 1 ? args[1] : Ant_Value_Undefined;
  ant_value_t res = stream_detach_raw_reader(js, args[0], extra);
  if (is_err(res)) return res;
  bool pause = res == Ant_Value_False;
  if (!net_socket_set_raw_paused(args[0], pause))
    tls_socket_set_raw_paused(args[0], pause);
  return Ant_Value_Undefined;
}

static inline ant_value_t http_parser_context(ant_t *js, ant_value_t parser) {
  if (__builtin_expect(!js->async_resources, 1)) return Ant_Value_Undefined;
  return Ant_AsyncContext_Recorded(parser, Ant_Value_Undefined);
}

static ant_value_t js_http_parser_drain_request_parser(ant_params_t) {
  if (nargs < 3 || !js_check_native_tag(args[0], HTTP_REQUEST_PARSER_NATIVE_TAG) || !is_callable(args[1]))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Expected a request parser, callback and state");

  ant_value_t parser = args[0];
  ant_value_t state = args[2];
  if (js_get_slot(parser, SLOT_DATA) == Ant_Value_True) return Ant_Value_Undefined;
  js_set_slot(parser, SLOT_DATA, Ant_Value_True);

  GC_ROOT_SCOPE(mark, js);
  ant_value_t context = http_parser_context(js, parser);
  if (context != Ant_Value_Undefined) GC_ROOT_PIN(js, context);

  ant_async_scope_t scope;
  Ant_AsyncContext_EnterHost(js, &scope, context);
  sv_callback_t next = sv_callback_prepare(js, args[1], Ant_Value_Undefined);
  ant_value_t result;
  for (;;) {
    result = sv_callback_call(js->vm, js, &next, &state, 1);
    if (result != Ant_Value_True) break;
    js->async_context = context;
  }
  Ant_AsyncContext_LeaveHost(js, &scope);
  js_set_slot(parser, SLOT_DATA, Ant_Value_False);
  return result;
}

static ant_value_t js_http_parser_run_in_context(ant_params_t) {
  if (nargs < 2 || !is_callable(args[1])) return js_mkerr_typed(js, JS_ERR_TYPE, "Expected a request parser and callback");
  ant_value_t context = http_parser_context(js, args[0]);
  return Ant_AsyncContext_CallHost(
    js, context, args[1], Ant_Value_Undefined,
    nargs > 2 ? args + 2 : NULL, nargs > 2 ? nargs - 2 : 0
  );
}

ant_value_t internal_http_parser_library(ant_t *js) {
  ant_value_t lib = Ant_Object_CreateBare(js);
  js_set(js, lib, "parseRequest", Ant_Function_Create(js_http_parser_parse_request));
  js_set(js, lib, "createRequestParser", Ant_Function_Create(js_http_parser_create_request_parser));
  js_set(js, lib, "feedRequestParser", Ant_Function_Create(js_http_parser_feed_request_parser));
  js_set(js, lib, "drainRequestParser", Ant_Function_Create(js_http_parser_drain_request_parser));
  js_set(js, lib, "runInParserContext", Ant_Function_Create(js_http_parser_run_in_context));
  js_set(js, lib, "freeRequestParser", Ant_Function_Create(js_http_parser_free_request_parser));
  js_set(js, lib, "attachRawReader", Ant_Function_Create(js_http_parser_attach_raw_reader));
  js_set(js, lib, "setRawPaused", Ant_Function_Create(js_http_parser_set_raw_paused));
  js_set(js, lib, "detachRawReader", Ant_Function_Create(js_http_parser_detach_raw_reader));
  return lib;
}
