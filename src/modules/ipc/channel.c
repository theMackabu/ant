#include <compat.h> // IWYU pragma: keep

#include <uv.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ant.h"
#include "ptr.h"
#include "list.h"
#include "cfunc.h"
#include "errors.h"
#include "internal.h"
#include "ipc_internal.h"

#include "gc/uv.h"
#include "gc/modules.h"
#include "gc/roots.h"

#include "silver/vm.h"
#include "silver/engine.h"

#include "modules/events.h"
#include "modules/microtasks.h"

static constexpr uint32_t IPC_CHANNEL_NATIVE_TAG = Ant_NativeTag("IPCC");
static constexpr size_t IPC_WRITE_HIGH_WATER = 65536 * 2;

struct ipc_write_req_s {
  uv_write_t req;
  ant_ipc_channel_t *ch;
  ant_value_t callback;
  char *data;
  ipc_write_req_t *next;
  ipc_write_req_t *prev;
};

static ant_value_t Channel_Dispatch(ant_params_t);

static ant_ipc_channel_t *Channel_FromObject(ant_value_t channel_obj) {
  return (ant_ipc_channel_t *)js_get_native(channel_obj, IPC_CHANNEL_NATIVE_TAG);
}

static ant_ipc_channel_t *Channel_FromFunction(ant_value_t func) {
  ant_value_t channel_obj = js_func_data(func);
  return is_object_type(channel_obj) ? Channel_FromObject(channel_obj) : NULL;
}

static ant_value_t Channel_Error(ant_t *js, const char *code, const char *message) {
  ant_value_t props = Ant_Object_CreateBare(js);
  js_set(js, props, "code", js_mkstr(js, code, strlen(code)));
  return Ant_Error_CreateWithProps(js, JS_ERR_GENERIC, props, message);
}

static ant_value_t Channel_WriteError(ant_t *js, int uv_code) {
  const char *code = uv_err_name(uv_code);
  char message[96];
  snprintf(message, sizeof(message), "write %s", code);

  ant_value_t error = Ant_Error_Create(js, JS_ERR_GENERIC, message);
  if (!is_object_type(error)) return error;

  js_set(js, error, "errno", Ant_Value_FromNumber((double)uv_code));
  js_set(js, error, "code", js_mkstr(js, code, strlen(code)));
  js_set(js, error, "syscall", js_mkstr(js, "write", 5));
  return error;
}

static void Channel_QueueTick(
  ant_t *js, ant_value_t dispatch, ant_value_t target,
  const char *event, ant_value_t value
) {
  ant_value_t args[3] = { target, js_mkstr(js, event, strlen(event)), value };
  if (!is_callable(dispatch)) dispatch = Ant_Function_Create(Channel_Dispatch);
  queue_next_tick_with_args(js, dispatch, args, 3);
}

static void Channel_Report(ant_t *js, ant_ipc_channel_t *ch, ant_value_t target, ant_value_t callback, ant_value_t error) {
  ant_value_t dispatch = ch ? ch->dispatch_fn : Ant_Value_Undefined;
  if (is_callable(callback)) Channel_QueueTick(js, dispatch, callback, "", error);
  else if (is_object_type(target)) Channel_QueueTick(js, dispatch, target, "error", error);
}

static ant_value_t Channel_Dispatch(ant_params_t) {
  if (nargs < 2 || !is_object_type(args[0]) || vtype(args[1]) != kTypeString) return Ant_Value_Undefined;

  if (is_callable(args[0])) {
    sv_vm_call(js->vm, js, args[0], Ant_Value_Undefined, args + 2, nargs - 2, NULL, Ant_Value_Undefined);
    return Ant_Value_Undefined;
  }

  eventemitter_emit_args(js, args[0], js_getstr(js, args[1], NULL), args + 2, nargs - 2);
  return Ant_Value_Undefined;
}

void IPC_Channel_Emit(ant_ipc_channel_t *ch, const char *event, ant_value_t value) {
  Channel_QueueTick(ch->js, ch->dispatch_fn, ch->target, event, value);
}

static bool Channel_IsInternal(ant_t *js, ant_value_t message) {
  if (vtype(message) != kTypeObject) return false;
  ant_value_t cmd = js_get(js, message, "cmd");
  if (vtype(cmd) != kTypeString) return false;

  size_t len = 0;
  const char *str = js_getstr(js, cmd, &len);
  return str && len > 4 && memcmp(str, "NODE_", 5) == 0;
}

