#include <compat.h> // IWYU pragma: keep

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ant.h"
#include "cfunc.h"
#include "errors.h"
#include "internal.h"
#include "list.h"
#include "output.h"
#include "ptr.h"
#include "watch.h"

#include "net/listen_policy.h"
#include "modules/server.h"
#include "server_internal.h"

static constexpr int LISTEN_BACKLOG = 512;

void server_log_error(const char *message) {
  ant_output_stream_t *out = ant_output_stream(stderr);
  ant_output_stream_begin(out);
  ant_output_stream_append_cstr(out, message);
  ant_output_stream_putc(out, '\n');
  ant_output_stream_flush(out);
}

static void runtime_free(server_runtime_t *server) {
  server_config_free(&server->config);
  free(server);
}

static void runtime_finalize(ant_t *js, ant_object_t *obj) {
  ant_value_t value = js_obj_from_ptr(obj);
  server_runtime_t *server = js_get_native(value, SERVER_RUNTIME_NATIVE_TAG);
  if (!server) return;

  js_clear_native(value, SERVER_RUNTIME_NATIVE_TAG);
  Ant_List_Remove(server);
  runtime_free(server);
}

static void runtime_on_handle_close(uv_handle_t *handle) {
  server_runtime_t *server = handle->data;
  server->open_handles--;
  server_maybe_finish_stop(server);
}

static void runtime_close_handle(uv_handle_t *handle) {
  if (!uv_is_closing(handle)) uv_close(handle, runtime_on_handle_close);
}

void server_maybe_finish_stop(server_runtime_t *server) {
  if (server->start_failed) {
    if (ant_listener_is_closed(&server->listener) && server->open_handles == 0) runtime_free(server);
    return;
  }

  if (!server->stopping) return;

  if (!server->stopped) {
    if (ant_listener_has_connections(&server->listener)) return;
    if (!ant_listener_is_closed(&server->listener)) return;

    runtime_close_handle((uv_handle_t *)&server->drain_timer);
    if (server->open_handles > 0) return;
    server->stopped = true;

    ant_value_t promise = js_get_slot(server->server_ctx, SLOT_DATA);
    if (vtype(promise) == kTypePromise) js_resolve_promise(server->js, promise, Ant_Value_Undefined);
  }

  if (!server->requests) Ant_List_Remove(server);
}

static void runtime_abort_start(server_runtime_t *server) {
  server->start_failed = true;
  if (!ant_listener_abort(&server->listener)) server->listener.closed = true;

  runtime_close_handle((uv_handle_t *)&server->sigint_handle);
  runtime_close_handle((uv_handle_t *)&server->sigterm_handle);
  runtime_close_handle((uv_handle_t *)&server->drain_timer);
}

static void runtime_close_idle_connections(server_runtime_t *server) {
  for (ant_conn_t *conn = server->listener.connections, *next; conn; conn = next) {
    server_conn_t *cs = ant_conn_get_user_data(conn);
    next = conn->next;

    if (!cs) continue;
    if (!cs->rejected && (cs->active_req || is_object_type(cs->websocket_obj) || ant_conn_buffer_len(conn) > 0)) continue;
    if (!ant_conn_is_closing(conn)) ant_conn_close(conn);
  }
}

static void runtime_begin_stop(server_runtime_t *server, bool force) {
  if (server->stopped) return;
  if (force) server->force_stop = true;

  server->stopping = true;
  ant_listener_stop(&server->listener, server->force_stop);
  if (!server->force_stop) runtime_close_idle_connections(server);

  runtime_close_handle((uv_handle_t *)&server->sigint_handle);
  runtime_close_handle((uv_handle_t *)&server->sigterm_handle);
  server_maybe_finish_stop(server);
}

static void runtime_on_signal(uv_signal_t *handle, int signum) {
  runtime_begin_stop(handle->data, false);
}

static void runtime_adopt_listener_address(server_runtime_t *server) {
  char name[1024];
  size_t len = sizeof(name);

  if (server->listener.kind == ANT_LISTENER_KIND_PIPE) {
    if (uv_pipe_getsockname(&server->listener.handle.pipe, name, &len) == 0 && len > 0)
      server->config.unix_path = strndup(name, len);
    return;
  }

  struct sockaddr_storage addr;
  int addr_len = sizeof(addr);
  if (uv_tcp_getsockname(&server->listener.handle.tcp, (struct sockaddr *)&addr, &addr_len) != 0) return;
  if (uv_ip_name((struct sockaddr *)&addr, name, sizeof(name)) != 0) return;

  char *hostname = strdup(name);
  if (!hostname) return;

  free(server->config.hostname);
  server->config.hostname = hostname;
}

