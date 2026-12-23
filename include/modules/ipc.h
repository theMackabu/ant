#pragma once

#include <uv.h>
#include <stdbool.h>

#include "types.h"

#define ANT_IPC_ENV_FD "NODE_CHANNEL_FD"
#define ANT_IPC_ENV_MODE "NODE_CHANNEL_SERIALIZATION_MODE"

typedef enum {
  ANT_IPC_JSON = 0,
  ANT_IPC_ADVANCED,
} ant_ipc_mode_t;

typedef void (*ant_ipc_disconnect_fn)(void *owner);

ant_value_t Ant_IPC_ParseSerialization(ant_t *js, ant_value_t value, ant_ipc_mode_t *mode);
const char *Ant_IPC_ModeName(ant_ipc_mode_t mode);

ant_ipc_channel_t *Ant_IPC_Channel_Create(ant_t *js, ant_ipc_mode_t mode);
void Ant_IPC_Channel_BindStdio(ant_ipc_channel_t *ch, uv_stdio_container_t *stdio);
void Ant_IPC_Channel_Discard(ant_ipc_channel_t *ch);
void Ant_IPC_Channel_Detach(ant_ipc_channel_t *ch);
void Ant_IPC_Channel_ForgetSent(ant_ipc_channel_t *ch);

void Ant_IPC_Channel_Attach(
  ant_ipc_channel_t *ch, ant_value_t target,
  void *owner, ant_ipc_disconnect_fn on_disconnect
);

void Ant_IPC_InstallClosed(ant_t *js, ant_value_t target);
void Ant_IPC_AdoptParentChannel(ant_t *js);
void Ant_IPC_ListenersChanged(ant_t *js, ant_value_t target);

int Ant_IPC_Server_NotifyClose(ant_t *js, const char *key);
void Ant_IPC_Server_QueryConnections(ant_t *js, const char *key, int local, ant_value_t callback);

ant_ipc_sent_t *Ant_IPC_Sent_Take(ant_ipc_channel_t *ch);
void Ant_IPC_Sent_Release(ant_ipc_sent_t *sent);

void cleanup_ipc_module(ant_t *js);
