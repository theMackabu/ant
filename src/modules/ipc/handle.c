#include <compat.h> // IWYU pragma: keep

#include <uv.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include <fcntl.h>
#endif

#include "ant.h"
#include "cfunc.h"
#include "internal.h"
#include "ipc_internal.h"

#include "gc/roots.h"
#include "silver/engine.h"

#include "modules/events.h"
#include "modules/net.h"

static constexpr uint8_t IPC_MAX_HANDLE_RETRANSMISSIONS = 3;

union ipc_carrier_u {
  uv_handle_t handle;
  uv_stream_t stream;
  uv_tcp_t tcp;
  uv_pipe_t pipe;
  uv_udp_t udp;
};

struct ipc_socket_list_s {
  ipc_socket_list_t *next;
  uint32_t connections;
  bool waiting;
  char key[];
};

static void Carrier_OnClose(uv_handle_t *handle) {
  free(handle);
}

static void Carrier_Close(ipc_carrier_t *carrier) {
  if (carrier && !uv_is_closing(&carrier->handle)) uv_close(&carrier->handle, Carrier_OnClose);
}

const char *IPC_Handle_TypeName(ant_value_t handle) {
#ifdef _WIN32
  return NULL;
#else
  switch (net_handle_kind(handle)) {
    case NET_HANDLE_SOCKET: return "net.Socket";
    case NET_HANDLE_SERVER: return "net.Server";
    default: return NULL;
  }
#endif
}

bool IPC_Handle_Ready(ant_value_t handle) {
  return net_socket_fileno(handle) >= 0;
}

#ifndef _WIN32
static ipc_carrier_t *Carrier_Open(uv_loop_t *loop, int fd) {
  uv_handle_type type = uv_guess_handle(fd);
  ipc_carrier_t *carrier = type == UV_TCP || type == UV_NAMED_PIPE ? calloc(1, sizeof(*carrier)) : NULL;

  if (!carrier) {
    close(fd);
    return NULL;
  }

  int rc = 0;
  if (type == UV_TCP) {
    uv_tcp_init(loop, &carrier->tcp);
    rc = uv_tcp_open(&carrier->tcp, fd);
  } else {
    uv_pipe_init(loop, &carrier->pipe, 0);
    rc = uv_pipe_open(&carrier->pipe, fd);
  }

  if (rc == 0) return carrier;
  close(fd);
  Carrier_Close(carrier);
  return NULL;
}
#endif

uv_stream_t *IPC_Handle_Arm(
  ant_ipc_channel_t *ch, ant_value_t handle, bool keep_open,
  const char *data, size_t len
) {
#ifdef _WIN32
  return NULL;
#else
  int fd = net_socket_fileno(handle);
  if (fd < 0 || (fd = fcntl(fd, F_DUPFD_CLOEXEC, 0)) < 0) return NULL;

  ipc_carrier_t *carrier = Carrier_Open(ch->js->loop, fd);
  char *copy = carrier ? malloc(len) : NULL;
  if (!copy) {
    Carrier_Close(carrier);
    return NULL;
  }

  memcpy(copy, data, len);
  ch->carrier = carrier;
  ch->pending_data = copy;
  ch->pending_len = len;
  ch->pending_retransmissions = 0;
  ch->pending_written = ch->pending_acked = false;
  ch->awaiting_ack = true;

  if (!keep_open) net_socket_release(handle);
  return &carrier->stream;
#endif
}

void IPC_Handle_Reset(ant_ipc_channel_t *ch) {
  Carrier_Close(ch->carrier);
  free(ch->pending_data);

  ch->carrier = NULL;
  ch->pending_data = NULL;
  ch->pending_len = 0;
  ch->pending_retransmissions = 0;
  ch->awaiting_ack = ch->pending_written = ch->pending_acked = false;
}

static void Handle_Settle(ant_ipc_channel_t *ch) {
  if (!ch->awaiting_ack || !ch->pending_written || !ch->pending_acked) return;
  IPC_Handle_Reset(ch);
  IPC_Channel_AckSettled(ch);
}

static void Handle_GiveUp(ant_ipc_channel_t *ch) {
  ch->pending_written = ch->pending_acked = true;
  Handle_Settle(ch);
}

