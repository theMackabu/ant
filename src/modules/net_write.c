#include <stdlib.h>
#include <string.h>
#include <uv.h>

#include "ant.h"
#include "cfunc.h"
#include "errors.h"
#include "internal.h"
#include "net_write.h"

#include "modules/async_context.h"
#include "modules/buffer.h"
#include "modules/events.h"
#include "modules/microtasks.h"
#include "modules/net.h"

struct net_write_callback_s {
  net_write_callback_t *next;
  ant_value_t callback;
  ant_value_t context;
  uint64_t after;
  bool first;
  bool empty;
};

static constexpr uint64_t NET_WAIT_FOR_SHUTDOWN = UINT64_MAX;

bool net_try_empty_write(ant_t *js, const net_write_queue_t *queue, ant_value_t chunk, ant_value_t callback) {
  if (queue->submitted != queue->completed) return false;
  if (!is_callable(callback)) return false;

  if (vtype(chunk) == kTypeString) {
    const ant_flat_string_t *str = ant_str_flat_ptr(chunk);
    if (!str || str->len) return false;
  } else {
    TypedArrayData *view = buffer_get_typedarray_data(chunk);
    if (!view || view->byte_length) return false;
  }

  queue_next_tick(js, callback);
  return true;
}

static ant_value_t net_check_buffer_encoding(ant_t *js, ant_value_t encoding) {
  if (is_undefined(encoding) || Ant_Buffer_IsEncoding(js, encoding)) return Ant_Value_Undefined;

  size_t len = 0;
  const char *name = js_getstr(js, encoding, &len);
  if (len == 6 && memcmp(name, "buffer", 6) == 0) return Ant_Value_Undefined;

  return Ant_Buffer_UnknownEncodingError(js, encoding);
}

ant_value_t net_parse_write_args(ant_native_params_t, bool ending, net_write_args_t *out) {
  ant_value_t chunk = nargs > 0 ? args[0] : Ant_Value_Undefined;
  ant_value_t encoding = nargs > 1 ? args[1] : Ant_Value_Undefined;

  *out = (net_write_args_t){ .callback = Ant_Value_Undefined, .ending = ending };

  if (ending && is_callable(chunk)) {
    out->callback = chunk;
    return Ant_Value_Undefined;
  }

  if (nargs > 1 && is_callable(encoding)) {
    out->callback = encoding;
    encoding = Ant_Value_Undefined;
  } else if (nargs > 2 && is_callable(args[2])) out->callback = args[2];

  if (ending && is_nullish(chunk)) return Ant_Value_Undefined;
  if (is_null(chunk))
    return js_mkerr_code(js, JS_ERR_TYPE, "ERR_STREAM_NULL_VALUES", "May not write null values to stream");

  if (encoding != Ant_Value_Undefined && !js_truthy(js, encoding)) encoding = Ant_Value_Undefined;
  if (encoding != Ant_Value_Undefined && vtype(encoding) != kTypeString)
    return Ant_Buffer_UnknownEncodingError(js, encoding);

  out->has_chunk = true;
  if (vtype(chunk) == kTypeString)
    return Ant_Buffer_EncodeString(js, chunk, encoding, &out->bytes, &out->len, &out->owned);

  if (buffer_source_get_bytes(js, chunk, &out->bytes, &out->len))
    return net_check_buffer_encoding(js, encoding);

  return Ant_Error_CreateInvalidArgType(
    js, "chunk", "of type string or an instance of Buffer, TypedArray, or DataView", chunk
  );
}

char *net_take_write_bytes(net_write_args_t *write, size_t offset) {
  size_t len = write->len - offset;
  char *data = (char *)write->owned;

  if (data) {
    write->owned = NULL;
    if (offset) memmove(data, data + offset, len);
    return data;
  }

  data = malloc(len);
  if (data) memcpy(data, write->bytes + offset, len);
  return data;
}

bool net_defer_write(ant_t *js, net_write_queue_t *queue, const net_write_args_t *write, bool connecting) {
  bool first = connecting && !queue->started;
  if (first) queue->started = true;

  if (write->callback == Ant_Value_Undefined) return true;

  if (!write->ending && !connecting && queue->submitted == queue->completed) {
    queue_next_tick(js, write->callback);
    return true;
  }

  net_write_callback_t *entry = malloc(sizeof(*entry));
  if (!entry) return false;

  entry->callback = write->callback;
  entry->context = js->async_context;
  entry->after = write->ending ? NET_WAIT_FOR_SHUTDOWN : queue->submitted;
  entry->first = first && !write->ending;
  entry->empty = write->len == 0;
  entry->next = NULL;

  if (queue->tail) queue->tail->next = entry;
  else queue->head = entry;
  queue->tail = entry;

  return true;
}

