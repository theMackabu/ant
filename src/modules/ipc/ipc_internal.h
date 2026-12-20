#pragma once

#include <uv.h>
#include <stdbool.h>
#include <stddef.h>

#include "types.h"
#include "modules/ipc.h"

typedef struct ipc_write_req_s ipc_write_req_t;

struct ant_ipc_channel_s {
  ant_t *js;
  uv_pipe_t pipe;
  
  ant_value_t target;
  ant_value_t channel_obj;
  ant_value_t dispatch_fn;
  ant_value_t serialize_fn;
  ant_value_t deserialize_fn;
  
  ipc_write_req_t *writes;
  ant_ipc_channel_t *next;
  ant_ipc_channel_t **pprev;
  
  void *owner;
  ant_ipc_disconnect_fn on_disconnect;
  
  char *buf;
  size_t len;
  size_t cap;
  ant_ipc_mode_t mode;
  
  bool counted_ref: 1;
  bool explicit_ref: 1;
  bool connected: 1;
  bool open: 1;
  bool close_when_flushed: 1;
  bool closing: 1;
  bool shutdown: 1;
};

void IPC_Channel_Close(ant_ipc_channel_t *ch);
void IPC_Channel_SetRef(ant_ipc_channel_t *ch, bool want);
void IPC_Channel_Emit(ant_ipc_channel_t *ch, const char *event, ant_value_t value);
void IPC_Channel_Deliver(ant_ipc_channel_t *ch, ant_value_t message);

ant_value_t IPC_Codec_Encode(ant_ipc_channel_t *ch, ant_value_t message, char **out, size_t *out_len);
void IPC_Codec_Consume(ant_ipc_channel_t *ch, const char *data, size_t len);