void IPC_Channel_Deliver(ant_ipc_channel_t *ch, ant_value_t message) {
  ant_t *js = ch->js;
  const char *event = "message";

  if (is_err(message)) {
    message = js_take_thrown(js, message);
    event = "error";
  } else if (Channel_IsInternal(js, message)) event = "internalMessage";

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, message);
  IPC_Channel_Emit(ch, event, message);
  GC_ROOT_RESTORE(js, root_mark);
}

void IPC_Channel_SetRef(ant_ipc_channel_t *ch, bool want) {
  uv_handle_t *h = (uv_handle_t *)&ch->pipe;
  if (uv_is_closing(h)) return;
  if (want) uv_ref(h);
  else uv_unref(h);
}

static void Channel_OnClose(uv_handle_t *handle) {
  ant_ipc_channel_t *ch = (ant_ipc_channel_t *)handle->data;
  if (!ch) return;

  Ant_List_Remove(ch);
  if (is_object_type(ch->channel_obj)) js_clear_native(ch->channel_obj, IPC_CHANNEL_NATIVE_TAG);
  free(ch->buf);
  free(ch);
}

void IPC_Channel_Close(ant_ipc_channel_t *ch) {
  ch->close_when_flushed = false;
  if (ch->closing) return;
  ch->closing = true;
  uv_close((uv_handle_t *)&ch->pipe, Channel_OnClose);
}

static ant_value_t Channel_FinishDisconnect(ant_params_t) {
  ant_ipc_channel_t *ch = Channel_FromFunction(call_func);
  ant_value_t target = nargs > 0 ? args[0] : Ant_Value_Undefined;

  if (ch && ch->writes) ch->close_when_flushed = true;
  else if (ch) IPC_Channel_Close(ch);

  if (is_object_type(target)) eventemitter_emit_args(js, target, "disconnect", NULL, 0);
  if (ch && ch->on_disconnect) {
    ant_ipc_disconnect_fn notify = ch->on_disconnect;
    void *owner = ch->owner;
    ch->on_disconnect = NULL;
    ch->owner = NULL;
    notify(owner);
  }

  return Ant_Value_Undefined;
}

static void Channel_Teardown(ant_ipc_channel_t *ch, bool deferred) {
  ant_t *js = ch->js;
  if (!ch->open) return;

  ch->open = false;
  ch->connected = false;
  uv_read_stop((uv_stream_t *)&ch->pipe);

  js_set(js, ch->target, "connected", Ant_Value_False);
  js_set(js, ch->target, "channel", Ant_Value_Null);

  ant_value_t finish = js_heavy_mkfun(js, Channel_FinishDisconnect, ch->channel_obj);
  if (deferred) queue_next_tick_with_args(js, finish, &ch->target, 1);
  else sv_vm_call(js->vm, js, finish, Ant_Value_Undefined, &ch->target, 1, NULL, Ant_Value_Undefined);
}

static void Channel_OnWrite(uv_write_t *req, int status) {
  GC_UV_CALLBACK();
  ipc_write_req_t *w = (ipc_write_req_t *)req->data;
  ant_ipc_channel_t *ch = w->ch;
  ant_t *js = ch->js;

  if (w->prev) w->prev->next = w->next;
  else ch->writes = w->next;
  if (w->next) w->next->prev = w->prev;

  ant_value_t callback = w->callback;
  free(w->data);
  free(w);

  if (!ch->shutdown && is_callable(callback)) {
    ant_value_t arg = status < 0 && status != UV_ECANCELED ? Channel_WriteError(js, status) : Ant_Value_Null;
    sv_vm_call(js->vm, js, callback, Ant_Value_Undefined, &arg, 1, NULL, Ant_Value_Undefined);
  }

  if (!ch->writes && ch->close_when_flushed) IPC_Channel_Close(ch);
}

static int Channel_Write(ant_ipc_channel_t *ch, char *data, size_t len, ant_value_t callback) {
  ipc_write_req_t *w = calloc(1, sizeof(*w));
  if (!w) {
    free(data);
    return UV_ENOMEM;
  }

  w->ch = ch;
  w->data = data;
  w->callback = callback;
  w->req.data = w;

  uv_buf_t buf = uv_buf_init(data, (unsigned int)len);
  int rc = uv_write(&w->req, (uv_stream_t *)&ch->pipe, &buf, 1, Channel_OnWrite);
  if (rc < 0) {
    free(data);
    free(w);
    return rc;
  }

  w->next = ch->writes;
  if (ch->writes) ch->writes->prev = w;
  ch->writes = w;
  return 0;
}