void IPC_Handle_Written(ant_ipc_channel_t *ch, int status) {
  if (!ch->awaiting_ack) return;
  ch->pending_written = true;
  if (status < 0) ch->pending_acked = true;
  Handle_Settle(ch);
}

static void Handle_Retransmit(ant_ipc_channel_t *ch) {
  bool retry = ch->carrier && ch->pending_data && ch->pending_retransmissions < IPC_MAX_HANDLE_RETRANSMISSIONS;
  char *copy = retry ? malloc(ch->pending_len) : NULL;

  if (!copy) {
    Handle_GiveUp(ch);
    return;
  }

  memcpy(copy, ch->pending_data, ch->pending_len);
  ch->pending_retransmissions++;
  ch->pending_written = false;

  if (IPC_Channel_Write(ch, copy, ch->pending_len, &ch->carrier->stream, Ant_Value_Undefined) < 0) Handle_GiveUp(ch);
}

static void Handle_WriteControl(ant_ipc_channel_t *ch, const char *cmd, const ipc_socket_list_t *list, bool with_count) {
  ant_t *js = ch->js;

  GC_ROOT_SAVE(root_mark, js);
  ant_value_t message = Ant_Object_Create(js);
  GC_ROOT_PIN(js, message);
  js_set(js, message, "cmd", js_mkstr(js, cmd, strlen(cmd)));
  if (list) js_set(js, message, "key", js_mkstr(js, list->key, strlen(list->key)));
  if (with_count) js_set(js, message, "count", Ant_Value_FromNumber((double)list->connections));

  char *data = NULL;
  size_t len = 0;
  ant_value_t encoded = IPC_Codec_Encode(ch, message, &data, &len);
  GC_ROOT_RESTORE(js, root_mark);

  if (is_err(encoded)) js_take_thrown(js, encoded);
  else IPC_Channel_Write(ch, data, len, NULL, Ant_Value_Undefined);
}

static int Handle_TakePending(ant_ipc_channel_t *ch) {
  uv_handle_type type = uv_pipe_pending_type(&ch->pipe);
  ipc_carrier_t *carrier = calloc(1, sizeof(*carrier));
  if (!carrier) return -1;

  uv_loop_t *loop = ch->js->loop;
  if (type == UV_NAMED_PIPE) uv_pipe_init(loop, &carrier->pipe, 0);
  else if (type == UV_UDP) uv_udp_init(loop, &carrier->udp);
  else uv_tcp_init(loop, &carrier->tcp);

  int fd = -1;
  int rc = uv_accept((uv_stream_t *)&ch->pipe, &carrier->stream);

#ifndef _WIN32
  uv_os_fd_t raw;
  if (rc == 0 && type != UV_UDP && uv_fileno(&carrier->handle, &raw) == 0) fd = fcntl(raw, F_DUPFD_CLOEXEC, 0);
#else
  (void)rc;
#endif

  Carrier_Close(carrier);
  return fd;
}

static bool Handle_StringIs(ant_t *js, ant_value_t value, const char *expected) {
  size_t len = 0;
  const char *str = vtype(value) == kTypeString ? js_getstr(js, value, &len) : NULL;
  return str && len == strlen(expected) && memcmp(str, expected, len) == 0;
}

static ant_value_t Handle_Adopt(ant_t *js, ant_value_t type, int fd) {
  if (fd < 0) return Ant_Value_Undefined;
  if (Handle_StringIs(js, type, "net.Server")) {
    ant_value_t server = net_server_from_fd(js, fd);
    return is_object_type(server) ? server : Ant_Value_Undefined;
  }

  ant_value_t socket = Handle_StringIs(js, type, "net.Socket") ? net_socket_from_fd(js, fd) : Ant_Value_Null;
  if (is_object_type(socket)) return socket;

#ifndef _WIN32
  close(fd);
#endif
  return Ant_Value_Undefined;
}

static ipc_socket_list_t *SocketList_Find(ant_ipc_channel_t *ch, ant_value_t key, bool create) {
  size_t len = 0;
  const char *str = vtype(key) == kTypeString ? js_getstr(ch->js, key, &len) : NULL;
  if (!str || strlen(str) != len) return NULL;

  for (ipc_socket_list_t *list = ch->socket_lists; list; list = list->next)
    if (strcmp(list->key, str) == 0) return list;

  ipc_socket_list_t *list = create ? calloc(1, sizeof(*list) + len + 1) : NULL;
  if (!list) return NULL;

  memcpy(list->key, str, len);
  list->next = ch->socket_lists;
  ch->socket_lists = list;
  return list;
}

