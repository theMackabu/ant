// meson test -C build ipc-oom
#include <compat.h>
#include <assert.h>
#include "internal.h"
#include "bootstrap.h"

static int fail_in;
static void *failing_calloc(size_t count, size_t size) {
  if (fail_in && --fail_in == 0) return NULL;
  return calloc(count, size);
}

#define calloc failing_calloc
#include "../src/modules/ipc/channel.c"
#include "../src/modules/ipc/sockets.c"
#undef calloc

static int errors;

static ant_value_t on_error(ant_params_t) {
  assert(nargs == 1 && is_object_type(args[0]));
  assert(!strcmp(js_getstr(js, js_get(js, args[0], "message"), NULL), "Memory allocation failed"));
  errors++;
  return Ant_Value_Undefined;
}

static void test_inbox(ant_t *js, ant_ipc_channel_t *ch) {
  assert(eventemitter_add_listener(js, ch->target, "error", Ant_Function_Create(on_error), false));

  assert(Channel_TryHold(ch, Ant_Value_True, Ant_Value_Undefined));
  fail_in = 1;
  assert(Channel_TryHold(ch, Ant_Value_False, Ant_Value_Undefined));
  assert(!fail_in && !Ant_Exception_Pending(js));
  process_microtasks(js);
  assert(errors == 1 && ch->inbox.len == 1);
  assert(Queue_Pop(&ch->inbox).message == Ant_Value_True);
}

static int replies;
static const char *expected;

static ant_value_t on_count(ant_params_t) {
  assert(nargs == 1 && is_object_type(args[0]));
  assert(!strcmp(js_getstr(js, js_get(js, args[0], "message"), NULL), expected));
  replies++;
  return Ant_Value_Undefined;
}

static void test_socket_accounting(ant_t *js, ant_ipc_channel_t *ch) {
  static const char key[] = "net.Server:1";
  ant_value_t callback = Ant_Function_Create(on_count);
  ch->connected = true;

  fail_in = 1;
  assert(!IPC_Sockets_Sent(ch, key, ch->target) && !fail_in && !ch->sent);

  ch->sent = calloc(1, sizeof(*ch->sent));
  assert(ch->sent);
  fail_in = 1;
  assert(!IPC_Sockets_Sent(ch, key, ch->target) && !fail_in && !ch->sent->servers);
  assert(IPC_Sockets_Sent(ch, key, ch->target));

  expected = "Memory allocation failed";
  for (int nth = 1; nth <= 2; nth++) {
    fail_in = nth;
    Ant_IPC_Server_QueryConnections(js, key, 0, callback);
    assert(!fail_in && !Ant_Exception_Pending(js) && !ch->sent->servers->waits);
    process_microtasks(js);
    assert(replies == nth);
  }

  fail_in = 1;
  ant_ipc_sent_t *sent = Ant_IPC_Sent_Take(ch);
  assert(sent && fail_in == 1 && !ch->sent);
  fail_in = 0;
  expected = "Child closed before reply received";
  Ant_IPC_Server_QueryConnections(js, key, 0, callback);
  process_microtasks(js);
  assert(replies == 3);
  Ant_IPC_Sent_Release(sent);
  assert(!js->ipc_orphans);
}

int main(void) {
  char *argv[] = { "test-ipc-oom", NULL };
  ant_t *js = Ant_Create(nullptr);
  assert(js);
  js_setstackbase(js, NULL);
  ant_runtime_init(js, 1, argv, NULL);
  ant_bootstrap_modules(js);
  ant_ipc_channel_t *ch = Ant_IPC_Channel_Create(js, ANT_IPC_JSON);
  assert(ch);
  ch->open = true;
  ch->target = Ant_Object_CreateBare(js);
  test_inbox(js, ch);
  test_socket_accounting(js, ch);
  Ant_Destroy(js);
  return 0;
}