static void Channel_Allocate(uv_handle_t *handle, size_t suggested_size, uv_buf_t *buf) {
  char *base = malloc(suggested_size);
  *buf = uv_buf_init(base, base ? (unsigned int)suggested_size : 0);
}

static void Channel_OnRead(uv_stream_t *stream, ssize_t nread, const uv_buf_t *buf) {
  GC_UV_CALLBACK();
  ant_ipc_channel_t *ch = (ant_ipc_channel_t *)stream->data;
  if (nread > 0 && ch->open) IPC_Codec_Consume(ch, buf->base, (size_t)nread);
  free(buf->base);
  if (nread < 0) Channel_Teardown(ch, false);
}

static ant_value_t Channel_Send(ant_params_t) {
  ant_ipc_channel_t *ch = Channel_FromFunction(call_func);
  ant_value_t message = nargs > 0 ? args[0] : Ant_Value_Undefined;
  ant_value_t handle = nargs > 1 ? args[1] : Ant_Value_Undefined;
  ant_value_t options = nargs > 2 ? args[2] : Ant_Value_Undefined;
  ant_value_t callback = nargs > 3 ? args[3] : Ant_Value_Undefined;

  if (is_callable(handle)) {
    callback = handle;
    handle = options = Ant_Value_Undefined;
  } else if (is_callable(options)) {
    callback = options;
    options = Ant_Value_Undefined;
  } else if (!is_undefined(options) && vtype(options) != kTypeObject) {
    return Ant_Error_CreateInvalidArgType(js, "options", "of type object", options);
  }

  ant_value_t target = is_object_type(call_this) ? call_this : ch ? ch->target : Ant_Value_Undefined;
  if (!ch || !ch->connected) {
    Channel_Report(js, ch, target, callback, Channel_Error(js, "ERR_IPC_CHANNEL_CLOSED", "Channel closed"));
    return Ant_Value_False;
  }

  if (is_undefined(message))
    return js_mkerr_code(js, JS_ERR_TYPE, "ERR_MISSING_ARGS", "The \"message\" argument must be specified");

  uint8_t type = vtype(message);
  if (type != kTypeString && type != kTypeNumber && type != kTypeBool && !js_typeof_is(message, kTypeObject))
    return Ant_Error_CreateInvalidArgType(js, "message", "one of type string, object, number, or boolean", message);

  if (js_truthy(js, handle))
    return js_mkerr_code(js, JS_ERR_TYPE, "ERR_INVALID_HANDLE_TYPE", "This handle type cannot be sent");

  char *data = NULL;
  size_t len = 0;
  ant_value_t encoded = IPC_Codec_Encode(ch, message, &data, &len);
  if (is_err(encoded)) return encoded;

  int rc = Channel_Write(ch, data, len, callback);
  if (rc < 0) Channel_Report(js, ch, target, callback, Channel_WriteError(js, rc));

  return Ant_Value_FromBool(ch->pipe.write_queue_size < IPC_WRITE_HIGH_WATER);
}

static ant_value_t Channel_Disconnect(ant_params_t) {
  ant_ipc_channel_t *ch = Channel_FromFunction(call_func);
  if (ch && ch->connected) {
    Channel_Teardown(ch, true);
    return Ant_Value_Undefined;
  }

  ant_value_t target = is_object_type(call_this) ? call_this : ch ? ch->target : Ant_Value_Undefined;
  ant_value_t error = Channel_Error(js, "ERR_IPC_DISCONNECTED", "IPC channel is already disconnected");
  if (is_object_type(target)) eventemitter_emit_args(js, target, "error", &error, 1);
  return Ant_Value_Undefined;
}

static ant_value_t Channel_SetExplicitRef(ant_value_t channel_obj, bool want) {
  ant_ipc_channel_t *ch = Channel_FromObject(channel_obj);
  if (!ch) return Ant_Value_Undefined;
  ch->explicit_ref = true;
  IPC_Channel_SetRef(ch, want);
  return Ant_Value_Undefined;
}

static ant_value_t Channel_Ref(ant_params_t) {
  return Channel_SetExplicitRef(call_this, true);
}

static ant_value_t Channel_Unref(ant_params_t) {
  return Channel_SetExplicitRef(call_this, false);
}

