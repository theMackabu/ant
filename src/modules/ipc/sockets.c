#include <compat.h> // IWYU pragma: keep

#include <stdlib.h>
#include <string.h>

#include "ant.h"
#include "cfunc.h"
#include "errors.h"
#include "internal.h"
#include "list.h"
#include "uthash_keyed.h"
#include "ipc_internal.h"

#include "gc/roots.h"
#include "silver/engine.h"

#include "modules/events.h"
#include "modules/microtasks.h"
#include "modules/net.h"

typedef struct {
  ant_value_t callback;
  ant_value_t context;
  double total;
  uint32_t left;
  bool failed;
} ipc_count_query_t;

typedef struct ipc_count_wait_s ipc_count_wait_t;

struct ipc_count_wait_s {
  ipc_count_query_t *query;
  ipc_count_wait_t *next;
};

struct ipc_server_entry_s {
  UT_hash_handle hh;
  ant_value_t server;
  ipc_count_wait_t *waits;
  ipc_count_wait_t *wait_tail;
  uint32_t connections;
  bool closing;
  bool resent;
  char key[];
};

struct ant_ipc_sent_s {
  ipc_server_entry_t *servers;
  ant_ipc_sent_t *next;
  ant_ipc_sent_t **pprev;
};

static ipc_server_entry_t *Entry_Find(ipc_server_entry_t *table, const char *key) {
  ipc_server_entry_t *entry = NULL;
  HASH_FIND_STR(table, key, entry);
  return entry;
}

static ipc_server_entry_t *Entry_Ensure(ipc_server_entry_t **table, const char *key) {
  ipc_server_entry_t *entry = Entry_Find(*table, key);
  if (entry) return entry;

  size_t len = strlen(key);
  if (!(entry = calloc(1, sizeof(*entry) + len + 1))) return NULL;

  memcpy(entry->key, key, len);
  entry->server = Ant_Value_Undefined;
  HASH_ADD_KEYPTR(hh, *table, entry->key, len, entry);
  return entry;
}

static const char *Entry_KeyText(ant_t *js, ant_value_t key) {
  size_t len = 0;
  const char *text = vtype(key) == kTypeString ? js_getstr(js, key, &len) : NULL;
  return text && strlen(text) == len ? text : NULL;
}

static ipc_server_entry_t *Sent_Find(const ant_ipc_channel_t *ch, const char *key) {
  return ch->sent ? Entry_Find(ch->sent->servers, key) : NULL;
}

static void Sockets_Post(ant_ipc_channel_t *ch, const char *cmd, const char *key, ant_value_t count) {
  ant_t *js = ch->js;
  if (!ch->connected) return;

  GC_ROOT_SAVE(root_mark, js);
  ant_value_t message = Ant_Object_Create(js);
  GC_ROOT_PIN(js, message);
  js_set(js, message, "cmd", js_mkstr(js, cmd, strlen(cmd)));
  js_set(js, message, "key", js_mkstr(js, key, strlen(key)));
  if (!is_undefined(count)) js_set(js, message, "count", count);

  IPC_Channel_Post(ch, message);
  GC_ROOT_RESTORE(js, root_mark);
}

static ant_value_t Query_ClosedError(ant_t *js) {
  return IPC_Channel_Error(js, "ERR_CHILD_CLOSED_BEFORE_REPLY", "Child closed before reply received");
}

static void Query_Fail(ant_t *js, ipc_count_query_t *query, ant_value_t error) {
  if (query->failed) return;
  query->failed = true;
  queue_next_tick_in_context(js, query->context, query->callback, &error, 1);
}

static void Query_Settle(ant_t *js, ipc_count_query_t *query, double count) {
  query->total += count;
  if (--query->left > 0) return;

  if (!query->failed) {
    ant_value_t args[2] = { Ant_Value_Null, Ant_Value_FromNumber(query->total) };
    queue_next_tick_in_context(js, query->context, query->callback, args, 2);
  }
  free(query);
}

static ipc_count_query_t *Entry_TakeWait(ipc_server_entry_t *entry) {
  ipc_count_wait_t *wait = entry->waits;
  if (!wait) return NULL;

  ipc_count_query_t *query = wait->query;
  entry->waits = wait->next;
  if (!entry->waits) entry->wait_tail = NULL;
  free(wait);
  return query;
}

static bool Entry_AddWait(ipc_server_entry_t *entry, ipc_count_query_t *query) {
  ipc_count_wait_t *wait = calloc(1, sizeof(*wait));
  if (!wait) return false;
  wait->query = query;

  if (entry->wait_tail) entry->wait_tail->next = wait;
  else entry->waits = wait;
  entry->wait_tail = wait;
  return true;
}

