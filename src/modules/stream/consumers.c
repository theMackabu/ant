#include <string.h>

#include "ant.h"
#include "cfunc.h"
#include "errors.h"
#include "internal.h"
#include "tokens.h"
#include "gc/roots.h"

#include "modules/blob.h"
#include "modules/buffer.h"
#include "modules/iterator.h"
#include "modules/json.h"
#include "modules/stream.h"
#include "modules/textcodec.h"
#include "stream_internal.h"

static inline bool consumer_is_text(stream_consumer_t kind) {
  return kind == CONSUME_TEXT || kind == CONSUME_JSON;
}

static ant_value_t consumer_array_buffer(ant_t *js, ant_value_t chunks) {
  ant_offset_t count = js_arr_len(js, chunks);
  size_t length = 0;

  for (ant_offset_t i = 0; i < count; i++) {
    ant_value_t chunk = js_arr_get(js, chunks, i);
    TypedArrayData *view = buffer_get_typedarray_data(chunk);

    if (!view || view->type != TYPED_ARRAY_UINT8 || view->backing->is_shared || view->backing->resizable)
      return blob_collect_parts(js, chunks, false);

    if (!Ant_Buffer_ViewIsLive(view)) continue;

    if (view->byte_length > SIZE_MAX - length || length + view->byte_length > BUFFER_MAX_LENGTH)
      return js_mkerr_code(js, JS_ERR_RANGE, "ERR_BUFFER_TOO_LARGE", "Cannot create a Buffer larger than 4294967296 bytes");

    length += view->byte_length;
  }

  ant_value_t result = create_arraybuffer_copy(js, NULL, length);
  if (is_err(result) || !length) return result;

  uint8_t *dest = buffer_get_arraybuffer_data(result)->data;
  for (ant_offset_t i = 0; i < count; i++) {
    ant_value_t chunk = js_arr_get(js, chunks, i);
    TypedArrayData *view = buffer_get_typedarray_data(chunk);
    uint8_t *bytes;
    size_t len;

    if (!Ant_Buffer_GetViewBytes(view, &bytes, &len) || !len) continue;
    memcpy(dest, bytes, len);
    dest += len;
  }

  return result;
}

static ant_value_t consumer_binary_result(ant_t *js, stream_consumer_t kind, ant_value_t chunks) {
  if (kind == CONSUME_BLOB) return blob_collect_parts(js, chunks, true);

  GC_ROOT_SCOPE(mark, js);
  ant_value_t result = consumer_array_buffer(js, chunks);
  if (is_err(result) || kind == CONSUME_ARRAY_BUFFER) return result;
  GC_ROOT_PIN(js, result);

  ArrayBufferData *data = buffer_get_arraybuffer_data(result);
  ant_value_t proto = kind == CONSUME_BUFFER
    ? js->builtins.buffer_proto
    : js->builtins.typedarray_protos[TYPED_ARRAY_UINT8];

  return create_typed_array_with_buffer(
    js, TYPED_ARRAY_UINT8, data, 0, 
    data->length, proto, result, false
  );
}

static ant_value_t consumer_decode(ant_t *js, td_state_t *decoder, ant_value_t chunk) {
  if (vtype(chunk) == kTypeString) return chunk;

  const uint8_t *bytes = NULL;
  size_t len = 0;

  if (!is_undefined(chunk) && !buffer_source_get_bytes(js, chunk, &bytes, &len))
    return Ant_Error_CreateInvalidArgType(js, "input", "an instance of ArrayBuffer or ArrayBufferView", chunk);

  return td_decode(js, decoder, bytes, len, true);
}