static ant_value_t runtime_listen_error(ant_t *js, int status, const server_config_t *config) {
  const char *code = uv_err_name(status);
  const char *message = uv_strerror(status);
  ant_value_t props = Ant_Object_CreateBare(js);

  js_set(js, props, "code", js_mkstr(js, code, strlen(code)));
  js_set(js, props, "errno", Ant_Value_FromNumber(status));
  js_set(js, props, "syscall", Ant_String_FromLiteral(js, "listen"));

  if (config->unix_path) {
    js_set(js, props, "path", js_mkstr(js, config->unix_path, strlen(config->unix_path)));
    return js_mkerr_props(js, JS_ERR_GENERIC, props, "%s: %s, listen %s", code, message, config->unix_path);
  }

  js_set(js, props, "address", js_mkstr(js, config->hostname, strlen(config->hostname)));
  js_set(js, props, "port", Ant_Value_FromNumber(config->port));

  return js_mkerr_props(
    js, JS_ERR_GENERIC, props, "%s: %s, listen %s:%d",
    code, message, config->hostname, config->port
  );
}

static ant_value_t runtime_listen(server_runtime_t *server) {
  ant_t *js = server->js;
  server_config_t *config = &server->config;
  int rc = 0;

  if (config->fd >= 0) {
    if (Ant_Net_ListenPolicy_Restricted(js)) return js_mkerr_typed(
      js, JS_ERR_TYPE | JS_ERR_NO_STACK,
      "sandbox listen on an inherited fd is not supported; use a fixed port with --forward <port>"
    );

    free(config->unix_path);
    config->unix_path = NULL;

    rc = ant_listener_listen_fd(
      &server->listener, server->loop, config->fd,
      LISTEN_BACKLOG, config->idle_timeout_ms, &server_conn_callbacks, server
    );
    if (rc == 0) runtime_adopt_listener_address(server);
  } else if (config->unix_path) {
    rc = ant_listener_listen_pipe(
      &server->listener, server->loop, config->unix_path,
      LISTEN_BACKLOG, config->idle_timeout_ms, &server_conn_callbacks, server
    );
  } else {
    if (!Ant_Net_ListenPolicy_PortAllowed(js, config->port)) return js_mkerr_typed(
      js, JS_ERR_TYPE | JS_ERR_NO_STACK,
      "sandbox listen on port %d requires --forward %d or --forward <host>:%d",
      config->port, config->port, config->port
    );

    rc = ant_listener_listen_tcp(
      &server->listener, server->loop, config->hostname, config->port,
      LISTEN_BACKLOG, false, config->idle_timeout_ms, &server_conn_callbacks, server
    );
  }

  return rc == 0 ? Ant_Value_Undefined : runtime_listen_error(js, rc, config);
}

static ant_value_t runtime_request_ip(ant_params_t) {
  server_runtime_t *server = js_get_native(call_func, SERVER_RUNTIME_NATIVE_TAG);
  if (!server || nargs < 1) return Ant_Value_Null;

  server_request_t *req = server_request_find(server, args[0]);
  if (!req || !req->conn || !ant_conn_has_remote_addr(req->conn)) return Ant_Value_Null;

  const char *address = ant_conn_remote_addr(req->conn);
  ant_value_t out = Ant_Object_Create(js);

  js_set(js, out, "address", js_mkstr(js, address, strlen(address)));
  js_set(js, out, "port", Ant_Value_FromNumber(ant_conn_remote_port(req->conn)));

  return out;
}

static ant_value_t runtime_timeout(ant_params_t) {
  server_runtime_t *server = js_get_native(call_func, SERVER_RUNTIME_NATIVE_TAG);
  if (!server || nargs < 2 || vtype(args[1]) != kTypeNumber) return Ant_Value_Undefined;

  server_request_t *req = server_request_find(server, args[0]);
  if (!req || !req->conn) return Ant_Value_Undefined;

  int seconds = (int)Ant_Value_AsNumberUnchecked(args[1]);
  ant_conn_set_timeout_ms(req->conn, seconds > 0 ? (uint64_t)seconds * 1000 : 0);

  return Ant_Value_Undefined;
}

static ant_value_t runtime_stop(ant_params_t) {
  server_runtime_t *server = js_get_native(call_func, SERVER_RUNTIME_NATIVE_TAG);
  bool force = nargs > 0 && js_truthy(js, args[0]);

  if (!server) {
    ant_value_t promise = js_mkpromise(js);
    js_resolve_promise(js, promise, Ant_Value_Undefined);
    return promise;
  }

  ant_value_t promise = js_get_slot(server->server_ctx, SLOT_DATA);
  if (vtype(promise) != kTypePromise) {
    promise = js_mkpromise(js);
    js_set_slot_wb(js, server->server_ctx, SLOT_DATA, promise);
    if (server->stopped) js_resolve_promise(js, promise, Ant_Value_Undefined);
  }

  runtime_begin_stop(server, force);
  return promise;
}

