#pragma once

#include <uv.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "types.h"
#include "gc/modules.h"
#include "modules/ipc.h"

typedef struct ipc_write_req_s ipc_write_req_t;
typedef struct ipc_queued_s ipc_queued_t;
typedef union ipc_carrier_u ipc_carrier_t;
typedef struct ipc_server_entry_s ipc_server_entry_t;

typedef struct {
  uint32_t refs;
  size_t len;
  char data[];
} ipc_payload_t;

typedef struct {
  ipc_queued_t *head;
  ipc_queued_t *tail;
  size_t len;
} ipc_queue_t;

struct ant_ipc_channel_s {
  ant_t *js;
  uv_pipe_t pipe;
  
  ant_value_t target;
  ant_value_t channel_obj;
  ant_value_t dispatch_fn;
  ant_value_t serialize_fn;
  ant_value_t deserialize_fn;
  
  ipc_write_req_t *writes;
  ipc_queue_t outbox;
  ipc_queue_t inbox;
  ipc_carrier_t *carrier;
  ant_ipc_sent_t *sent;
  ipc_server_entry_t *received;
  ant_ipc_channel_t *next;
  ant_ipc_channel_t **pprev;
  
  void *owner;
  ant_ipc_disconnect_fn on_disconnect;
  
  char *buf;
  size_t len;
  size_t cap;
  
  ipc_payload_t *pending_payload;
  ant_ipc_mode_t mode;
  uint8_t pending_retransmissions;
  
  bool counted_ref: 1;
  bool explicit_ref: 1;
  bool connected: 1;
  bool open: 1;
  bool close_when_flushed: 1;
  bool closing: 1;
  bool shutdown: 1;
  bool awaiting_ack: 1;
  bool pending_written: 1;
  bool pending_acked: 1;
  bool disconnect_pending: 1;
};

ant_ipc_channel_t *IPC_Channel_FromObject(ant_value_t channel_obj);
ant_value_t IPC_Channel_Error(ant_t *js, const char *code, const char *message);
void IPC_Channel_Close(ant_ipc_channel_t *ch);
void IPC_Channel_Emit(ant_ipc_channel_t *ch, const char *event, ant_value_t value, ant_value_t handle);
void IPC_Channel_EmitMessage(ant_ipc_channel_t *ch, ant_value_t message, ant_value_t handle);
void IPC_Channel_Deliver(ant_ipc_channel_t *ch, ant_value_t message);
void IPC_Channel_AckSettled(ant_ipc_channel_t *ch);
void IPC_Channel_Post(ant_ipc_channel_t *ch, ant_value_t message);
int IPC_Channel_Write(ant_ipc_channel_t *ch, ipc_payload_t *payload, uv_stream_t *send_handle, ant_value_t callback);

const char *IPC_Handle_TypeName(ant_value_t handle);
bool IPC_Handle_Ready(ant_value_t handle);
bool IPC_Handle_Intercept(ant_ipc_channel_t *ch, ant_value_t message);
void IPC_Handle_Written(ant_ipc_channel_t *ch, int status);
void IPC_Handle_Reset(ant_ipc_channel_t *ch);

uv_stream_t *IPC_Handle_Arm(ant_ipc_channel_t *ch, ant_value_t handle, ipc_payload_t *payload);

bool IPC_Sockets_Sent(ant_ipc_channel_t *ch, const char *key, ant_value_t server);
void IPC_Sockets_Received(ant_ipc_channel_t *ch, ant_value_t key, ant_value_t socket);
bool IPC_Sockets_Intercept(ant_ipc_channel_t *ch, const char *cmd, ant_value_t message);
void IPC_Sockets_Disconnect(ant_ipc_channel_t *ch);
void IPC_Sockets_Dispose(ant_ipc_channel_t *ch);
void IPC_Sockets_Mark(ant_ipc_channel_t *ch, gc_mark_fn mark);

ipc_payload_t *IPC_Payload_Retain(ipc_payload_t *payload);
void IPC_Payload_Release(ipc_payload_t *payload);
ant_value_t IPC_Codec_Encode(ant_ipc_channel_t *ch, ant_value_t message, ipc_payload_t **out);
void IPC_Codec_Consume(ant_ipc_channel_t *ch, const char *data, size_t len);