static ant_value_t consumer_append(ant_t *js, stream_op_t *op, ant_value_t chunk) {
  GC_ROOT_SCOPE(mark, js);
  GC_ROOT_PIN(js, chunk);

  stream_consume_extra_t *extra = stream_op_extra(op, consume);
  ant_value_t output = op->consume.output;

  if (!consumer_is_text(extra->kind)) {
    js_arr_push(js, output, chunk);
    return Ant_Exception_Pending(js) ? Ant_Exception_Current(js) : Ant_Value_Undefined;
  }

  chunk = consumer_decode(js, &extra->decoder, chunk);
  if (is_err(chunk)) return chunk;

  ant_value_t text = do_string_op(js, TOK_PLUS, output, chunk);
  if (is_err(text)) return text;

  stream_op_store(js, op, &op->consume.output, text);
  return Ant_Value_Undefined;
}

static ant_value_t consumer_result(ant_t *js, stream_op_t *op) {
  stream_consume_extra_t *extra = stream_op_extra(op, consume);
  ant_value_t output = op->consume.output;

  if (!consumer_is_text(extra->kind)) return consumer_binary_result(js, extra->kind, output);

  GC_ROOT_SCOPE(mark, js);
  ant_value_t tail = td_decode(js, &extra->decoder, NULL, 0, false);
  if (is_err(tail)) return tail;

  ant_value_t text = do_string_op(js, TOK_PLUS, output, tail);
  if (is_err(text) || extra->kind == CONSUME_TEXT) return text;

  GC_ROOT_PIN(js, text);
  return json_parse_value(js, text);
}

static inline ant_value_t consumer_reject(ant_t *js, stream_op_t *op, ant_value_t error) {
  js_reject_promise(js, op->consume.promise, error);
  return Ant_Value_Undefined;
}

static ant_value_t consumer_on_reject(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  ant_value_t error = nargs > 0 ? args[0] : Ant_Value_Undefined;
  return consumer_reject(js, op, error);
}

static ant_value_t consumer_on_close(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  return consumer_reject(js, op, op->consume.output);
}

static ant_value_t consumer_close(ant_t *js, stream_op_t *op, ant_value_t error) {
  ant_value_t iterator = op->consume.iterator;
  error = Ant_Error_ConsumeMarker(js, error);
  stream_op_store(js, op, &op->consume.output, error);

  ant_value_t method = js_getprop_fallback(js, iterator, "return");
  if (!is_callable(method)) {
    if (is_err(method)) Ant_Error_ConsumeMarker(js, method);
    return consumer_reject(js, op, error);
  }

  GC_ROOT_SCOPE(mark, js);
  ant_value_t closed = stream_call(js, method, iterator, NULL, 0);
  if (is_err(closed)) {
    Ant_Error_ConsumeMarker(js, closed);
    return consumer_reject(js, op, error);
  }

  GC_ROOT_PIN(js, closed);
  ant_value_t done = js_heavy_mkfun(js, consumer_on_close, stream_op_value(op));
  Ant_Promise_Observe(js, closed, done, done);
  return Ant_Value_Undefined;
}

static ant_value_t consumer_next(ant_t *js, stream_consume_op_t *consume) {
  ant_value_t step = stream_call(js, consume->next, consume->iterator, NULL, 0);
  Ant_Promise_Observe(js, step, consume->on_step, consume->on_reject);
  return Ant_Value_Undefined;
}

static ant_value_t consumer_on_step(ant_params_t) {
  stream_op_t *op = stream_op_current(js, call_func);
  ant_value_t step = nargs > 0 ? args[0] : Ant_Value_Undefined;

  if (!is_object_type(step) && vtype(step) != kTypeBuiltin)
    return consumer_reject(js, op, Ant_Error_Create(js, JS_ERR_TYPE, "Iterator result is not an object"));

  ant_value_t done = js_getprop_fallback(js, step, "done");
  if (is_err(done)) return consumer_reject(js, op, done);

  if (js_truthy(js, done)) {
    ant_value_t result = consumer_result(js, op);
    if (is_err(result)) return consumer_reject(js, op, result);

    js_resolve_promise(js, op->consume.promise, result);
    return Ant_Value_Undefined;
  }

  ant_value_t chunk = js_getprop_fallback(js, step, "value");
  if (is_err(chunk)) return consumer_reject(js, op, chunk);

  ant_value_t appended = consumer_append(js, op, chunk);
  if (is_err(appended)) return consumer_close(js, op, appended);

  return consumer_next(js, &op->consume);
}

