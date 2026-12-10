#include <compat.h> // IWYU pragma: keep

#include <stdlib.h>

#include "ant.h"
#include "cfunc.h"
#include "errors.h"
#include "internal.h"

#include "http/eventsource.h"
#include "streams/readable.h"
#include "modules/headers.h"
#include "modules/response.h"
#include "server_internal.h"

enum {
  SSE_DATA,
  SSE_EVENT,
  SSE_ID,
  SSE_RETRY,
  SSE_FIELD_COUNT,
};

static const char *const sse_field_names[SSE_FIELD_COUNT] = {
  [SSE_DATA] = "data",
  [SSE_EVENT] = "event",
  [SSE_ID] = "id",
  [SSE_RETRY] = "retry",
};

static inline ant_value_t sse_controller(ant_value_t call_func) {
  return js_get_slot(js_get_slot(call_func, SLOT_DATA), SLOT_DATA);
}

static ant_value_t sse_enqueue(ant_t *js, ant_value_t controller, char *data, size_t len) {
  if (!data) return Ant_Error_CreateOutOfMemory(js);

  ant_value_t chunk = server_make_chunk(js, data, len);
  free(data);

  if (is_err(chunk)) return chunk;
  return rs_controller_enqueue(js, controller, chunk);
}

static ant_value_t sse_send(ant_params_t) {
  ant_value_t controller = sse_controller(call_func);
  ant_value_t input = nargs > 0 ? args[0] : Ant_Value_Undefined;
  if (!is_object_type(controller)) return Ant_Value_Undefined;

  ant_value_t values[SSE_FIELD_COUNT];
  const char *text[SSE_FIELD_COUNT] = { [SSE_DATA] = "" };

  for (int i = 0; i < SSE_FIELD_COUNT; i++) {
    if (is_object_type(input)) values[i] = js_get(js, input, sse_field_names[i]);
    else values[i] = i == SSE_DATA ? input : Ant_Value_Undefined;
  }

  for (int i = 0; i < SSE_FIELD_COUNT; i++) {
    if (is_nullish(values[i])) continue;
    values[i] = js_tostring_val(js, values[i]);
    if (is_err(values[i])) return values[i];
    text[i] = js_getstr(js, values[i], NULL);
  }

  size_t len = 0;
  char *out = ant_sse_format_event(text[SSE_DATA], text[SSE_EVENT], text[SSE_ID], text[SSE_RETRY], &len);
  return sse_enqueue(js, controller, out, len);
}

static ant_value_t sse_comment(ant_params_t) {
  ant_value_t controller = sse_controller(call_func);
  if (!is_object_type(controller)) return Ant_Value_Undefined;

  ant_value_t text = nargs > 0 ? js_tostring_val(js, args[0]) : js_mkstr(js, "", 0);
  if (is_err(text)) return text;

  size_t len = 0;
  char *out = ant_sse_format_comment(js_getstr(js, text, NULL), &len);
  return sse_enqueue(js, controller, out, len);
}

static ant_value_t sse_close(ant_params_t) {
  ant_value_t source = js_get_slot(call_func, SLOT_DATA);
  ant_value_t controller = js_get_slot(source, SLOT_DATA);
  if (!is_object_type(controller)) return Ant_Value_Undefined;

  js_set_slot(source, SLOT_DATA, Ant_Value_Undefined);
  rs_controller_close(js, controller);
  return Ant_Value_Undefined;
}

ant_value_t server_event_source(ant_params_t) {
  ant_value_t stream = rs_create_stream(js, Ant_Value_Undefined, Ant_Value_Undefined, 1);
  if (is_err(stream)) return stream;

  ant_value_t controller = rs_stream_controller(js, stream);
  if (!is_object_type(controller))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Failed to create EventSource stream");

  ant_value_t headers = headers_create_empty(js);
  if (is_err(headers)) return headers;

  headers_append_literal(js, headers, "Content-Type", "text/event-stream");
  headers_append_literal(js, headers, "Cache-Control", "no-cache");
  headers_append_literal(js, headers, "Connection", "keep-alive");

  ant_value_t response = response_create_fetched(js, &(response_fetched_init_t){
    .status = 200,
    .status_text = "OK",
    .headers = headers,
    .body_stream = stream,
    .body_type = "text/event-stream",
  });

  if (is_err(response)) return response;

  ant_value_t source = Ant_Object_Create(js);
  js_set_slot_wb(js, source, SLOT_DATA, controller);

  js_set(js, source, "response", response);
  js_set(js, source, "send", Ant_Function_CreateWithData(js, sse_send, "send", 1, source));
  js_set(js, source, "comment", Ant_Function_CreateWithData(js, sse_comment, "comment", 1, source));
  js_set(js, source, "close", Ant_Function_CreateWithData(js, sse_close, "close", 0, source));

  return source;
}