static ant_value_t runtime_reload(ant_params_t) {
  server_runtime_t *server = js_get_native(call_func, SERVER_RUNTIME_NATIVE_TAG);

  if (!server || server->stopping) return js_mkerr(js, "server is not running");
  if (nargs < 1 || !is_object_type(args[0]))
    return js_mkerr_typed(js, JS_ERR_TYPE, "server reload options must be an object");

  ant_value_t fetch = js_get(js, args[0], "fetch");
  if (!is_callable(fetch))
    return js_mkerr_typed(js, JS_ERR_TYPE, "server reload fetch must be a function");

  server->export_obj = args[0];
  server->fetch_fn = fetch;

  return Ant_Value_Undefined;
}

static ant_value_t runtime_url(ant_t *js, const server_config_t *config) {
  const char *host = config->hostname;
  bool bracket = strchr(host, ':') && host[0] != '[';

  size_t cap = strlen(host) + sizeof("http://[]:65535");
  char *url = malloc(cap);
  if (!url) return Ant_Value_Undefined;

  int len = bracket
    ? snprintf(url, cap, "http://[%s]:%d", host, config->port)
    : snprintf(url, cap, "http://%s:%d", host, config->port);

  ant_value_t value = js_mkstr(js, url, (size_t)len);
  free(url);

  return value;
}

#define RUNTIME_METHOD(server, name, fn, arity) ({                                                        \
  ant_value_t _method = Ant_Function_CreateWithData((server)->js, fn, name, arity, (server)->server_ctx); \
  js_set_native(_method, (server), SERVER_RUNTIME_NATIVE_TAG);                                            \
  js_set((server)->js, (server)->server_ctx, name, _method);                                              \
})

static void runtime_create_context(server_runtime_t *server) {
  ant_t *js = server->js;
  const server_config_t *config = &server->config;
  ant_value_t ctx = Ant_Object_Create(js);

  server->server_ctx = ctx;
  js_set_native(ctx, server, SERVER_RUNTIME_NATIVE_TAG);
  js_set_finalizer(ctx, runtime_finalize);
  Ant_List_Insert(&js->server_runtimes, server);

  js_set(js, ctx, "hostname", js_mkstr(js, config->hostname, strlen(config->hostname)));
  js_set(js, ctx, "port", Ant_Value_FromNumber(config->port));

  if (config->unix_path) js_set(js, ctx, "unix", js_mkstr(js, config->unix_path, strlen(config->unix_path)));
  else {
    ant_value_t url = runtime_url(js, config);
    if (vtype(url) == kTypeString) js_set(js, ctx, "url", url);
  }

  RUNTIME_METHOD(server, "requestIP", runtime_request_ip, 1);
  RUNTIME_METHOD(server, "timeout", runtime_timeout, 2);
  RUNTIME_METHOD(server, "stop", runtime_stop, 1);
  RUNTIME_METHOD(server, "reload", runtime_reload, 1);
  RUNTIME_METHOD(server, "upgradeWebSocket", server_upgrade_websocket, 2);

  js_set(js, ctx, "eventSource", Ant_Function_Create(server_event_source));
}

static server_runtime_t *runtime_find_reloadable(ant_t *js, const server_config_t *next, uint32_t generation) {
  for (server_runtime_t *server = js->server_runtimes; server; server = server->next) {
    const server_config_t *config = &server->config;
    if (server->stopping || server->generation >= generation) continue;

    if (next->fd >= 0 || config->fd >= 0) {
      if (config->fd == next->fd) return server;
    } else if (next->unix_path) {
      if (config->unix_path && strcmp(config->unix_path, next->unix_path) == 0) return server;
    } else if (
      !config->unix_path && next->port != 0 && config->port == next->port &&
      strcmp(config->hostname, next->hostname) == 0
    ) return server;
  }

  return NULL;
}

static void runtime_reload_in_place(
  server_runtime_t *server, const server_config_t *next,
  ant_value_t export_obj, ant_value_t fetch, uint32_t generation
) {
  server_config_t *config = &server->config;

  server->export_obj = export_obj;
  server->fetch_fn = fetch;
  server->generation = generation;

  config->request_timeout_ms = next->request_timeout_ms;
  config->websocket_idle_timeout_ms = next->websocket_idle_timeout_ms;
  config->websocket_max_payload_len = next->websocket_max_payload_len;
  config->websocket_per_message_deflate = next->websocket_per_message_deflate;
  config->max_request_body_size = next->max_request_body_size;
}