static ant_value_t consumer_start(ant_t *js, stream_op_t *op, ant_value_t source) {
  ant_value_t iterator = js_get_async_iterator(js, source);
  if (is_err(iterator)) return consumer_reject(js, op, iterator);
  stream_op_store(js, op, &op->consume.iterator, iterator);

  ant_value_t next = js_getprop_fallback(js, iterator, "next");
  if (is_err(next)) return consumer_reject(js, op, next);
  if (!is_callable(next))
    return consumer_reject(js, op, Ant_Error_Create(js, JS_ERR_TYPE, "iterator.next is not a function"));

  stream_op_store(js, op, &op->consume.next, next);
  return consumer_next(js, &op->consume);
}

static ant_value_t stream_consume(ant_native_params_t, stream_consumer_t kind) {
  GC_ROOT_SCOPE(mark, js);
  ant_value_t state;
  stream_op_t *op = stream_op_new(js, consume, &state);
  if (!op) return Ant_Error_CreateOutOfMemory(js);
  GC_ROOT_PIN(js, state);

  stream_consume_extra_t *extra = stream_op_extra(op, consume);
  extra->kind = kind;
  extra->decoder.encoding = TD_ENC_UTF8;

  stream_consume_op_t *consume = &op->consume;
  consume->promise = js_mkpromise(js);
  if (is_err(consume->promise)) return consume->promise;

  consume->output = consumer_is_text(kind) ? js_mkstr(js, "", 0) : Ant_Array_Create(js);
  consume->on_step = js_heavy_mkfun(js, consumer_on_step, state);
  consume->on_reject = js_heavy_mkfun(js, consumer_on_reject, state);
  stream_op_barrier(js, op);

  ant_value_t source = nargs > 0 ? args[0] : Ant_Value_Undefined;
  consumer_start(js, op, source);
  return consume->promise;
}

static inline ant_value_t js_consume_array_buffer(ant_params_t) {
  return stream_consume(js, args, nargs, CONSUME_ARRAY_BUFFER);
}

static inline ant_value_t js_consume_blob(ant_params_t) {
  return stream_consume(js, args, nargs, CONSUME_BLOB);
}

static inline ant_value_t js_consume_buffer(ant_params_t) {
  return stream_consume(js, args, nargs, CONSUME_BUFFER);
}

static inline ant_value_t js_consume_bytes(ant_params_t) {
  return stream_consume(js, args, nargs, CONSUME_BYTES);
}

static inline ant_value_t js_consume_text(ant_params_t) {
  return stream_consume(js, args, nargs, CONSUME_TEXT);
}

static inline ant_value_t js_consume_json(ant_params_t) {
  return stream_consume(js, args, nargs, CONSUME_JSON);
}

static const ant_cfunc_meta_t consumer_methods[] = {
  { js_consume_array_buffer, "arrayBuffer", 1, 0 },
  { js_consume_blob,         "blob",        1, 0 },
  { js_consume_buffer,       "buffer",      1, 0 },
  { js_consume_bytes,        "bytes",       1, 0 },
  { js_consume_text,         "text",        1, 0 },
  { js_consume_json,         "json",        1, 0 },
};

ant_value_t stream_consumers_library(ant_t *js) {
  GC_ROOT_SCOPE(mark, js);
  ant_value_t lib = Ant_Object_CreateBare(js);
  GC_ROOT_PIN(js, lib);

  js_define_methods(js, lib, consumer_methods, countof(consumer_methods), ANT_PROP_ATTR_DEFAULT);
  return lib;
}