static void Entry_FinishClose(ipc_server_entry_t *entry) {
  if (entry->closing) net_server_remote_closed(entry->server);
  entry->server = Ant_Value_Undefined;
  entry->closing = false;
}

static void Entry_Abandon(ant_t *js, ipc_server_entry_t *entry) {
  for (ipc_count_query_t *query; (query = Entry_TakeWait(entry));) {
    Query_Fail(js, query, Query_ClosedError(js));
    Query_Settle(js, query, 0);
  }
  Entry_FinishClose(entry);
}

static void Sent_FreeIfDone(ant_ipc_channel_t *ch, ipc_server_entry_t *entry) {
  if (entry->waits || !is_undefined(entry->server)) return;
  HASH_DEL(ch->sent->servers, entry);
  free(entry);
}

bool IPC_Sockets_Sent(ant_ipc_channel_t *ch, const char *key, ant_value_t server) {
  if (!ch->sent && !(ch->sent = calloc(1, sizeof(*ch->sent)))) return false;
  ipc_server_entry_t *entry = Entry_Ensure(&ch->sent->servers, key);
  if (!entry) return false;

  entry->server = server;
  entry->resent = entry->closing;
  return true;
}

int Ant_IPC_Server_NotifyClose(ant_t *js, const char *key) {
  int pending = 0;

  for (ant_ipc_channel_t *ch = js->ipc_channels; ch; ch = ch->next) {
    ipc_server_entry_t *entry = ch->connected ? Sent_Find(ch, key) : NULL;
    if (!entry || entry->closing) continue;
    entry->closing = true;
    pending++;
    Sockets_Post(ch, "NODE_SOCKET_NOTIFY_CLOSE", key, Ant_Value_Undefined);
  }

  return pending;
}

static bool Orphan_Holds(ant_t *js, const char *key) {
  for (ant_ipc_sent_t *sent = js->ipc_orphans; sent; sent = sent->next)
    if (Entry_Find(sent->servers, key)) return true;
  return false;
}

void Ant_IPC_Server_QueryConnections(ant_t *js, const char *key, int local, ant_value_t callback) {
  ipc_count_query_t *query = calloc(1, sizeof(*query));
  if (!query) {
    ant_value_t error = js_take_thrown(js, Ant_Error_CreateOutOfMemory(js));
    queue_next_tick_with_args(js, callback, &error, 1);
    return;
  }

  query->callback = callback;
  query->context = js->async_context;
  query->total = local;
  query->left = 1;
  if (Orphan_Holds(js, key)) Query_Fail(js, query, Query_ClosedError(js));

  for (ant_ipc_channel_t *ch = js->ipc_channels; ch && !query->failed; ch = ch->next) {
    ipc_server_entry_t *entry = Sent_Find(ch, key);
    if (!entry) continue;

    if (!ch->connected) Query_Fail(js, query, Query_ClosedError(js));
    else if (!Entry_AddWait(entry, query)) Query_Fail(js, query, js_take_thrown(js, Ant_Error_CreateOutOfMemory(js)));
    else {
      query->left++;
      Sockets_Post(ch, "NODE_SOCKET_GET_COUNT", key, Ant_Value_Undefined);
    }
  }

  Query_Settle(js, query, 0);
}

static ant_value_t Received_OnSocketClose(ant_params_t) {
  ant_value_t data = js_func_data(call_func);
  ant_ipc_channel_t *ch = is_object_type(data) ? IPC_Channel_FromObject(js_get(js, data, "channel")) : NULL;
  const char *key = ch ? Entry_KeyText(js, js_get(js, data, "key")) : NULL;
  ipc_server_entry_t *entry = key ? Entry_Find(ch->received, key) : NULL;

  if (!entry || --entry->connections > 0) return Ant_Value_Undefined;
  HASH_DEL(ch->received, entry);
  if (entry->closing) Sockets_Post(ch, "NODE_SOCKET_ALL_CLOSED", entry->key, Ant_Value_Undefined);
  free(entry);

  return Ant_Value_Undefined;
}

void IPC_Sockets_Received(ant_ipc_channel_t *ch, ant_value_t key, ant_value_t socket) {
  ant_t *js = ch->js;
  const char *text = Entry_KeyText(js, key);
  ipc_server_entry_t *entry = text ? Entry_Ensure(&ch->received, text) : NULL;
  if (!entry) return;

  GC_ROOT_SAVE(root_mark, js);
  ant_value_t data = Ant_Object_Create(js);
  GC_ROOT_PIN(js, data);
  js_set(js, data, "channel", ch->channel_obj);
  js_set(js, data, "key", key);

  entry->connections++;
  eventemitter_add_listener(js, socket, "close", js_heavy_mkfun(js, Received_OnSocketClose, data), true);
  GC_ROOT_RESTORE(js, root_mark);
}