ant_ipc_channel_t *Ant_IPC_Channel_Create(ant_t *js, ant_ipc_mode_t mode) {
  ant_ipc_channel_t *ch = calloc(1, sizeof(*ch));
  if (!ch) return NULL;

  ch->js = js;
  ch->mode = mode;
  ch->target = Ant_Value_Undefined;
  ch->channel_obj = Ant_Value_Undefined;
  ch->dispatch_fn = Ant_Value_Undefined;
  ch->serialize_fn = Ant_Value_Undefined;
  ch->deserialize_fn = Ant_Value_Undefined;

  if (uv_pipe_init(js->loop, &ch->pipe, 1) != 0) {
    free(ch);
    return NULL;
  }

  ch->pipe.data = ch;
  Ant_List_Insert(&js->ipc_channels, ch);
  return ch;
}

void Ant_IPC_Channel_BindStdio(ant_ipc_channel_t *ch, uv_stdio_container_t *stdio) {
  *stdio = (uv_stdio_container_t){
    .flags = UV_CREATE_PIPE | UV_READABLE_PIPE | UV_WRITABLE_PIPE,
  };
  stdio->data.stream = (uv_stream_t *)&ch->pipe;
}

void Ant_IPC_Channel_Discard(ant_ipc_channel_t *ch) {
  if (ch) IPC_Channel_Close(ch);
}

void Ant_IPC_Channel_Detach(ant_ipc_channel_t *ch) {
  if (!ch) return;
  ch->owner = NULL;
  ch->on_disconnect = NULL;
}

void Ant_IPC_Channel_Attach(
  ant_ipc_channel_t *ch, ant_value_t target,
  void *owner, ant_ipc_disconnect_fn on_disconnect
) {
  ant_t *js = ch->js;
  ch->target = target;
  ch->owner = owner;
  ch->on_disconnect = on_disconnect;
  ch->connected = true;
  ch->open = true;

  ant_value_t channel_obj = Ant_Object_Create(js);
  ch->channel_obj = channel_obj;
  js_set_native(channel_obj, ch, IPC_CHANNEL_NATIVE_TAG);
  defmethod(js, channel_obj, "ref", 3, Ant_Function_Create(Channel_Ref));
  defmethod(js, channel_obj, "unref", 5, Ant_Function_Create(Channel_Unref));

  uv_os_fd_t fd;
  if (uv_fileno((uv_handle_t *)&ch->pipe, &fd) == 0)
    js_set(js, channel_obj, "fd", Ant_Value_FromNumber((double)(intptr_t)fd));

  ch->dispatch_fn = Ant_Function_Create(Channel_Dispatch);

  js_set(js, target, "send", js_heavy_mkfun(js, Channel_Send, channel_obj));
  js_set(js, target, "disconnect", js_heavy_mkfun(js, Channel_Disconnect, channel_obj));
  js_set(js, target, "connected", Ant_Value_True);
  js_set(js, target, "channel", channel_obj);

  uv_read_start((uv_stream_t *)&ch->pipe, Channel_Allocate, Channel_OnRead);
}

void Ant_IPC_InstallClosed(ant_t *js, ant_value_t target) {
  js_set(js, target, "send", js_heavy_mkfun(js, Channel_Send, Ant_Value_Undefined));
  js_set(js, target, "disconnect", js_heavy_mkfun(js, Channel_Disconnect, Ant_Value_Undefined));
  js_set(js, target, "connected", Ant_Value_False);
  js_set(js, target, "channel", Ant_Value_Null);
}

void cleanup_ipc_module(ant_t *js) {
  for (ant_ipc_channel_t *ch = js->ipc_channels; ch; ch = ch->next) {
    ch->shutdown = true;
    ch->connected = false;
    ch->open = false;
    ch->owner = NULL;
    ch->on_disconnect = NULL;
    IPC_Channel_Close(ch);
  }
}

void gc_mark_ipc(ant_t *js, gc_mark_fn mark) {
  for (ant_ipc_channel_t *ch = js->ipc_channels; ch; ch = ch->next) {
    mark(js, ch->target);
    mark(js, ch->channel_obj);
    mark(js, ch->dispatch_fn);
    mark(js, ch->serialize_fn);
    mark(js, ch->deserialize_fn);
    for (ipc_write_req_t *w = ch->writes; w; w = w->next) mark(js, w->callback);
  }
}