static void net_flush_one(ant_t *js, net_write_queue_t *queue, ant_value_t error) {
  net_write_callback_t *entry = queue->head;
  queue->head = entry->next;
  if (!queue->head) queue->tail = NULL;

  int argc = is_undefined(error) ? 0 : 1;
  queue_next_tick_in_context(js, entry->context, entry->callback, &error, argc);
  free(entry);
}

static void net_flush_through(ant_t *js, net_write_queue_t *queue, uint64_t through, ant_value_t error) {
  while (queue->head && queue->head->after <= through)
    net_flush_one(js, queue, error);
}

void net_flush_writes(ant_t *js, net_write_queue_t *queue) {
  net_flush_through(js, queue, queue->completed, Ant_Value_Undefined);
}

void net_finish_writes(ant_t *js, net_write_queue_t *queue, ant_value_t error) {
  if (is_undefined(error)) queue->finished = true;
  net_flush_through(js, queue, NET_WAIT_FOR_SHUTDOWN, error);
}

void net_mark_writes(ant_t *js, net_write_queue_t *queue, gc_mark_fn mark) {
  for (net_write_callback_t *entry = queue->head; entry; entry = entry->next) {
    mark(js, entry->callback);
    if (!is_undefined(entry->context)) mark(js, entry->context);
  }
}

static ant_value_t net_write_state_error(ant_t *js, const char *code, const char *message) {
  ant_value_t error = Ant_Error_Create(js, JS_ERR_GENERIC, message);
  js_set(js, error, "code", js_mkstr(js, code, strlen(code)));
  return error;
}

static ant_value_t net_write_closed_error(ant_t *js, bool connecting) {
  if (!connecting) return net_write_state_error(js, "ERR_STREAM_DESTROYED", "Socket is destroyed");

  return net_write_state_error(
    js, "ERR_SOCKET_CLOSED_BEFORE_CONNECTION", "Socket closed before the connection was established"
  );
}

void net_cancel_writes(ant_t *js, net_write_queue_t *queue, bool connecting, ant_value_t cause) {
  net_write_callback_t *head = queue->head;
  if (!head) return;

  bool active = connecting ? head->first : !head->empty && head->after == queue->completed + 1;

  if (!active && !is_nullish(cause)) {
    net_finish_writes(js, queue, cause);
    return;
  }

  ant_value_t error = connecting || queue->submitted == queue->completed
    ? net_write_closed_error(js, connecting)
    : net_syscall_error(js, UV_ECANCELED, "write", NULL, 0);

  if (is_nullish(cause)) {
    net_finish_writes(js, queue, error);
    return;
  }

  net_flush_one(js, queue, error);
  net_finish_writes(js, queue, cause);
}

static ant_value_t net_emit_write_error(ant_params_t) {
  return eventemitter_emit_error(js, js_get_slot(call_func, SLOT_DATA), args[0]);
}

void net_fail_write(
  ant_t *js, ant_value_t self, net_write_queue_t *queue,
  ant_value_t callback, ant_value_t error
) {
  net_finish_writes(js, queue, error);
  if (!is_undefined(callback)) queue_next_tick_with_args(js, callback, &error, 1);

  ant_value_t emit = js_make_data_cfunc(js, self, net_emit_write_error);
  if (is_err(emit)) return;

  ant_value_t context = Ant_AsyncContext_Recorded(self, Ant_Value_Undefined);
  queue_next_tick_in_context(js, context, emit, &error, 1);
}

static ant_value_t net_repeat_end(ant_t *js, ant_value_t self, net_write_queue_t *queue, const net_write_args_t *write) {
  if (is_undefined(write->callback)) return self;

  if (!queue->finished) {
    if (!net_defer_write(js, queue, write, false)) return Ant_Error_CreateOutOfMemory(js);
    return self;
  }

  ant_value_t error = net_write_state_error(
    js, "ERR_STREAM_ALREADY_FINISHED", "Cannot call end after a stream was finished"
  );

  queue_next_tick_with_args(js, write->callback, &error, 1);
  return self;
}

ant_value_t net_reject_write(
  ant_t *js, ant_value_t self, net_write_queue_t *queue,
  const net_write_args_t *write, bool closed, bool connecting
) {
  ant_value_t callback = write->callback;
  ant_value_t result = write->ending ? self : Ant_Value_False;

  if (closed && !queue->finished) {
    if (is_undefined(callback)) return result;

    ant_value_t error = net_write_closed_error(js, connecting);
    queue_next_tick_with_args(js, callback, &error, 1);
    return result;
  }

  if (!write->has_chunk) return net_repeat_end(js, self, queue, write);

  ant_value_t error = net_write_state_error(js, "ERR_STREAM_WRITE_AFTER_END", "write after end");
  if (!closed) net_fail_write(js, self, queue, callback, error);
  else if (!is_undefined(callback)) queue_next_tick_with_args(js, callback, &error, 1);

  return result;
}
