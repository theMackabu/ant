#include <compat.h> // IWYU pragma: keep

#include <uv.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

#ifndef _WIN32
#include <fcntl.h>
#endif

#include "ant.h"
#include "internal.h"

#include "modules/events.h"
#include "ipc_internal.h"

static ant_offset_t Child_ListenerCount(ant_t *js, ant_value_t target) {
  return
    eventemitter_listener_count(js, target, "message") +
    eventemitter_listener_count(js, target, "disconnect");
}

void Ant_IPC_ProcessListenersChanged(ant_t *js, ant_value_t process_obj) {
  for (ant_ipc_channel_t *ch = js->ipc_channels; ch; ch = ch->next) {
    if (!ch->counted_ref || ch->explicit_ref || ch->target != process_obj) continue;
    IPC_Channel_SetRef(ch, Child_ListenerCount(js, process_obj) > 0);
  }
}

static bool Child_TakeEnv(const char *name, char *out, size_t cap) {
  size_t len = cap;
  if (uv_os_getenv(name, out, &len) != 0) return false;
  uv_os_unsetenv(name);
  return true;
}

void Ant_IPC_AdoptParentChannel(ant_t *js) {
  char fd_text[32];
  char mode_text[32] = "json";

  if (js->worker || !Child_TakeEnv(ANT_IPC_ENV_FD, fd_text, sizeof(fd_text))) return;
  Child_TakeEnv(ANT_IPC_ENV_MODE, mode_text, sizeof(mode_text));

  char *end = NULL;
  long fd = strtol(fd_text, &end, 10);
  if (end == fd_text || *end || fd < 0 || fd > INT_MAX) return;

#ifndef _WIN32
  int flags = fcntl((int)fd, F_GETFD);
  if (flags >= 0) fcntl((int)fd, F_SETFD, flags | FD_CLOEXEC);
#endif

  ant_ipc_mode_t mode = strcmp(mode_text, "advanced") == 0 ? ANT_IPC_ADVANCED : ANT_IPC_JSON;
  ant_ipc_channel_t *ch = Ant_IPC_Channel_Create(js, mode);
  if (!ch) return;

  if (uv_pipe_open(&ch->pipe, (uv_file)fd) != 0) {
    IPC_Channel_Close(ch);
    return;
  }

  ant_value_t process_obj = js_get(js, js_glob(js), "process");
  ch->counted_ref = true;
  Ant_IPC_Channel_Attach(ch, process_obj, NULL, NULL);
  IPC_Channel_SetRef(ch, Child_ListenerCount(js, process_obj) > 0);
}