static ant_value_t SocketList_OnSocketClose(ant_params_t) {
  ant_value_t data = js_func_data(call_func);
  ant_ipc_channel_t *ch = is_object_type(data) ? IPC_Channel_FromObject(js_get(js, data, "channel")) : NULL;
  ipc_socket_list_t *list = ch ? SocketList_Find(ch, js_get(js, data, "key"), false) : NULL;

  if (!list || list->connections == 0) return Ant_Value_Undefined;
  if (--list->connections == 0 && list->waiting && ch->connected)
    Handle_WriteControl(ch, "NODE_SOCKET_ALL_CLOSED", list, false);

  return Ant_Value_Undefined;
}

static void SocketList_Track(ant_ipc_channel_t *ch, ant_value_t key, ant_value_t socket) {
  ant_t *js = ch->js;
  ipc_socket_list_t *list = SocketList_Find(ch, key, true);
  if (!list) return;

  GC_ROOT_SAVE(root_mark, js);
  ant_value_t data = Ant_Object_Create(js);
  GC_ROOT_PIN(js, data);
  js_set(js, data, "channel", ch->channel_obj);
  js_set(js, data, "key", key);

  list->connections++;
  eventemitter_add_listener(js, socket, "close", js_heavy_mkfun(js, SocketList_OnSocketClose, data), true);
  GC_ROOT_RESTORE(js, root_mark);
}

static bool SocketList_Intercept(ant_ipc_channel_t *ch, ant_value_t cmd, ant_value_t key) {
  ant_t *js = ch->js;
  bool notify = Handle_StringIs(js, cmd, "NODE_SOCKET_NOTIFY_CLOSE");
  if (!notify && !Handle_StringIs(js, cmd, "NODE_SOCKET_GET_COUNT")) return false;

  ipc_socket_list_t *list = SocketList_Find(ch, key, false);
  if (!list) return false;

  if (!notify) Handle_WriteControl(ch, "NODE_SOCKET_COUNT", list, true);
  else if (list->connections == 0) Handle_WriteControl(ch, "NODE_SOCKET_ALL_CLOSED", list, false);
  else list->waiting = true;

  return true;
}

void IPC_Handle_Dispose(ant_ipc_channel_t *ch) {
  for (ipc_socket_list_t *list = ch->socket_lists, *next; list; list = next) {
    next = list->next;
    free(list);
  }
  ch->socket_lists = NULL;
}

static void Handle_Receive(ant_ipc_channel_t *ch, ant_value_t message) {
  ant_t *js = ch->js;

  if (uv_pipe_pending_count(&ch->pipe) <= 0) {
    Handle_WriteControl(ch, "NODE_HANDLE_NACK", NULL, false);
    return;
  }

  Handle_WriteControl(ch, "NODE_HANDLE_ACK", NULL, false);
  int fd = Handle_TakePending(ch);

  GC_ROOT_SAVE(root_mark, js);
  ant_value_t handle = Handle_Adopt(js, js_get(js, message, "type"), fd);
  GC_ROOT_PIN(js, handle);
  if (net_handle_kind(handle) == NET_HANDLE_SOCKET) SocketList_Track(ch, js_get(js, message, "key"), handle);
  IPC_Channel_EmitMessage(ch, js_get(js, message, "msg"), handle);
  GC_ROOT_RESTORE(js, root_mark);
}

bool IPC_Handle_Intercept(ant_ipc_channel_t *ch, ant_value_t message) {
  ant_t *js = ch->js;
  if (vtype(message) != kTypeObject) return false;
  ant_value_t cmd = js_get(js, message, "cmd");

  if (Handle_StringIs(js, cmd, "NODE_HANDLE")) Handle_Receive(ch, message);
  else if (Handle_StringIs(js, cmd, "NODE_HANDLE_ACK")) {
    ch->pending_acked = true;
    Handle_Settle(ch);
  } else if (Handle_StringIs(js, cmd, "NODE_HANDLE_NACK")) {
    if (ch->awaiting_ack) Handle_Retransmit(ch);
  } else return SocketList_Intercept(ch, cmd, js_get(js, message, "key"));

  return true;
}