bool IPC_Sockets_Intercept(ant_ipc_channel_t *ch, const char *cmd, ant_value_t message) {
  ant_t *js = ch->js;
  if (strncmp(cmd, "NODE_SOCKET_", 12) != 0) return false;

  const char *key = Entry_KeyText(js, js_get(js, message, "key"));
  if (!key) return false;

  if (strcmp(cmd, "NODE_SOCKET_NOTIFY_CLOSE") == 0) {
    ipc_server_entry_t *entry = Entry_Find(ch->received, key);
    if (entry) entry->closing = true;
    else Sockets_Post(ch, "NODE_SOCKET_ALL_CLOSED", key, Ant_Value_Undefined);
    return true;
  }

  if (strcmp(cmd, "NODE_SOCKET_GET_COUNT") == 0) {
    ipc_server_entry_t *entry = Entry_Find(ch->received, key);
    Sockets_Post(ch, "NODE_SOCKET_COUNT", key, Ant_Value_FromNumber(entry ? entry->connections : 0));
    return true;
  }

  if (strcmp(cmd, "NODE_SOCKET_ALL_CLOSED") == 0) {
    ipc_server_entry_t *entry = Sent_Find(ch, key);
    if (!entry || !entry->closing) return true;

    if (entry->resent) {
      entry->resent = false;
      Sockets_Post(ch, "NODE_SOCKET_NOTIFY_CLOSE", key, Ant_Value_Undefined);
      return true;
    }

    Entry_FinishClose(entry);
    Sent_FreeIfDone(ch, entry);
    return true;
  }

  if (strcmp(cmd, "NODE_SOCKET_COUNT") == 0) {
    ipc_server_entry_t *entry = Sent_Find(ch, key);
    ipc_count_query_t *query = entry ? Entry_TakeWait(entry) : NULL;
    if (!query) return true;

    ant_value_t count = js_get(js, message, "count");
    Query_Settle(js, query, vtype(count) == kTypeNumber ? Ant_Value_AsNumberUnchecked(count) : 0);
    Sent_FreeIfDone(ch, entry);
    return true;
  }

  return false;
}

static void Table_Clear(ipc_server_entry_t **table) {
  while (*table) {
    ipc_server_entry_t *entry = *table;
    HASH_DEL(*table, entry);
    for (ipc_count_query_t *query; (query = Entry_TakeWait(entry));) if (--query->left == 0) free(query);
    free(entry);
  }
}

static void Sent_AbandonAll(ant_ipc_channel_t *ch) {
  if (!ch->sent) return;
  for (ipc_server_entry_t *entry = ch->sent->servers; entry; entry = entry->hh.next) Entry_Abandon(ch->js, entry);
}

void IPC_Sockets_Disconnect(ant_ipc_channel_t *ch) {
  Sent_AbandonAll(ch);
  Table_Clear(&ch->received);
}

ant_ipc_sent_t *Ant_IPC_Sent_Take(ant_ipc_channel_t *ch) {
  ant_ipc_sent_t *sent = ch->sent;
  if (!sent) return NULL;

  ch->sent = NULL;
  Ant_List_Insert(&ch->js->ipc_orphans, sent);
  return sent;
}

void Ant_IPC_Sent_Release(ant_ipc_sent_t *sent) {
  if (!sent) return;
  Ant_List_Remove(sent);
  Table_Clear(&sent->servers);
  free(sent);
}

void Ant_IPC_Channel_ForgetSent(ant_ipc_channel_t *ch) {
  if (!ch) return;
  Sent_AbandonAll(ch);
  Ant_IPC_Sent_Release(ch->sent);
  ch->sent = NULL;
}

void IPC_Sockets_Dispose(ant_ipc_channel_t *ch) {
  Ant_IPC_Sent_Release(ch->sent);
  Table_Clear(&ch->received);
}

void IPC_Sockets_Mark(ant_ipc_channel_t *ch, gc_mark_fn mark) {
  if (!ch->sent) return;
  for (ipc_server_entry_t *entry = ch->sent->servers; entry; entry = entry->hh.next) {
    mark(ch->js, entry->server);
    for (ipc_count_wait_t *wait = entry->waits; wait; wait = wait->next) {
      mark(ch->js, wait->query->callback);
      if (!is_undefined(wait->query->context)) mark(ch->js, wait->query->context);
    }
  }
}
