#pragma once

#include <uv.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "types.h"
#include "modules/ipc.h"

typedef struct ipc_write_req_s ipc_write_req_t;
typedef struct ipc_queued_s ipc_queued_t;
typedef union ipc_carrier_u ipc_carrier_t;
typedef struct ipc_socket_list_s ipc_socket_list_t;

struct ant_ipc_channel_s {
  ant_t *js;
  uv_pipe_t pipe;
  
  ant_value_t target;
  ant_value_t channel_obj;
  ant_value_t dispatch_fn;
  ant_value_t serialize_fn;
  ant_value_t deserialize_fn;
  
  ipc_write_req_t *writes;
  ipc_queued_t *queue_head;
  ipc_queued_t *queue_tail;
  ipc_carrier_t *carrier;
  ipc_socket_list_t *socket_lists;
  ant_ipc_channel_t *next;
  ant_ipc_channel_t **pprev;
  
  void *owner;
  ant_ipc_disconnect_fn on_disconnect;
  
  char *buf;
  size_t len;
  size_t cap;
  
  char *pending_data;
  size_t pending_len;
  size_t queue_len;
  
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
void IPC_Channel_Close(ant_ipc_channel_t *ch);
void IPC_Channel_SetRef(ant_ipc_channel_t *ch, bool want);
void IPC_Channel_Emit(ant_ipc_channel_t *ch, const char *event, ant_value_t value, ant_value_t handle);
void IPC_Channel_EmitMessage(ant_ipc_channel_t *ch, ant_value_t message, ant_value_t handle);
void IPC_Channel_Deliver(ant_ipc_channel_t *ch, ant_value_t message);
void IPC_Channel_AckSettled(ant_ipc_channel_t *ch);
int IPC_Channel_Write(ant_ipc_channel_t *ch, char *data, size_t len, uv_stream_t *send_handle, ant_value_t callback);

const char *IPC_Handle_TypeName(ant_value_t handle);
bool IPC_Handle_Ready(ant_value_t handle);
bool IPC_Handle_Intercept(ant_ipc_channel_t *ch, ant_value_t message);
void IPC_Handle_Written(ant_ipc_channel_t *ch, int status);
void IPC_Handle_Reset(ant_ipc_channel_t *ch);
void IPC_Handle_Dispose(ant_ipc_channel_t *ch);

uv_stream_t *IPC_Handle_Arm(
  ant_ipc_channel_t *ch, ant_value_t handle, bool keep_open,
  const char *data, size_t len
);

ant_value_t IPC_Codec_Encode(ant_ipc_channel_t *ch, ant_value_t message, char **out, size_t *out_len);
void IPC_Codec_Consume(ant_ipc_channel_t *ch, const char *data, size_t len);