ant_value_t Ant_Server_StartFromExport(ant_t *js, ant_value_t default_export) {
  if (!is_object_type(default_export))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Module does not export a fetch handler");

  ant_value_t fetch = js_get(js, default_export, "fetch");
  uint32_t generation = ant_watch_generation(js);
  server_config_t config;

  ant_value_t error = server_config_parse(js, default_export, &config);
  if (is_err(error)) return error;

  server_runtime_t *running = runtime_find_reloadable(js, &config, generation);
  if (running) {
    runtime_reload_in_place(running, &config, default_export, fetch, generation);
    server_config_free(&config);
    return running->server_ctx;
  }

  server_runtime_t *server = calloc(1, sizeof(*server));
  if (!server) {
    server_config_free(&config);
    return Ant_Error_CreateOutOfMemory(js);
  }

  server->js = js;
  server->loop = js->loop;
  server->export_obj = default_export;
  server->fetch_fn = fetch;
  server->server_ctx = Ant_Value_Undefined;
  server->config = config;
  server->generation = generation;

  uv_signal_init(server->loop, &server->sigint_handle);
  uv_signal_init(server->loop, &server->sigterm_handle);
  uv_timer_init(server->loop, &server->drain_timer);

  server->sigint_handle.data = server;
  server->sigterm_handle.data = server;
  server->drain_timer.data = server;
  server->open_handles = 3;

  error = runtime_listen(server);
  if (is_err(error)) {
    runtime_abort_start(server);
    return error;
  }

  server->config.port = ant_listener_port(&server->listener);

  if (!js->worker) {
    uv_signal_start(&server->sigint_handle, runtime_on_signal, SIGINT);
    uv_signal_start(&server->sigterm_handle, runtime_on_signal, SIGTERM);
  }

  runtime_create_context(server);
  return server->server_ctx;
}

static bool runtime_export_has_fetch(ant_t *js, ant_value_t default_export, bool *looks_like_config) {
  static const char *const config_keys[] = {
    "port", "hostname", "idleTimeout", "requestTimeout", "websocket", "unix", "fd", "tls",
  };

  *looks_like_config = false;
  if (!is_object_type(default_export)) return false;

  ant_value_t fetch = js_get(js, default_export, "fetch");
  if (is_callable(fetch)) return true;

  *looks_like_config = !is_undefined(fetch);
  for (size_t i = 0; i < sizeof(config_keys) / sizeof(config_keys[0]) && !*looks_like_config; i++)
    *looks_like_config = !is_undefined(js_get(js, default_export, config_keys[i]));

  return false;
}

static bool runtime_running_current(ant_t *js) {
  uint32_t generation = ant_watch_generation(js);
  for (server_runtime_t *server = js->server_runtimes; server; server = server->next)
    if (!server->stopped && server->generation == generation) return true;
  return false;
}

int Ant_Server_MaybeStartFromExport(ant_t *js, ant_value_t default_export) {
  bool looks_like_config = false;
  if (runtime_running_current(js)) return EXIT_SUCCESS;

  if (!runtime_export_has_fetch(js, default_export, &looks_like_config)) {
    if (!looks_like_config) return EXIT_SUCCESS;
    server_log_error("Module does not export a fetch handler");
    return EXIT_FAILURE;
  }

  ant_value_t result = Ant_Server_StartFromExport(js, default_export);
  if (!is_err(result)) return EXIT_SUCCESS;

  print_error_value(js, result, Ant_Value_Undefined, NULL);
  return EXIT_FAILURE;
}

void cleanup_server_module(ant_t *js) {
  for (server_runtime_t *server = js->server_runtimes, *next; server; server = next) {
    next = server->next;
    runtime_begin_stop(server, true);
  }
}

void gc_mark_server(ant_t *js, gc_mark_fn mark) {
  for (server_runtime_t *server = js->server_runtimes; server; server = server->next) {
    mark(js, server->export_obj);
    mark(js, server->fetch_fn);
    mark(js, server->server_ctx);

    for (server_request_t *req = server->requests; req; req = req->next) {
      mark(js, req->request_obj);
      mark(js, req->response_obj);
      mark(js, req->response_promise);
      mark(js, req->response_reader);
      mark(js, req->response_read_promise);
      mark(js, req->on_chunk);
      mark(js, req->on_chunk_error);
      mark(js, req->body_stream);
      mark(js, req->body_pull);
      mark(js, req->body_cancel);
      mark(js, req->body_waiter);
    }

    for (ant_conn_t *conn = server->listener.connections; conn; conn = conn->next) {
      server_conn_t *cs = ant_conn_get_user_data(conn);
      if (cs && is_object_type(cs->websocket_obj)) mark(js, cs->websocket_obj);
    }
  }
}
