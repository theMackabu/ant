#include <compat.h> // IWYU pragma: keep

#include <stdbool.h>
#include <stddefer.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#endif

#if defined(__APPLE__)
#include <dlfcn.h>
#elif defined(_WIN32)
#include <wincrypt.h>
#undef X509_NAME
#undef X509_EXTENSIONS
#undef X509_CERT_PAIR
#undef PKCS7_ISSUER_AND_SERIAL
#undef PKCS7_SIGNER_INFO
#undef OCSP_REQUEST
#undef OCSP_RESPONSE
#else
#include <unistd.h>
#endif

#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#include <tlsuv/tlsuv.h>
#include <tlsuv/listener.h>
#include <tlsuv/tls_engine.h>

#include "ant.h"
#include "cfunc.h"
#include "list.h"
#include "internal.h"
#include "ptr.h"
#include "errors.h"
#include "descriptors.h"

#include "gc/modules.h"
#include "net/listen_policy.h"
#include "modules/async_context.h"
#include "modules/microtasks.h"
#include "modules/tls.h"
#include "modules/buffer.h"
#include "modules/events.h"
#include "modules/net.h"
#include "modules/stream.h"
#include "silver/call.h"

typedef struct ant_tls_context_wrap_s {
  ant_value_t obj;
  tls_context *ctx;
  tlsuv_private_key_t key;
  tlsuv_certificate_t cert;
  unsigned refs;
  bool has_ca;
  bool closed;
} ant_tls_context_wrap_t;

typedef struct tls_write_req_s {
  uv_write_t req;
  ant_tls_socket_t *socket;
  struct tls_write_req_s *next;
  ant_value_t callback;
  char *data;
  size_t len;
} tls_write_req_t;

struct ant_tls_socket_s {
  ant_t *js;
  ant_value_t obj;
  tlsuv_stream_t stream;
  uv_connect_t connect_req;
  uv_timer_t timeout_timer;
  tls_context *ctx;
  ant_tls_context_wrap_t *ctx_wrap;
  ant_value_t secure_context;
  char *host;
  char *servername;
  const char *authorization_error;
  int port;
  char **alpn_protocols;
  int alpn_count;
  tls_write_req_t *writes;
  tls_write_req_t *pending_writes;
  tls_write_req_t *pending_writes_tail;
  ant_tls_server_t *server;
  const char *family;
  ant_tls_socket_t *next;
  ant_tls_socket_t **pprev;
  uint64_t timeout_ms;
  uint64_t timeout_deadline;
  uint64_t timer_fires_at;
  size_t timeout_queued;
  uint64_t bytes_read;
  uint64_t bytes_written;
  ant_value_t hook_error;
  bool owns_ctx;
  bool authorized;
  bool sni_pending;
  bool hook_failed;
  bool connecting;
  bool destroyed;
  bool closing;
  bool stream_closed;
  bool timer_init;
  bool timer_closing;
  bool had_error;
  bool read_eof;
  bool read_done;
  bool read_paused;
  bool write_ended;
  bool shutting_down;
};

struct ant_tls_server_s {
  ant_t *js;
  ant_value_t obj;
  ant_value_t secure_context;
  ant_value_t sni_callback;
  ant_value_t alpn_callback;
  ant_tls_context_wrap_t *ctx_wrap;
  tlsuv_listener_t listener;
  char **alpn_protocols;
  int alpn_count;
  int connections;
  ant_tls_server_t *next;
  ant_tls_server_t **pprev;
  bool listening;
  bool closing;
  bool listener_open;
  bool unref;
  bool request_cert;
};

static constexpr uint32_t TLS_CONTEXT_NATIVE_TAG = Ant_NativeTag("TLSC");
static constexpr uint32_t TLS_SOCKET_NATIVE_TAG = Ant_NativeTag("TLSK");
static constexpr uint32_t TLS_SERVER_NATIVE_TAG = Ant_NativeTag("TLSS");

static void tls_context_dispose(ant_tls_context_wrap_t *wrap) {
  if (!wrap) return;

  if (wrap->cert && wrap->cert->free) wrap->cert->free(wrap->cert);
  if (wrap->key && wrap->key->free) wrap->key->free(wrap->key);
  if (wrap->ctx && wrap->ctx->free_ctx) wrap->ctx->free_ctx(wrap->ctx);

  wrap->cert = NULL;
  wrap->key = NULL;
  wrap->ctx = NULL;
}

static void tls_context_free(ant_tls_context_wrap_t *wrap) {
  if (!wrap || wrap->closed) return;
  wrap->closed = true;
  if (wrap->refs > 0) return;
  tls_context_dispose(wrap);
}

static void tls_context_retain(ant_tls_context_wrap_t *wrap) {
  if (wrap) wrap->refs++;
}

static void tls_context_release(ant_tls_context_wrap_t *wrap) {
  if (!wrap || wrap->refs == 0) return;
  wrap->refs--;
  if (wrap->refs == 0 && wrap->closed) tls_context_dispose(wrap);
}

static ant_tls_context_wrap_t *tls_context_data(ant_value_t value) {
  return (ant_tls_context_wrap_t *)js_get_native(value, TLS_CONTEXT_NATIVE_TAG);
}

static ant_tls_socket_t *tls_socket_data(ant_value_t value) {
  return (ant_tls_socket_t *)js_get_native(value, TLS_SOCKET_NATIVE_TAG);
}

static void tls_add_active_socket(ant_tls_socket_t *socket) {
  if (socket) Ant_List_Insert(&socket->js->tls_sockets, socket);
}

static ant_tls_socket_t *tls_require_socket(ant_t *js, ant_value_t this_val) {
  ant_tls_socket_t *socket = tls_socket_data(this_val);
  if (!socket) {
    js_mkerr_typed(js, JS_ERR_TYPE, "Invalid TLS socket");
    return NULL;
  }
  return socket;
}

static ant_value_t tls_make_buffer_chunk(ant_t *js, const char *data, size_t len) {
  ArrayBufferData *ab = create_array_buffer_data(js, len);
  if (!ab) return Ant_Error_CreateOutOfMemory(js);
  if (len > 0 && data) memcpy(ab->data, data, len);
  return create_typed_array(js, TYPED_ARRAY_UINT8, ab, 0, len, js->builtins.buffer_proto);
}

static void tls_socket_sync_state(ant_tls_socket_t *socket) {
  ant_t *js = NULL;
  const char *ready_state = "open";

  if (!socket || !is_object_type(socket->obj)) return;
  js = socket->js;
  if (socket->destroyed) ready_state = "closed";
  else if (socket->connecting) ready_state = "opening";

  js_set(js, socket->obj, "encrypted", Ant_Value_True);
  js_set(js, socket->obj, "authorized", Ant_Value_FromBool(socket->authorized));
  js_set(js, socket->obj, "authorizationError",
    socket->authorization_error
      ? js_mkstr(js, socket->authorization_error, strlen(socket->authorization_error))
      : Ant_Value_Null);
  js_set(js, socket->obj, "secureConnecting", Ant_Value_FromBool(socket->connecting));
  js_set(js, socket->obj, "connecting", Ant_Value_FromBool(socket->connecting));
  
  stream_set_destroyed(js, socket->obj, socket->destroyed);
  stream_set_readable(js, socket->obj, !socket->destroyed);
  
  js_set(js, socket->obj, "writable", Ant_Value_FromBool(!socket->destroyed));
  js_set(js, socket->obj, "writableNeedDrain", Ant_Value_False);
  js_set(js, socket->obj, "readyState", js_mkstr(js, ready_state, strlen(ready_state)));
  js_set(js, socket->obj, "timeout", Ant_Value_FromNumber((double)socket->timeout_ms));
  js_set(js, socket->obj, "bytesRead", Ant_Value_FromNumber((double)socket->bytes_read));
  js_set(js, socket->obj, "bytesWritten", Ant_Value_FromNumber((double)socket->bytes_written));
  js_set(js, socket->obj, "remoteAddress", socket->host ? js_mkstr(js, socket->host, strlen(socket->host)) : Ant_Value_Undefined);
  js_set(js, socket->obj, "remotePort", socket->port > 0 ? Ant_Value_FromNumber((double)socket->port) : Ant_Value_Undefined);
  js_set(js, socket->obj, "remoteFamily", js_mkstr(js, socket->family, strlen(socket->family)));
}

static void tls_define_default_socket_state(ant_t *js, ant_value_t obj) {
  if (!is_object_type(obj)) return;
  if (vtype(js_get(js, obj, "encrypted")) == kTypeUndefined) js_set(js, obj, "encrypted", Ant_Value_True);
  if (vtype(js_get(js, obj, "authorized")) == kTypeUndefined) js_set(js, obj, "authorized", Ant_Value_True);
  if (vtype(js_get(js, obj, "authorizationError")) == kTypeUndefined) js_set(js, obj, "authorizationError", Ant_Value_Null);
  if (vtype(js_get(js, obj, "secureConnecting")) == kTypeUndefined) js_set(js, obj, "secureConnecting", Ant_Value_False);
  if (vtype(js_get(js, obj, "allowHalfOpen")) == kTypeUndefined) js_set(js, obj, "allowHalfOpen", Ant_Value_False);
}

static void tls_free_alpn(char ***protocols, int *count) {
  if (!*protocols) return;
  for (int i = 0; i < *count; i++) free((*protocols)[i]);
  free(*protocols);
  *protocols = NULL;
  *count = 0;
}

static void tls_server_maybe_release(ant_tls_server_t *server) {
  bool emit_close = server->closing;
  ant_t *js = server->js;

  if (server->listener_open || server->connections > 0) return;
  server->closing = false;
  
  Ant_List_Remove(server);
  if (!emit_close) return;

  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, server->obj);
  ant_host_async_scope_t host_scope;
  Ant_AsyncContext_EnterHostResource(js, &host_scope, server->obj);
  eventemitter_emit_args(js, server->obj, "close", NULL, 0);
  Ant_AsyncContext_LeaveHostResource(js, &host_scope);
}

static void tls_server_socket_closed(ant_tls_server_t *server) {
  server->connections--;
  tls_server_maybe_release(server);
}

static void tls_socket_release(ant_tls_socket_t *socket) {
  ant_tls_server_t *server = socket->server;

  Ant_List_Remove(socket);
  tls_free_alpn(&socket->alpn_protocols, &socket->alpn_count);

  if (socket->ctx_wrap) tls_context_release(socket->ctx_wrap);
  if (socket->owns_ctx && socket->ctx && socket->ctx->free_ctx)
    socket->ctx->free_ctx(socket->ctx);

  socket->ctx_wrap = NULL;
  socket->ctx = NULL;
  socket->owns_ctx = false;
  socket->secure_context = Ant_Value_Undefined;
  socket->hook_error = Ant_Value_Undefined;
  socket->server = NULL;
  
  if (server) tls_server_socket_closed(server);
}

static void tls_socket_maybe_release(ant_tls_socket_t *socket) {
  if (!socket || !socket->stream_closed || socket->timer_init) return;
  tls_socket_release(socket);
}

static void tls_socket_free(ant_tls_socket_t *socket) {
  if (!socket) return;
  tls_socket_release(socket);
  
  if (is_object_type(socket->obj))
    js_clear_native(socket->obj, TLS_SOCKET_NATIVE_TAG);
  
  free(socket->host);
  free(socket->servername);
  free(socket);
}

static void tls_socket_finalize(ant_t *js, ant_object_t *obj) {
  ant_tls_socket_t *socket = tls_socket_data(js_obj_from_ptr(obj));
  if (socket && !Ant_List_IsLinked(socket)) tls_socket_free(socket);
}

static void tls_socket_restart_timer(ant_tls_socket_t *socket);

static void tls_socket_timeout_cb(uv_timer_t *handle) {
  ant_tls_socket_t *socket = (ant_tls_socket_t *)handle->data;
  if (!socket || socket->closing || socket->destroyed || socket->timeout_deadline == 0) return;

  uint64_t now = uv_now(handle->loop);
  if (socket->timeout_deadline > now) {
    socket->timer_fires_at = socket->timeout_deadline;
    uv_timer_start(handle, tls_socket_timeout_cb, socket->timeout_deadline - now, 0);
    return;
  }

  // a queued write that is still draining is activity
  size_t queued = tlsuv_stream_get_write_queue_size(&socket->stream);
  if (queued > 0 && queued != socket->timeout_queued) {
    tls_socket_restart_timer(socket);
    return;
  }

  socket->timeout_deadline = 0;
  net_emit_timeout(socket->js, socket->obj);
}

static void tls_socket_restart_timer(ant_tls_socket_t *socket) {
  if (!socket || socket->closing || socket->destroyed) return;
  if (socket->timeout_ms == 0) {
    socket->timeout_deadline = 0;
    if (socket->timer_init && !socket->timer_closing) uv_timer_stop(&socket->timeout_timer);
    return;
  }

  if (!socket->timer_init) {
    uv_timer_init(socket->js->loop, &socket->timeout_timer);
    socket->timeout_timer.data = socket;
    uv_unref((uv_handle_t *)&socket->timeout_timer);
    socket->timer_init = true;
  }

  socket->timeout_queued = tlsuv_stream_get_write_queue_size(&socket->stream);
  uv_update_time(socket->js->loop);
  socket->timeout_deadline = uv_now(socket->js->loop) + socket->timeout_ms;
  if (uv_is_active((uv_handle_t *)&socket->timeout_timer) && socket->timer_fires_at <= socket->timeout_deadline) return;

  socket->timer_fires_at = socket->timeout_deadline;
  uv_timer_start(&socket->timeout_timer, tls_socket_timeout_cb, socket->timeout_ms, 0);
}

static void tls_socket_timer_close_cb(uv_handle_t *handle) {
  ant_tls_socket_t *socket = (ant_tls_socket_t *)handle->data;
  if (!socket) return;
  socket->timer_init = false;
  socket->timer_closing = false;
  tls_socket_maybe_release(socket);
}

static void tls_socket_close_cb(uv_handle_t *handle) {
  tlsuv_stream_t *tls_stream = (tlsuv_stream_t *)handle;
  ant_tls_socket_t *socket = tls_stream ? (ant_tls_socket_t *)tls_stream->data : NULL;
  
  ant_t *js = socket ? socket->js : NULL;
  ant_value_t had_error = 0;
  if (!socket || !js) return;

  socket->destroyed = true;
  socket->connecting = false;
  socket->closing = false;
  socket->stream_closed = true;
  
  tls_socket_sync_state(socket);
  had_error = Ant_Value_FromBool(socket->had_error);
  
  ant_host_async_scope_t host_scope;
  Ant_AsyncContext_EnterHostResource(js, &host_scope, socket->obj);
  eventemitter_emit_args(js, socket->obj, "close", &had_error, 1);
  Ant_AsyncContext_LeaveHostResource(js, &host_scope);
  tls_socket_maybe_release(socket);
}

static void tls_socket_fail_pending_writes(ant_tls_socket_t *socket, ant_value_t err) {
  ant_t *js = socket->js;
  tls_write_req_t *write = socket->pending_writes;
  socket->pending_writes = NULL;
  socket->pending_writes_tail = NULL;

  while (write) {
    tls_write_req_t *next = write->next;
    if (is_callable(write->callback)) queue_next_tick_with_args(js, write->callback, &err, 1);
    free(write->data);
    free(write);
    write = next;
  }
}

static void tls_socket_close(ant_tls_socket_t *socket) {
  if (!socket || socket->closing || socket->destroyed) return;
  
  if (socket->pending_writes) {
    const char *code = "ERR_SOCKET_CLOSED_BEFORE_CONNECTION";
    ant_value_t err = Ant_Error_Create(socket->js, JS_ERR_GENERIC, "Socket closed before the connection was established");
    js_set(socket->js, err, "code", js_mkstr(socket->js, code, strlen(code)));
    tls_socket_fail_pending_writes(socket, err);
  }
  
  socket->closing = true;
  socket->timeout_deadline = 0;
  if (socket->timer_init && !socket->timer_closing) {
    socket->timer_closing = true;
    uv_timer_stop(&socket->timeout_timer);
    uv_close((uv_handle_t *)&socket->timeout_timer, tls_socket_timer_close_cb);
  }
  tlsuv_stream_close(&socket->stream, tls_socket_close_cb);
}

static bool tls_value_bytes(
  ant_t *js,
  ant_value_t value,
  const char **bytes_out,
  size_t *len_out,
  ant_value_t *error_out
) {
  ant_value_t str_value = 0;
  const uint8_t *buffer_bytes = NULL;

  if (error_out) *error_out = Ant_Value_Undefined;
  if (bytes_out) *bytes_out = NULL;
  if (len_out) *len_out = 0;

  if (vtype(value) == kTypeUndefined || vtype(value) == kTypeNull) return true;
  if (buffer_source_get_bytes(js, value, &buffer_bytes, len_out)) {
    if (bytes_out) *bytes_out = (const char *)buffer_bytes;
    return true;
  }

  str_value = js_tostring_val(js, value);
  if (is_err(str_value)) {
    if (error_out) *error_out = str_value;
    return false;
  }

  if (!bytes_out || !len_out) return true;
  *bytes_out = js_getstr(js, str_value, len_out);
  
  if (!*bytes_out) {
    if (error_out) *error_out = js_mkerr_typed(js, JS_ERR_TYPE, "Invalid TLS input");
    return false;
  }

  return true;
}

static ant_value_t tls_stream_error(ant_tls_socket_t *socket, int status, const char *syscall) {
  const char *detail = tlsuv_stream_get_error(&socket->stream);
  const char *reason = status < 0 ? uv_strerror(status) : NULL;
  bool specific = detail && *detail && (!reason || strcmp(detail, reason) != 0);

  if (specific) return Ant_Error_Create(socket->js, JS_ERR_TYPE, detail);
  if (!syscall) return Ant_Error_Create(socket->js, JS_ERR_TYPE, reason ? reason : "TLS handshake failed");

  bool connecting = strcmp(syscall, "connect") == 0;
  return net_syscall_error(socket->js, status, syscall, connecting ? socket->host : NULL, connecting ? socket->port : 0);
}

// tlsuv tries PEM input as a file name first, so it has to be NUL-terminated
static bool tls_pem_copy(const char **bytes, size_t len, char **copy) {
  if (!*bytes) return true;
  *copy = malloc(len + 1);
  if (!*copy) return false;
  memcpy(*copy, *bytes, len);
  (*copy)[len] = '\0';
  *bytes = *copy;
  return true;
}

static void tls_pem_free(char *copy, size_t len) {
  if (!copy) return;
  OPENSSL_cleanse(copy, len);
  free(copy);
}

static ant_value_t js_tls_context_close(ant_params_t) {
  ant_tls_context_wrap_t *wrap = tls_context_data(call_this);
  if (!wrap) return call_this;
  tls_context_free(wrap);
  js_clear_native(wrap->obj, TLS_CONTEXT_NATIVE_TAG);
  return call_this;
}

static void tls_init_context_proto(ant_t *js) {
  if (js->builtins.tls_context_proto && js->builtins.tls_context_ctor) return;

  if (!js->builtins.tls_context_proto) {
    js->builtins.tls_context_proto = Ant_Object_CreateBare(js);
    js_set(js, js->builtins.tls_context_proto, "close", Ant_Function_Create(js_tls_context_close));
    js_set_tostringtag(js, js->builtins.tls_context_proto, js_mkstr(js, "SecureContext", 13));
  }
}

static void tls_write_remove(ant_tls_socket_t *socket, tls_write_req_t *write) {
  tls_write_req_t **it = NULL;
  if (!socket || !write) return;
  for (it = &socket->writes; *it; it = &(*it)->next) {
  if (*it == write) {
    *it = write->next;
    write->next = NULL;
    return;
  }}
}

static void tls_socket_finish_writes(ant_tls_socket_t *socket) {
  if (!socket || !socket->write_ended || socket->writes || socket->pending_writes || socket->connecting) return;
  
  if (!socket->shutting_down) {
    socket->shutting_down = true;
    if (tlsuv_stream_shutdown(&socket->stream) != 0) { tls_socket_close(socket); return; }
  }
  
  if (socket->read_done) tls_socket_close(socket);
}

static void tls_socket_on_read_end(ant_t *js, ant_value_t stream_obj) {
  ant_tls_socket_t *socket = tls_socket_data(stream_obj);
  if (!socket) return;
  
  socket->read_done = true;
  if (socket->shutting_down) tls_socket_close(socket);
}

static void tls_socket_write_cb(uv_write_t *req, int status) {
  tls_write_req_t *write = (tls_write_req_t *)req;
  ant_tls_socket_t *socket = write ? write->socket : NULL;
  
  ant_t *js = socket ? socket->js : NULL;
  if (!socket || !js) return;

  // the request is the callback's only root once it is off the list
  GC_ROOT_SCOPE(root_mark, js);
  ant_value_t callback = write->callback;
  GC_ROOT_PIN(js, callback);
  tls_write_remove(socket, write);
  if (status < 0) {
    // closing the socket cancels its queued writes, which only their callbacks hear about
    bool canceled = socket->closing || socket->destroyed;
    ant_value_t err = canceled
      ? net_syscall_error(js, UV_ECANCELED, "write", NULL, 0)
      : tls_stream_error(socket, status, "write");
    GC_ROOT_PIN(js, err);

    ant_host_async_scope_t host_scope;
    Ant_AsyncContext_EnterHostResource(js, &host_scope, socket->obj);
    if (is_callable(callback)) sv_call_value(js, callback, Ant_Value_Undefined, &err, 1);
    if (socket->closing || socket->destroyed) canceled = true;
    if (!canceled) {
      socket->had_error = true;
      eventemitter_report_error(js, socket->obj, err);
    }
    Ant_AsyncContext_LeaveHostResource(js, &host_scope);
    if (!canceled) tls_socket_close(socket);
  } else {
    socket->bytes_written += write->len;
    tls_socket_restart_timer(socket);
    tls_socket_sync_state(socket);
    if (is_callable(callback)) {
      ant_host_async_scope_t host_scope;
      Ant_AsyncContext_EnterHostResource(js, &host_scope, socket->obj);
      sv_call_value(js, callback, Ant_Value_Undefined, NULL, 0);
      Ant_AsyncContext_LeaveHostResource(js, &host_scope);
    }
  }

  free(write->data);
  free(write);
  tls_socket_finish_writes(socket);
}

static void tls_alloc_cb(uv_handle_t *handle, size_t suggested_size, uv_buf_t *buf) {
  buf->base = malloc(suggested_size);
  buf->len = suggested_size;
}

static void tls_socket_pause_read(ant_tls_socket_t *socket) {
  if (socket->read_paused || socket->destroyed || socket->closing) return;
  socket->read_paused = true;
  tlsuv_stream_read_stop(&socket->stream);
}

static void tls_socket_on_read(uv_stream_t *stream, ssize_t nread, const uv_buf_t *buf) {
  tlsuv_stream_t *tls_stream = (tlsuv_stream_t *)stream;
  ant_tls_socket_t *socket = tls_stream ? (ant_tls_socket_t *)tls_stream->data : NULL;
  
  defer free(buf ? buf->base : NULL);
  ant_t *js = socket ? socket->js : NULL;
  if (!socket || !js) return;

  if (nread > 0) {
    socket->bytes_read += (uint64_t)nread;
    tls_socket_restart_timer(socket);
    tls_socket_sync_state(socket);
    
    ant_value_t chunk = tls_make_buffer_chunk(js, buf->base, (size_t)nread);
    if (!is_err(chunk)) chunk = stream_readable_push(js, socket->obj, chunk, Ant_Value_Undefined);
    if (chunk == Ant_Value_False) tls_socket_pause_read(socket);
    
    if (is_err(chunk)) {
      chunk = js_take_thrown(js, chunk);
      socket->had_error = true;
      ant_host_async_scope_t host_scope;
      Ant_AsyncContext_EnterHostResource(js, &host_scope, socket->obj);
      eventemitter_report_error(js, socket->obj, chunk);
      Ant_AsyncContext_LeaveHostResource(js, &host_scope);
      tls_socket_close(socket);
    }
  } else if (nread == UV_EOF && !socket->read_eof) {
    socket->read_eof = true;
    stream_readable_end(js, socket->obj);
  } else if (nread < 0 && nread != UV_EOF) {
    ant_value_t err = tls_stream_error(socket, (int)nread, "read");
    socket->had_error = true;
    ant_host_async_scope_t host_scope;
    Ant_AsyncContext_EnterHostResource(js, &host_scope, socket->obj);
    eventemitter_report_error(js, socket->obj, err);
    Ant_AsyncContext_LeaveHostResource(js, &host_scope);
    tls_socket_close(socket);
  }
}

static void tls_socket_resume_read(ant_tls_socket_t *socket) {
  if (!socket->read_paused || socket->read_eof || socket->destroyed || socket->closing) return;
  socket->read_paused = false;
  tlsuv_stream_read_start(&socket->stream, tls_alloc_cb, tls_socket_on_read);
}

static int tls_socket_start_write(ant_tls_socket_t *socket, tls_write_req_t *write) {
  uv_buf_t buf = uv_buf_init(write->data, (unsigned int)write->len);
  write->next = socket->writes;
  socket->writes = write;

  int rc = tlsuv_stream_write(&write->req, &socket->stream, &buf, tls_socket_write_cb);
  if (rc != 0) {
    tls_write_remove(socket, write);
    free(write->data);
    free(write);
  }

  return rc;
}

static void tls_socket_flush_pending_writes(ant_tls_socket_t *socket) {
  while (socket->pending_writes && !socket->closing && !socket->destroyed) {
    tls_write_req_t *write = socket->pending_writes;
    socket->pending_writes = write->next;
    if (!socket->pending_writes) socket->pending_writes_tail = NULL;
    write->next = NULL;

    int rc = tls_socket_start_write(socket, write);
    if (rc != 0) {
      ant_value_t err = tls_stream_error(socket, rc, "write");
      socket->had_error = true;
      eventemitter_report_error(socket->js, socket->obj, err);
      tls_socket_close(socket);
      return;
    }
  }

  if (!socket->closing && !socket->destroyed) tls_socket_finish_writes(socket);
}

static const char *tls_verify_error_code(long result) {
  switch (result) {
    case X509_V_OK: return NULL;
    case X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT: return "UNABLE_TO_GET_ISSUER_CERT";
    case X509_V_ERR_CERT_SIGNATURE_FAILURE: return "CERT_SIGNATURE_FAILURE";
    case X509_V_ERR_CERT_NOT_YET_VALID: return "CERT_NOT_YET_VALID";
    case X509_V_ERR_CERT_HAS_EXPIRED: return "CERT_HAS_EXPIRED";
    case X509_V_ERR_DEPTH_ZERO_SELF_SIGNED_CERT: return "DEPTH_ZERO_SELF_SIGNED_CERT";
    case X509_V_ERR_SELF_SIGNED_CERT_IN_CHAIN: return "SELF_SIGNED_CERT_IN_CHAIN";
    case X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY: return "UNABLE_TO_GET_ISSUER_CERT_LOCALLY";
    case X509_V_ERR_UNABLE_TO_VERIFY_LEAF_SIGNATURE: return "UNABLE_TO_VERIFY_LEAF_SIGNATURE";
    case X509_V_ERR_CERT_CHAIN_TOO_LONG: return "CERT_CHAIN_TOO_LONG";
    case X509_V_ERR_CERT_REVOKED: return "CERT_REVOKED";
    case X509_V_ERR_INVALID_CA: return "INVALID_CA";
    case X509_V_ERR_PATH_LENGTH_EXCEEDED: return "PATH_LENGTH_EXCEEDED";
    case X509_V_ERR_INVALID_PURPOSE: return "INVALID_PURPOSE";
    case X509_V_ERR_CERT_UNTRUSTED: return "CERT_UNTRUSTED";
    case X509_V_ERR_CERT_REJECTED: return "CERT_REJECTED";
    case X509_V_ERR_HOSTNAME_MISMATCH:
    case X509_V_ERR_IP_ADDRESS_MISMATCH: return "ERR_TLS_CERT_ALTNAME_INVALID";
    default: return "UNSPECIFIED";
  }
}

static void tls_socket_on_connect(uv_connect_t *req, int status) {
  ant_tls_socket_t *socket = req ? (ant_tls_socket_t *)req->data : NULL;
  ant_t *js = socket ? socket->js : NULL;
  const char *protocol = NULL;

  if (!socket || !js) return;
  socket->connecting = false;

  if (status < 0) {
    if (socket->closing || socket->destroyed) return;
    ant_value_t err = tls_stream_error(socket, status, "connect");
    socket->had_error = true;
    tls_socket_sync_state(socket);
    tls_socket_fail_pending_writes(socket, err);
    ant_host_async_scope_t host_scope;
    Ant_AsyncContext_EnterHostResource(js, &host_scope, socket->obj);
    eventemitter_report_error(js, socket->obj, err);
    Ant_AsyncContext_LeaveHostResource(js, &host_scope);
    tls_socket_close(socket);
    return;
  }

  if (socket->stream.verify_optional)
    socket->authorization_error = tls_verify_error_code(tlsuv_stream_get_verify_result(&socket->stream));
  socket->authorized = !socket->authorization_error;

  protocol = tlsuv_stream_get_protocol(&socket->stream);
  if (protocol && *protocol)
    js_set(js, socket->obj, "alpnProtocol", js_mkstr(js, protocol, strlen(protocol)));
  else js_set(js, socket->obj, "alpnProtocol", Ant_Value_False);

  tlsuv_stream_read_start(&socket->stream, tls_alloc_cb, tls_socket_on_read);
  tls_socket_restart_timer(socket);
  tls_socket_sync_state(socket);
  ant_host_async_scope_t host_scope;
  Ant_AsyncContext_EnterHostResource(js, &host_scope, socket->obj);
  eventemitter_emit_args(js, socket->obj, "secureConnect", NULL, 0);
  eventemitter_emit_args(js, socket->obj, "connect", NULL, 0);
  Ant_AsyncContext_LeaveHostResource(js, &host_scope);
  tls_socket_flush_pending_writes(socket);
}

static ant_value_t js_tls_socket_write(ant_params_t) {
  ant_tls_socket_t *socket = tls_require_socket(js, call_this);
  net_write_args_t parsed;
  tls_write_req_t *write = NULL;

  if (!socket) return Ant_Exception_Current(js);
  if (socket->destroyed || socket->closing) return Ant_Value_False;

  GC_ROOT_SCOPE(root_mark, js);
  if (!net_parse_write_args(js, args, nargs, &parsed)) return parsed.error;
  GC_ROOT_PIN(js, parsed.encoded_buf);
  GC_ROOT_PIN(js, parsed.callback);
  if (socket->destroyed || socket->closing) return Ant_Value_False;
  
  if (parsed.len == 0) {
    if (is_callable(parsed.callback)) sv_call_value(js, parsed.callback, Ant_Value_Undefined, NULL, 0);
    return Ant_Value_True;
  }

  write = calloc(1, sizeof(*write));
  if (!write) return Ant_Error_CreateOutOfMemory(js);
  write->data = malloc(parsed.len);
  
  if (!write->data) {
    free(write);
    return Ant_Error_CreateOutOfMemory(js);
  }
  
  memcpy(write->data, parsed.bytes, parsed.len);
  write->socket = socket;
  write->callback = Ant_AsyncContext_Capture(js, parsed.callback);
  write->len = parsed.len;
  tls_socket_restart_timer(socket);

  if (socket->connecting || socket->pending_writes) {
    if (socket->pending_writes_tail) socket->pending_writes_tail->next = write;
    else socket->pending_writes = write;
    socket->pending_writes_tail = write;
    return Ant_Value_True;
  }

  bool ok = tls_socket_start_write(socket, write) == 0;
  socket->timeout_queued = tlsuv_stream_get_write_queue_size(&socket->stream);
  return Ant_Value_FromBool(ok);
}

static ant_value_t js_tls_socket_end(ant_params_t) {
  ant_tls_socket_t *socket = tls_require_socket(js, call_this);
  ant_value_t result = call_this;

  if (!socket) return Ant_Exception_Current(js);
  if (nargs > 0 && is_callable(args[0])) {
    socket->write_ended = true;
    tls_socket_finish_writes(socket);
    sv_call_value(js, args[0], Ant_Value_Undefined, NULL, 0);
    return call_this;
  }
  if (nargs > 0) {
    result = js_tls_socket_write(js, args, nargs, Ant_Value_Undefined, call_this, call_func);
    if (is_err(result)) return result;
  }
  
  socket->write_ended = true;
  tls_socket_finish_writes(socket);
  
  return call_this;
}

static ant_value_t js_tls_socket_destroy(ant_params_t) {
  ant_tls_socket_t *socket = tls_require_socket(js, call_this);
  
  if (!socket) return Ant_Exception_Current(js);
  if (socket->destroyed || socket->closing) return call_this;

  if (nargs > 0 && vtype(args[0]) != kTypeUndefined && vtype(args[0]) != kTypeNull) {
    socket->had_error = true;
    eventemitter_report_unhandled_error(js, socket->obj, args[0]);
  }

  tls_socket_close(socket);
  socket->destroyed = true;
  socket->connecting = false;
  tls_socket_sync_state(socket);
  
  return call_this;
}

static ant_value_t js_tls_socket_pause(ant_params_t) {
  ant_tls_socket_t *socket = tls_require_socket(js, call_this);
  if (!socket) return Ant_Exception_Current(js);
  return stream_readable_pause(js, socket->obj);
}

static ant_value_t js_tls_socket_resume(ant_params_t) {
  ant_tls_socket_t *socket = tls_require_socket(js, call_this);
  if (!socket) return Ant_Exception_Current(js);
  if (!stream_is_raw_paused(socket->obj)) tls_socket_resume_read(socket);
  return stream_readable_resume(js, socket->obj);
}

static ant_value_t js_tls_socket__read(ant_params_t) {
  ant_tls_socket_t *socket = tls_require_socket(js, call_this);
  if (!socket) return Ant_Exception_Current(js);
  if (!stream_is_raw_paused(socket->obj)) tls_socket_resume_read(socket);
  return Ant_Value_Undefined;
}

bool tls_is_socket(ant_value_t value) {
  return tls_socket_data(value) != NULL;
}

bool tls_socket_set_raw_paused(ant_value_t value, bool paused) {
  ant_tls_socket_t *socket = tls_socket_data(value);
  if (!socket) return false;
  if (paused) tls_socket_pause_read(socket);
  else tls_socket_resume_read(socket);
  return true;
}

static ant_value_t js_tls_socket_setNoDelay(ant_params_t) {
  ant_tls_socket_t *socket = tls_require_socket(js, call_this);
  bool enable = nargs == 0 || js_truthy(js, args[0]);
  if (!socket) return Ant_Exception_Current(js);
  if (!socket->destroyed && !socket->closing) tlsuv_stream_nodelay(&socket->stream, enable ? 1 : 0);
  return call_this;
}

static ant_value_t js_tls_socket_setKeepAlive(ant_params_t) {
  ant_tls_socket_t *socket = tls_require_socket(js, call_this);
  bool enable = nargs > 0 && js_truthy(js, args[0]);
  unsigned int delay = nargs > 1 && vtype(args[1]) == kTypeNumber ? (unsigned int)(Ant_Value_AsNumberUnchecked(args[1]) / 1000.0) : 0;
  if (!socket) return Ant_Exception_Current(js);
  if (!socket->destroyed && !socket->closing) tlsuv_stream_keepalive(&socket->stream, enable ? 1 : 0, delay);
  return call_this;
}

static ant_value_t js_tls_socket_setTimeout(ant_params_t) {
  ant_tls_socket_t *socket = tls_require_socket(js, call_this);
  if (!socket) return Ant_Exception_Current(js);
  uint64_t timeout = 0;
  ant_value_t error = Ant_Value_Undefined;
  if (!net_parse_timeout(js, nargs > 0 ? args[0] : Ant_Value_Undefined, &timeout, &error)) return error;
  socket->timeout_ms = timeout;
  tls_socket_restart_timer(socket);
  tls_socket_sync_state(socket);
  net_update_timeout_listener(js, socket->obj, timeout, nargs > 1 ? args[1] : Ant_Value_Undefined);
  return call_this;
}

static ant_value_t tls_sockaddr_object(ant_t *js, const struct sockaddr *addr) {
  char host[INET6_ADDRSTRLEN] = {0};
  ant_value_t out = Ant_Object_CreateBare(js);
  bool v6 = addr->sa_family == AF_INET6;
  int port = v6
    ? ntohs(((const struct sockaddr_in6 *)addr)->sin6_port)
    : ntohs(((const struct sockaddr_in *)addr)->sin_port);

  uv_ip_name(addr, host, sizeof(host));
  js_set(js, out, "address", js_mkstr(js, host, strlen(host)));
  js_set(js, out, "family", js_mkstr(js, v6 ? "IPv6" : "IPv4", 4));
  js_set(js, out, "port", Ant_Value_FromNumber((double)port));
  return out;
}

static ant_value_t js_tls_socket_address(ant_params_t) {
  ant_tls_socket_t *socket = tls_require_socket(js, call_this);
  struct sockaddr_storage addr;
  int len = sizeof(addr);

  if (!socket) return Ant_Exception_Current(js);
  if (socket->destroyed || socket->closing || socket->connecting) return Ant_Object_CreateBare(js);
  if (tlsuv_stream_sockname(&socket->stream, (struct sockaddr *)&addr, &len) != 0) return Ant_Object_CreateBare(js);
  return tls_sockaddr_object(js, (struct sockaddr *)&addr);
}

static ant_value_t js_tls_socket_ref(ant_params_t) {
  ant_tls_socket_t *socket = tls_require_socket(js, call_this);
  if (!socket) return Ant_Exception_Current(js);
  if (
    uv_handle_get_type((uv_handle_t *)&socket->stream.watcher) != UV_UNKNOWN_HANDLE &&
    !uv_is_closing((uv_handle_t *)&socket->stream.watcher)
  ) uv_ref((uv_handle_t *)&socket->stream.watcher);
  return call_this;
}

static ant_value_t js_tls_socket_unref(ant_params_t) {
  ant_tls_socket_t *socket = tls_require_socket(js, call_this);
  if (!socket) return Ant_Exception_Current(js);
  if (
    uv_handle_get_type((uv_handle_t *)&socket->stream.watcher) != UV_UNKNOWN_HANDLE &&
    !uv_is_closing((uv_handle_t *)&socket->stream.watcher)
  ) uv_unref((uv_handle_t *)&socket->stream.watcher);
  return call_this;
}

static ant_value_t js_tls_socket_cork(ant_params_t) {
  return call_this;
}

static ant_value_t js_tls_socket_uncork(ant_params_t) {
  return call_this;
}

static ant_value_t js_tls_socket_getProtocol(ant_params_t) {
  ant_tls_socket_t *socket = tls_require_socket(js, call_this);
  const char *protocol = NULL;
  if (!socket) return Ant_Exception_Current(js);
  if (socket->destroyed || socket->closing) return Ant_Value_Null;
  protocol = tlsuv_stream_get_protocol(&socket->stream);
  return protocol && *protocol ? js_mkstr(js, protocol, strlen(protocol)) : Ant_Value_Undefined;
}

static ant_value_t js_tls_socket_getCipher(ant_params_t) {
  return Ant_Value_Undefined;
}

static ant_value_t js_tls_socket_getSession(ant_params_t) {
  return Ant_Value_Undefined;
}

static ant_value_t js_tls_socket_getPeerCertificate(ant_params_t) {
  return Ant_Object_CreateBare(js);
}

static ant_value_t js_tls_socket_renegotiate(ant_params_t) {
  ant_value_t callback = Ant_Value_Undefined;
  if (nargs > 1 && is_callable(args[1])) callback = args[1];
  else if (nargs > 0 && is_callable(args[0])) callback = args[0];
  if (is_callable(callback)) {
    ant_value_t cb_args[] = {Ant_Value_Null};
    sv_call_value(js, callback, call_this, cb_args, 1);
  }
  return Ant_Value_True;
}

static ant_value_t js_tls_socket_ctor(ant_params_t) {
  ant_value_t existing = nargs > 0 ? args[0] : Ant_Value_Undefined;
  ant_value_t obj = 0;
  ant_value_t proto = 0;

  tls_init_socket_proto(js);
  if (tls_socket_data(existing)) {
    tls_define_default_socket_state(js, existing);
    stream_init_duplex_object(js, existing, Ant_Value_Undefined);
    js_set_proto_wb(js, existing, js->builtins.tls_socket_proto);
    return existing;
  }

  obj = Ant_Object_CreateBare(js);
  proto = js_instance_proto_from_new_target(js, js->builtins.tls_socket_proto, call_new_target);
  if (is_object_type(proto)) js_set_proto_init(obj, proto);
  stream_init_duplex_object(js, obj, Ant_Value_Undefined);
  tls_define_default_socket_state(js, obj);
  js_set(js, obj, "alpnProtocol", Ant_Value_False);
  return obj;
}

void tls_init_socket_proto(ant_t *js) {
  ant_value_t events = 0;
  ant_value_t ee_ctor = 0;
  ant_value_t ee_proto = 0;
  
  ant_value_t net = 0;
  ant_value_t net_socket_ctor = 0;
  ant_value_t net_socket_proto = 0;

  if (js->builtins.tls_socket_proto && js->builtins.tls_socket_ctor) return;

  if (!js->builtins.tls_socket_proto) {
    net = net_library(js);
    net_socket_ctor = js_get(js, net, "Socket");
    net_socket_proto = js_get(js, net_socket_ctor, "prototype");

    if (!is_object_type(net_socket_proto)) {
      events = events_library(js);
      ee_ctor = js_get(js, events, "EventEmitter");
      ee_proto = js_get(js, ee_ctor, "prototype");
      net_socket_proto = ee_proto;
    }

    js->builtins.tls_socket_proto = Ant_Object_CreateBare(js);
    if (is_object_type(net_socket_proto)) js_set_proto_init(js->builtins.tls_socket_proto, net_socket_proto);
    js_set(js, js->builtins.tls_socket_proto, "_read", Ant_Function_CreateWithArity(js_tls_socket__read, 1));
    js_set(js, js->builtins.tls_socket_proto, "write", Ant_Function_Create(js_tls_socket_write));
    js_set(js, js->builtins.tls_socket_proto, "end", Ant_Function_Create(js_tls_socket_end));
    js_set(js, js->builtins.tls_socket_proto, "destroy", Ant_Function_Create(js_tls_socket_destroy));
    js_set(js, js->builtins.tls_socket_proto, "pause", Ant_Function_Create(js_tls_socket_pause));
    js_set(js, js->builtins.tls_socket_proto, "resume", Ant_Function_Create(js_tls_socket_resume));
    js_set(js, js->builtins.tls_socket_proto, "setNoDelay", Ant_Function_Create(js_tls_socket_setNoDelay));
    js_set(js, js->builtins.tls_socket_proto, "setKeepAlive", Ant_Function_Create(js_tls_socket_setKeepAlive));
    js_set(js, js->builtins.tls_socket_proto, "setTimeout", Ant_Function_Create(js_tls_socket_setTimeout));
    js_set(js, js->builtins.tls_socket_proto, "address", Ant_Function_Create(js_tls_socket_address));
    js_set(js, js->builtins.tls_socket_proto, "ref", Ant_Function_Create(js_tls_socket_ref));
    js_set(js, js->builtins.tls_socket_proto, "unref", Ant_Function_Create(js_tls_socket_unref));
    js_set(js, js->builtins.tls_socket_proto, "cork", Ant_Function_Create(js_tls_socket_cork));
    js_set(js, js->builtins.tls_socket_proto, "uncork", Ant_Function_Create(js_tls_socket_uncork));
    js_set(js, js->builtins.tls_socket_proto, "getProtocol", Ant_Function_Create(js_tls_socket_getProtocol));
    js_set(js, js->builtins.tls_socket_proto, "getCipher", Ant_Function_Create(js_tls_socket_getCipher));
    js_set(js, js->builtins.tls_socket_proto, "getSession", Ant_Function_Create(js_tls_socket_getSession));
    js_set(js, js->builtins.tls_socket_proto, "getPeerCertificate", Ant_Function_Create(js_tls_socket_getPeerCertificate));
    js_set(js, js->builtins.tls_socket_proto, "renegotiate", Ant_Function_Create(js_tls_socket_renegotiate));
    js_set_tostringtag(js, js->builtins.tls_socket_proto, js_mkstr(js, "TLSSocket", 9));
  }

  if (!js->builtins.tls_socket_ctor)
    js->builtins.tls_socket_ctor = Ant_Function_CreateConstructor(js, js_tls_socket_ctor, js->builtins.tls_socket_proto, "TLSSocket", 2);
}

typedef enum {
  TLS_CONTEXT_DEFAULT,
  TLS_CONTEXT_SERVER,
  TLS_CONTEXT_SERVER_MTLS
} tls_context_mode_t;

static ant_value_t tls_missing_client_ca(ant_t *js) {
  return js_mkerr_typed(js, JS_ERR_TYPE, "tls.Server requestCert requires a ca option with a non-empty CA bundle");
}

static ant_value_t tls_create_context(ant_t *js, ant_value_t options, tls_context_mode_t mode) {
  ant_value_t obj = 0;
  ant_value_t error = Ant_Value_Undefined;
  
  ant_tls_context_wrap_t *wrap = NULL;
  ant_value_t ca_v = Ant_Value_Undefined;
  ant_value_t key_v = Ant_Value_Undefined;
  ant_value_t cert_v = Ant_Value_Undefined;
  ant_value_t partial_v = Ant_Value_Undefined;
  
  const char *ca = NULL;
  const char *key_data = NULL;
  const char *cert_data = NULL;
  
  size_t ca_len = 0;
  size_t key_len = 0;
  size_t cert_len = 0;

  if (vtype(options) != kTypeUndefined && vtype(options) != kTypeNull && vtype(options) != kTypeObject)
    return js_mkerr_typed(js, JS_ERR_TYPE, "TLS context options must be an object");

  tls_init_context_proto(js);

  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, ca_v);
  GC_ROOT_PIN(js, key_v);
  GC_ROOT_PIN(js, cert_v);
  GC_ROOT_PIN(js, partial_v);

  char *ca_copy = NULL;
  char *key_copy = NULL;
  char *cert_copy = NULL;
  defer tls_pem_free(ca_copy, ca_len);
  defer tls_pem_free(key_copy, key_len);
  defer tls_pem_free(cert_copy, cert_len);

  if (vtype(options) == kTypeObject) {
    if (mode != TLS_CONTEXT_SERVER) ca_v = js_get(js, options, "ca");
    key_v = js_get(js, options, "key");
    cert_v = js_get(js, options, "cert");
    partial_v = js_get(js, options, "allowPartialChain");
  }

  // converting the next value can run user code or collect garbage, so copy each one first
  if (!tls_value_bytes(js, ca_v, &ca, &ca_len, &error)) return error;
  if (!tls_pem_copy(&ca, ca_len, &ca_copy)) return Ant_Error_CreateOutOfMemory(js);
  if (mode == TLS_CONTEXT_SERVER_MTLS && (!ca || !ca_len)) return tls_missing_client_ca(js);
  if (!tls_value_bytes(js, key_v, &key_data, &key_len, &error)) return error;
  if (!tls_pem_copy(&key_data, key_len, &key_copy)) return Ant_Error_CreateOutOfMemory(js);
  if (!tls_value_bytes(js, cert_v, &cert_data, &cert_len, &error)) return error;
  if (!tls_pem_copy(&cert_data, cert_len, &cert_copy)) return Ant_Error_CreateOutOfMemory(js);

  if (cert_data && !key_data)
    return js_mkerr_typed(js, JS_ERR_TYPE, "TLS certificate requires a private key");
  if (key_data && !cert_data)
    return js_mkerr_typed(js, JS_ERR_TYPE, "TLS private key requires a certificate");

  wrap = calloc(1, sizeof(*wrap));
  if (!wrap) return Ant_Error_CreateOutOfMemory(js);

  wrap->ctx = default_tls_context();
  if (!wrap->ctx) {
    free(wrap);
    return js_mkerr_typed(js, JS_ERR_TYPE, "Failed to create TLS context");
  }

  if (ca && wrap->ctx->set_ca_bundle(wrap->ctx, ca, ca_len) != 0) {
    error = js_mkerr_typed(js, JS_ERR_TYPE, "Failed to load TLS CA bundle");
    goto fail;
  }
  wrap->has_ca = ca && ca_len > 0;

  if (wrap->ctx->allow_partial_chain && js_truthy(js, partial_v) &&
      wrap->ctx->allow_partial_chain(wrap->ctx, 1) != 0) {
    error = js_mkerr_typed(js, JS_ERR_TYPE, "Failed to enable partial chain verification");
    goto fail;
  }

  if (!key_data) goto done;


  if (!wrap->ctx->load_key) {
    error = js_mkerr_typed(js, JS_ERR_TYPE, "TLS engine does not support loading private keys");
    goto fail;
  }

  if (wrap->ctx->load_key(&wrap->key, key_data, key_len) != 0) {
    error = js_mkerr_typed(js, JS_ERR_TYPE, "Failed to load TLS private key: expected a PEM-encoded key");
    goto fail;
  }

  if (!wrap->ctx->load_cert) {
    error = js_mkerr_typed(js, JS_ERR_TYPE, "TLS engine does not support loading certificates");
    goto fail;
  }

  if (wrap->ctx->load_cert(&wrap->cert, cert_data, cert_len) != 0) {
    error = js_mkerr_typed(js, JS_ERR_TYPE, "Failed to load TLS certificate: expected a PEM-encoded certificate");
    goto fail;
  }

  if (!wrap->ctx->set_own_cert) {
    error = js_mkerr_typed(js, JS_ERR_TYPE, "TLS engine does not support own certificate configuration");
    goto fail;
  }

  if (wrap->ctx->set_own_cert(wrap->ctx, wrap->key, wrap->cert) != 0) {
    error = js_mkerr_typed(js, JS_ERR_TYPE, "TLS certificate does not match the private key");
    goto fail;
  }

done:
  obj = Ant_Object_CreateBare(js);
  js_set_proto_init(obj, js->builtins.tls_context_proto);
  wrap->obj = obj;
  js_set_native(obj, wrap, TLS_CONTEXT_NATIVE_TAG);

  return obj;

fail:
  tls_context_free(wrap);
  free(wrap);
  return error;
}

static ant_value_t js_tls_create_context(ant_params_t) {
  return tls_create_context(js, nargs > 0 ? args[0] : Ant_Value_Undefined, TLS_CONTEXT_DEFAULT);
}

static ant_value_t js_tls_is_context(ant_params_t) {
  ant_tls_context_wrap_t *wrap = nargs > 0 ? tls_context_data(args[0]) : NULL;
  return Ant_Value_FromBool(wrap && !wrap->closed && wrap->ctx);
}

static ant_value_t js_tls_secure_context_ctor(ant_params_t) {
  return js_tls_create_context(js, args, nargs, Ant_Value_Undefined, call_this, call_func);
}

static ant_value_t js_tls_set_config_path(ant_params_t) {
  ant_value_t str_value = Ant_Value_Undefined;
  const char *path = NULL;
  int rc = 0;

  if (nargs < 1 || vtype(args[0]) == kTypeUndefined || vtype(args[0]) == kTypeNull) {
    rc = tlsuv_set_config_path(NULL);
    if (rc != 0) return js_mkerr_typed(js, JS_ERR_TYPE, "%s", uv_strerror(rc));
    return Ant_Value_Undefined;
  }

  str_value = js_tostring_val(js, args[0]);
  if (is_err(str_value)) return str_value;
  
  path = js_getstr(js, str_value, NULL);
  if (!path) return js_mkerr_typed(js, JS_ERR_TYPE, "Invalid TLS config path");

  rc = tlsuv_set_config_path(path);
  if (rc != 0) return js_mkerr_typed(js, JS_ERR_TYPE, "%s", uv_strerror(rc));
  
  return Ant_Value_Undefined;
}

static bool tls_parse_alpn(ant_t *js, ant_value_t protocols, char ***out, int *count) {
  ant_offset_t len = 0;

  if (vtype(protocols) != kTypeArray) return true;
  len = js_arr_len(js, protocols);
  if (len <= 0) return true;

  *out = calloc((size_t)len, sizeof(char *));
  if (!*out) return false;

  for (ant_offset_t i = 0; i < len; i++) {
    ant_value_t item = js_arr_get(js, protocols, i);
    ant_value_t str_val = js_tostring_val(js, item);
    const char *str = NULL;
    if (is_err(str_val)) return false;
    str = js_getstr(js, str_val, NULL);
    if (!str) return false;
    (*out)[*count] = strdup(str);
    if (!(*out)[*count]) return false;
    (*count)++;
  }

  return true;
}

static void tls_socket_attach_object(ant_t *js, ant_tls_socket_t *socket) {
  ant_value_t obj = Ant_Object_CreateBare(js);

  js_set_proto_init(obj, js->builtins.tls_socket_proto);
  socket->obj = obj;

  js_set_native(obj, socket, TLS_SOCKET_NATIVE_TAG);
  js_set_finalizer(obj, tls_socket_finalize);
  stream_init_duplex_object(js, obj, Ant_Value_Undefined);
  stream_set_end_hook(obj, tls_socket_on_read_end);
  tls_define_default_socket_state(js, obj);

  js_set(js, obj, "localAddress", Ant_Value_Undefined);
  js_set(js, obj, "localPort", Ant_Value_Undefined);
  js_set(js, obj, "localFamily", Ant_Value_Undefined);
  js_set(js, obj, "alpnProtocol", Ant_Value_False);

  tls_socket_sync_state(socket);
  tls_add_active_socket(socket);
}

static void tls_copy_connect_option(ant_t *js, ant_value_t dst, ant_value_t src, const char *key) {
  ant_value_t value = js_get(js, src, key);
  if (vtype(value) != kTypeUndefined) js_set(js, dst, key, value);
}

// Only the caller's own option may turn verification off, not one inherited from a prototype
static bool tls_rejects_unauthorized(ant_t *js, ant_value_t options) {
  if (Ant_Object_HasOwn(js, options, js_mkstr(js, "rejectUnauthorized", 18)) != Ant_Value_True) return true;
  return js_get(js, options, "rejectUnauthorized") != Ant_Value_False;
}

static void tls_copy_connect_options(ant_t *js, ant_value_t dst, ant_value_t src) {
  if (vtype(src) != kTypeObject) return;
  tls_copy_connect_option(js, dst, src, "host");
  tls_copy_connect_option(js, dst, src, "hostname");
  tls_copy_connect_option(js, dst, src, "port");
  tls_copy_connect_option(js, dst, src, "servername");
  tls_copy_connect_option(js, dst, src, "secureContext");
  tls_copy_connect_option(js, dst, src, "ca");
  tls_copy_connect_option(js, dst, src, "key");
  tls_copy_connect_option(js, dst, src, "cert");
  tls_copy_connect_option(js, dst, src, "allowPartialChain");
  tls_copy_connect_option(js, dst, src, "ALPNProtocols");
  tls_copy_connect_option(js, dst, src, "timeout");
  if (!tls_rejects_unauthorized(js, src)) js_set(js, dst, "rejectUnauthorized", Ant_Value_False);
}

static ant_value_t tls_normalize_connect_options(
  ant_native_params_t,
  ant_value_t *callback_out
) {
  int argc = nargs;
  ant_value_t options = Ant_Object_CreateBare(js);
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, options);

  if (callback_out) *callback_out = Ant_Value_Undefined;
  while (argc > 0 && (vtype(args[argc - 1]) == kTypeUndefined || vtype(args[argc - 1]) == kTypeNull)) argc--;
  if (argc > 0 && is_callable(args[argc - 1])) {
    if (callback_out) *callback_out = args[argc - 1];
    argc--;
  }
  while (argc > 0 && (vtype(args[argc - 1]) == kTypeUndefined || vtype(args[argc - 1]) == kTypeNull)) argc--;

  if (argc == 1 && vtype(args[0]) == kTypeObject) return args[0];
  if (argc > 0 && net_value_is_port(js, args[0])) js_set(js, options, "port", args[0]);
  if (argc > 1 && vtype(args[1]) == kTypeString) js_set(js, options, "host", args[1]);
  if (argc > 1 && vtype(args[1]) == kTypeObject) tls_copy_connect_options(js, options, args[1]);
  if (argc > 2 && vtype(args[2]) == kTypeObject) tls_copy_connect_options(js, options, args[2]);
  return options;
}

static ant_value_t js_tls_connect_options(ant_t *js, ant_value_t options, ant_value_t callback) {
  ant_value_t obj = 0;
  ant_tls_socket_t *socket = NULL;
  ant_tls_context_wrap_t *ctx_wrap = NULL;
  
  ant_value_t value = 0;
  const char *host = "localhost";
  const char *servername = NULL;
  
  int port = 443;
  int rc = 0;

  if (vtype(options) != kTypeObject)
    return js_mkerr_typed(js, JS_ERR_TYPE, "tls.connect requires an options object");

  ant_value_t secure_context = Ant_Value_Undefined;
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, options);
  GC_ROOT_PIN(js, callback);
  GC_ROOT_PIN(js, secure_context);

  // host and servername point into these strings while later getters run
  ant_value_t host_v = Ant_Value_Undefined;
  ant_value_t hostname_v = Ant_Value_Undefined;
  ant_value_t servername_v = Ant_Value_Undefined;
  ant_value_t protocols_v = Ant_Value_Undefined;
  uint64_t timeout = 0;
  GC_ROOT_PIN(js, host_v);
  GC_ROOT_PIN(js, hostname_v);
  GC_ROOT_PIN(js, servername_v);
  GC_ROOT_PIN(js, protocols_v);

  ant_value_t timeout_v = js_get(js, options, "timeout");
  ant_value_t timeout_error = Ant_Value_Undefined;
  if (js_truthy(js, timeout_v) && !net_parse_timeout(js, timeout_v, &timeout, &timeout_error)) return timeout_error;

  static const char *const string_options[] = { "host", "hostname", "servername" };
  for (size_t i = 0; i < sizeof(string_options) / sizeof(string_options[0]); i++) {
    ant_value_t nul = Ant_Error_CheckNoNullBytes(js, string_options[i], js_get(js, options, string_options[i]));
    if (is_err(nul)) return nul;
  }

  host_v = js_get(js, options, "host");
  if (vtype(host_v) == kTypeString) host = js_getstr(js, host_v, NULL);
  
  hostname_v = js_get(js, options, "hostname");
  if (vtype(hostname_v) == kTypeString) host = js_getstr(js, hostname_v, NULL);
  
  value = js_get(js, options, "port");
  if (vtype(value) != kTypeUndefined) {
    ant_value_t port_error = Ant_Value_Undefined;
    if (!net_parse_port(js, value, "Port", &port, &port_error)) return port_error;
  }
  
  servername_v = js_get(js, options, "servername");
  if (vtype(servername_v) == kTypeString) servername = js_getstr(js, servername_v, NULL);
  
  if (!servername || !*servername) servername = host;
  tls_init_socket_proto(js);

  socket = calloc(1, sizeof(*socket));
  if (!socket) return Ant_Error_CreateOutOfMemory(js);

  socket->js = js;
  socket->secure_context = Ant_Value_Undefined;
  socket->hook_error = Ant_Value_Undefined;
  socket->host = strdup(host ? host : "localhost");
  socket->servername = strdup(servername ? servername : (host ? host : "localhost"));
  socket->port = port > 0 ? port : 443;
  socket->family = "IPv4";
  socket->connecting = true;
  
  if (!socket->host || !socket->servername) {
    tls_socket_free(socket);
    return Ant_Error_CreateOutOfMemory(js);
  }

  bool reject_unauthorized = tls_rejects_unauthorized(js, options);
  bool owns_wrap = false;

  value = js_get(js, options, "secureContext");
  ctx_wrap = tls_context_data(value);
  
  if (!ctx_wrap && (
    vtype(js_get(js, options, "ca")) != kTypeUndefined  ||
    vtype(js_get(js, options, "key")) != kTypeUndefined ||
    vtype(js_get(js, options, "cert")) != kTypeUndefined)) {
    value = tls_create_context(js, options, TLS_CONTEXT_DEFAULT);
    
    if (is_err(value)) {
      tls_socket_free(socket);
      return value;
    }
    
    ctx_wrap = tls_context_data(value);
    owns_wrap = true;
  }

  if (ctx_wrap && !ctx_wrap->closed && ctx_wrap->ctx) {
    socket->ctx = ctx_wrap->ctx;
    socket->ctx_wrap = ctx_wrap;
    socket->secure_context = secure_context = value;
    socket->owns_ctx = false;
    tls_context_retain(ctx_wrap);
    if (owns_wrap) tls_context_free(ctx_wrap); // disposed when the socket releases it
  } else {
    socket->ctx = default_tls_context();
    socket->owns_ctx = true;
    
    if (!socket->ctx) {
      tls_socket_free(socket);
      return js_mkerr_typed(js, JS_ERR_TYPE, "Failed to create TLS context");
    }
  }

  protocols_v = js_get(js, options, "ALPNProtocols");
  if (!tls_parse_alpn(js, protocols_v, &socket->alpn_protocols, &socket->alpn_count)) {
    tls_socket_free(socket);
    return js_mkerr_typed(js, JS_ERR_TYPE, "Failed to configure TLS ALPN protocols");
  }

  tls_socket_attach_object(js, socket);
  obj = socket->obj;

  if (is_callable(callback)) eventemitter_add_listener(js, obj, "secureConnect", callback, true);
  tlsuv_stream_init(js->loop, &socket->stream, socket->ctx);
  if (!reject_unauthorized) tlsuv_stream_set_verify_optional(&socket->stream, 1);
  socket->stream.data = socket;
  socket->connect_req.data = socket;
  socket->timeout_ms = timeout;
  tls_socket_restart_timer(socket);
  tls_socket_sync_state(socket);
  
  if (socket->alpn_count > 0)
    tlsuv_stream_set_protocols(&socket->stream, socket->alpn_count, (const char **)socket->alpn_protocols);

  rc = tlsuv_stream_connect(&socket->connect_req, &socket->stream, socket->host, socket->port, tls_socket_on_connect);
  if (rc == 0) tlsuv_stream_set_hostname(&socket->stream, socket->servername);
  
  if (rc != 0) {
    ant_value_t err = tls_stream_error(socket, rc, "connect");
    socket->connecting = false;
    socket->had_error = true;
    tls_socket_sync_state(socket);
    eventemitter_report_error(js, socket->obj, err);
    tls_socket_close(socket);
  }

  return obj;
}

static ant_value_t js_tls_connect(ant_params_t) {
  ant_value_t callback = Ant_Value_Undefined;
  ant_value_t options = tls_normalize_connect_options(js, args, nargs, &callback);
  return js_tls_connect_options(js, options, callback);
}

static ant_tls_server_t *tls_server_data(ant_value_t value) {
  return (ant_tls_server_t *)js_get_native(value, TLS_SERVER_NATIVE_TAG);
}

static ant_tls_server_t *tls_require_server(ant_t *js, ant_value_t this_val) {
  ant_tls_server_t *server = tls_server_data(this_val);
  if (!server) js_mkerr_typed(js, JS_ERR_TYPE, "Invalid tls.Server");
  return server;
}

static void tls_server_sync_state(ant_tls_server_t *server) {
  if (is_object_type(server->obj))
    js_set(server->js, server->obj, "listening", Ant_Value_FromBool(server->listening));
}

static void tls_server_listener_closed(uv_handle_t *handle) {
  ant_tls_server_t *server = tlsuv_listener_get_data((tlsuv_listener_t *)handle);
  server->listener_open = false;
  tls_server_maybe_release(server);
}

static void tls_server_finalize(ant_t *js, ant_object_t *obj) {
  ant_value_t value = js_obj_from_ptr(obj);
  ant_tls_server_t *server = tls_server_data(value);

  if (!server || Ant_List_IsLinked(server)) return;
  js_clear_native(value, TLS_SERVER_NATIVE_TAG);
  tls_free_alpn(&server->alpn_protocols, &server->alpn_count);
  tls_context_release(server->ctx_wrap);
  free(server);
}

static tlsuv_stream_t *tls_server_on_accept(tlsuv_listener_t *l, const struct sockaddr *peer, int status) {
  ant_tls_server_t *server = tlsuv_listener_get_data(l);
  ant_t *js = server->js;
  
  ant_tls_socket_t *socket = NULL;
  char host[INET6_ADDRSTRLEN] = {0};

  if (status != 0) {
    if (status != UV_EMFILE && status != UV_ENFILE) {
      ant_value_t err = Ant_Error_Create(js, JS_ERR_TYPE, uv_strerror(status));
      eventemitter_report_error(js, server->obj, err);
    }
    
    return NULL;
  }

  socket = calloc(1, sizeof(*socket));
  if (!socket) return NULL;

  uv_ip_name(peer, host, sizeof(host));
  socket->js = js;
  socket->secure_context = Ant_Value_Undefined;
  socket->hook_error = Ant_Value_Undefined;
  socket->host = strdup(host);
  socket->family = peer->sa_family == AF_INET6 ? "IPv6" : "IPv4";
  
  socket->port = peer->sa_family == AF_INET6
    ? ntohs(((const struct sockaddr_in6 *)peer)->sin6_port)
    : ntohs(((const struct sockaddr_in *)peer)->sin_port);
  
  socket->ctx = server->ctx_wrap->ctx;
  socket->ctx_wrap = server->ctx_wrap;
  socket->connecting = true;
  socket->server = server;
  
  tls_context_retain(server->ctx_wrap);
  server->connections++;

  if (!socket->host) {
    tls_socket_free(socket);
    return NULL;
  }

  tls_socket_attach_object(js, socket);
  Ant_AsyncContext_Inherit(js, socket->obj, server->obj);
  socket->stream.data = socket;
  return &socket->stream;
}

static void tls_server_fail_hook(ant_tls_socket_t *socket, ant_value_t error) {
  socket->hook_failed = true;
  if (vtype(socket->hook_error) == kTypeUndefined) socket->hook_error = error;
}

static ant_value_t js_tls_server_name_done(ant_params_t) {
  ant_tls_socket_t *socket = tls_socket_data(js_get_slot(call_func, SLOT_DATA));
  if (!socket || !socket->sni_pending || socket->closing || socket->destroyed || !socket->server)
    return Ant_Value_Undefined;

  ant_value_t error = nargs > 0 ? args[0] : Ant_Value_Undefined;
  ant_value_t context = nargs > 1 ? args[1] : Ant_Value_Undefined;
  ant_tls_context_wrap_t *wrap = NULL;
  int status = 0;

  socket->sni_pending = false;

  if (vtype(error) != kTypeUndefined && vtype(error) != kTypeNull) {
    tls_server_fail_hook(socket, error);
    status = UV_EPROTO;
  } else if (js_truthy(js, context)) {
    wrap = tls_context_data(context);
    const char *reason = NULL;

    if (!wrap || wrap->closed || !wrap->ctx) reason = "SNICallback must provide a SecureContext";
    else if (!wrap->cert) reason = "SNICallback SecureContext has no certificate";
    else if (socket->server->request_cert && !wrap->has_ca) reason = "SNICallback SecureContext has no ca for requestCert";

    if (reason) {
      tls_server_fail_hook(socket, Ant_Error_Create(js, JS_ERR_TYPE, reason));
      status = UV_EPROTO;
      wrap = NULL;
    }
  }

  if (wrap) {
    tls_context_retain(wrap);
    tls_context_release(socket->ctx_wrap);
    socket->ctx_wrap = wrap;
    socket->ctx = wrap->ctx;
    socket->secure_context = context;
  }

  if (tlsuv_stream_resolve_server_name(&socket->stream, wrap ? wrap->ctx : NULL, status) != 0 && status == 0)
    socket->hook_failed = true;

  return Ant_Value_Undefined;
}

static void tls_server_on_server_name(tlsuv_stream_t *clt, const char *server_name) {
  ant_tls_socket_t *socket = (ant_tls_socket_t *)clt->data;
  ant_tls_server_t *server = socket->server;
  ant_t *js = socket->js;

  GC_ROOT_SCOPE(root_mark, js);

  ant_value_t name = js_mkstr(js, server_name, strlen(server_name));
  GC_ROOT_PIN(js, name);

  ant_value_t done = js_heavy_mkfun(js, js_tls_server_name_done, socket->obj);
  GC_ROOT_PIN(js, done);

  socket->sni_pending = true;
  ant_value_t call_args[2] = { name, done };
  ant_host_async_scope_t host_scope;
  Ant_AsyncContext_EnterHostResource(js, &host_scope, server->obj);
  ant_value_t result = sv_vm_call(js->vm, js, server->sni_callback, server->obj, call_args, 2, NULL, Ant_Value_Undefined);
  Ant_AsyncContext_LeaveHostResource(js, &host_scope);
  if (!is_err(result) && !Ant_Exception_Pending(js)) return;

  ant_value_t error = js_take_thrown(js, result);
  bool pending = socket->sni_pending;
  socket->sni_pending = false;
  tls_server_fail_hook(socket, error);
  if (pending) tlsuv_stream_resolve_server_name(clt, NULL, UV_EPROTO);
}

static int tls_server_on_alpn(
  tlsuv_stream_t *clt, const char *server_name,
  const unsigned char *offered, size_t offered_len,
  const unsigned char **selected, unsigned char *selected_len
) {
  ant_tls_socket_t *socket = (ant_tls_socket_t *)clt->data;
  ant_tls_server_t *server = socket->server;
  ant_t *js = socket->js;

  GC_ROOT_SCOPE(root_mark, js);

  ant_value_t protocols = Ant_Array_Create(js);
  GC_ROOT_PIN(js, protocols);

  for (size_t i = 0; i < offered_len;) {
    size_t len = offered[i++];
    if (len == 0 || len > offered_len - i) break;
    js_arr_push(js, protocols, js_mkstr(js, (const char *)offered + i, len));
    i += len;
  }

  ant_value_t request = Ant_Object_Create(js);
  GC_ROOT_PIN(js, request);
  if (server_name) js_set(js, request, "servername", js_mkstr(js, server_name, strlen(server_name)));
  js_set(js, request, "protocols", protocols);

  ant_host_async_scope_t host_scope;
  Ant_AsyncContext_EnterHostResource(js, &host_scope, server->obj);
  ant_value_t result = sv_vm_call(js->vm, js, server->alpn_callback, server->obj, &request, 1, NULL, Ant_Value_Undefined);
  Ant_AsyncContext_LeaveHostResource(js, &host_scope);
  if (is_err(result) || Ant_Exception_Pending(js)) {
    tls_server_fail_hook(socket, js_take_thrown(js, result));
    return -1;
  }

  if (vtype(result) == kTypeUndefined) {
    tls_server_fail_hook(socket, Ant_Error_Create(js, JS_ERR_GENERIC, "ALPNCallback selected no protocol"));
    return -1;
  }

  if (vtype(result) == kTypeString) {
    size_t chosen_len = 0;
    const char *chosen = js_getstr(js, result, &chosen_len);

    for (size_t i = 0; chosen && i < offered_len;) {
      size_t len = offered[i++];
      if (len == 0 || len > offered_len - i) break;
      if (len == chosen_len && memcmp(offered + i, chosen, len) == 0) {
        *selected = offered + i;
        *selected_len = (unsigned char)len;
        return 0;
      }
      i += len;
    }
  }

  ant_value_t error = Ant_Error_Create(js, JS_ERR_TYPE, "ALPNCallback must return a protocol offered by the client");
  js_set(js, error, "code", js_mkstr(js, "ERR_TLS_ALPN_CALLBACK_INVALID_RESULT", 36));
  tls_server_fail_hook(socket, error);
  return -1;
}

static bool tls_server_has_verified_peer(tlsuv_engine_t engine) {
  tlsuv_certificate_t peer = NULL;
  if (!engine || !engine->get_peer_cert || engine->get_peer_cert(engine, &peer) != 0 || !peer)
    return false;

  peer->free(peer);
  return true;
}

static void tls_server_on_handshake(tlsuv_stream_t *clt, int status) {
  ant_tls_socket_t *socket = (ant_tls_socket_t *)clt->data;
  ant_tls_server_t *server = socket->server;
  
  ant_t *js = socket->js;
  const char *protocol = NULL;

  socket->connecting = false;
  socket->sni_pending = false;
  if (status == 0 && socket->hook_failed) status = UV_EPROTO;
  if (status == 0 && server && server->request_cert) {
    socket->authorized = tls_server_has_verified_peer(clt->tls_engine);
    if (!socket->authorized) status = UV_EPROTO;
  }

  if (status != 0) {
    ant_value_t argv[2] = { socket->hook_error, socket->obj };
    if (vtype(argv[0]) == kTypeUndefined) argv[0] = tls_stream_error(socket, status, NULL);
    socket->hook_error = Ant_Value_Undefined;
    socket->had_error = true;
    tls_socket_sync_state(socket);
    tls_socket_fail_pending_writes(socket, argv[0]);
    if (server) {
      ant_host_async_scope_t host_scope;
      Ant_AsyncContext_EnterHostResource(js, &host_scope, server->obj);
      eventemitter_emit_args(js, server->obj, "tlsClientError", argv, 2);
      Ant_AsyncContext_LeaveHostResource(js, &host_scope);
    }
    tls_socket_close(socket);
    return;
  }

  protocol = tlsuv_stream_get_protocol(&socket->stream);
  if (protocol && *protocol)
    js_set(js, socket->obj, "alpnProtocol", js_mkstr(js, protocol, strlen(protocol)));

  const char *server_name = tlsuv_stream_get_server_name(&socket->stream);
  js_set(js, socket->obj, "servername", server_name ? js_mkstr(js, server_name, strlen(server_name)) : Ant_Value_False);

  tlsuv_stream_read_start(&socket->stream, tls_alloc_cb, tls_socket_on_read);
  tls_socket_sync_state(socket);
  {
    ant_host_async_scope_t host_scope;
    Ant_AsyncContext_EnterHostResource(js, &host_scope, socket->obj);
    eventemitter_emit_args(js, socket->obj, "secure", NULL, 0);
    Ant_AsyncContext_LeaveHostResource(js, &host_scope);
  }

  if (server) {
    ant_host_async_scope_t host_scope;
    Ant_AsyncContext_EnterHostResource(js, &host_scope, server->obj);
    eventemitter_emit_args(js, server->obj, "secureConnection", &socket->obj, 1);
    Ant_AsyncContext_LeaveHostResource(js, &host_scope);
  }
  tls_socket_flush_pending_writes(socket);
}

static ant_value_t tls_server_create_context(ant_t *js, ant_value_t options, bool *provided) {
  *provided = false;
  if (vtype(options) != kTypeObject) return tls_create_context(js, options, TLS_CONTEXT_SERVER);

  bool request_cert = js_truthy(js, js_get(js, options, "requestCert"));
  if (request_cert) {
    ant_value_t value = js_get(js, options, "rejectUnauthorized");
    if (vtype(value) != kTypeUndefined && !js_truthy(js, value))
      return js_mkerr_typed(js, JS_ERR_TYPE, "tls.Server does not support requestCert with rejectUnauthorized: false");
  }

  ant_value_t context = js_get(js, options, "secureContext");
  ant_tls_context_wrap_t *wrap = tls_context_data(context);

  if (!wrap) return tls_create_context(js, options, request_cert ? TLS_CONTEXT_SERVER_MTLS : TLS_CONTEXT_SERVER);
  if (request_cert && !wrap->has_ca) return tls_missing_client_ca(js);

  *provided = true;
  return context;
}

static ant_value_t tls_server_create(ant_t *js, ant_value_t options, ant_value_t listener, ant_value_t new_target) {
  ant_tls_server_t *server = NULL;
  ant_tls_context_wrap_t *wrap = NULL;
  
  ant_value_t context = 0;
  ant_value_t proto = 0;
  ant_value_t obj = 0;
  bool provided = false;

  if (vtype(options) != kTypeUndefined && vtype(options) != kTypeNull && vtype(options) != kTypeObject)
    return js_mkerr_typed(js, JS_ERR_TYPE, "tls.Server options must be an object");

  ant_value_t sni_callback = Ant_Value_Undefined;
  ant_value_t alpn_callback = Ant_Value_Undefined;

  if (vtype(options) == kTypeObject) {
    ant_value_t psk = js_get(js, options, "pskCallback");
    if (vtype(psk) != kTypeUndefined && vtype(psk) != kTypeNull)
      return js_mkerr_typed(js, JS_ERR_TYPE, "tls.Server does not support pskCallback");

    sni_callback = js_get(js, options, "SNICallback");
    if (vtype(sni_callback) == kTypeNull) sni_callback = Ant_Value_Undefined;
    if (vtype(sni_callback) != kTypeUndefined && !is_callable(sni_callback))
      return js_mkerr_code(js, JS_ERR_TYPE, "ERR_INVALID_ARG_TYPE", "The \"options.SNICallback\" property must be of type function");

    alpn_callback = js_get(js, options, "ALPNCallback");
    if (vtype(alpn_callback) == kTypeNull) alpn_callback = Ant_Value_Undefined;
    if (vtype(alpn_callback) != kTypeUndefined && !is_callable(alpn_callback))
      return js_mkerr_code(js, JS_ERR_TYPE, "ERR_INVALID_ARG_TYPE", "The \"options.ALPNCallback\" property must be of type function");

    ant_value_t protocols = js_get(js, options, "ALPNProtocols");
    if (vtype(alpn_callback) != kTypeUndefined && vtype(protocols) != kTypeUndefined && vtype(protocols) != kTypeNull)
      return js_mkerr_code(js, JS_ERR_TYPE, "ERR_TLS_ALPN_CALLBACK_WITH_PROTOCOLS", "The ALPNCallback and ALPNProtocols TLS options are mutually exclusive");
  }

  context = tls_server_create_context(js, options, &provided);
  if (is_err(context)) return context;
  wrap = tls_context_data(context);
  if (!wrap || wrap->closed || !wrap->ctx) return js_mkerr_typed(js, JS_ERR_TYPE, "Invalid TLS secure context");

  server = calloc(1, sizeof(*server));
  if (!server) return Ant_Error_CreateOutOfMemory(js);

  if (vtype(options) == kTypeObject &&
      !tls_parse_alpn(js, js_get(js, options, "ALPNProtocols"), &server->alpn_protocols, &server->alpn_count)) {
    tls_free_alpn(&server->alpn_protocols, &server->alpn_count);
    free(server);
    return js_mkerr_typed(js, JS_ERR_TYPE, "Failed to configure TLS ALPN protocols");
  }

  tls_context_retain(wrap);
  if (!provided) tls_context_free(wrap);

  obj = Ant_Object_CreateBare(js);
  proto = js_instance_proto_from_new_target(js, js->builtins.tls_server_proto, new_target);
  if (is_object_type(proto)) js_set_proto_init(obj, proto);

  server->js = js;
  server->obj = obj;
  server->ctx_wrap = wrap;
  Ant_AsyncContext_Attach(js, obj);
  server->secure_context = provided ? context : Ant_Value_Undefined;
  server->sni_callback = sni_callback;
  server->alpn_callback = alpn_callback;
  server->request_cert = vtype(options) == kTypeObject && js_truthy(js, js_get(js, options, "requestCert"));
  
  js_set_native(obj, server, TLS_SERVER_NATIVE_TAG);
  js_set_finalizer(obj, tls_server_finalize);
  
  js_set(js, obj, "maxConnections", Ant_Value_FromNumber(0));
  tls_server_sync_state(server);

  if (is_callable(listener)) eventemitter_add_listener(js, obj, "secureConnection", listener, false);
  return obj;
}

static ant_value_t js_tls_server_ctor(ant_params_t) {
  ant_value_t options = nargs > 0 && !is_callable(args[0]) ? args[0] : Ant_Value_Undefined;
  ant_value_t listener = nargs > 0 && is_callable(args[0]) ? args[0] : (nargs > 1 ? args[1] : Ant_Value_Undefined);
  return tls_server_create(js, options, listener, call_new_target);
}

static ant_value_t js_tls_create_server(ant_params_t) {
  return js_tls_server_ctor(js, args, nargs, Ant_Value_Undefined, call_this, call_func);
}

static int tls_server_bind(ant_tls_server_t *server, const char *host, int port) {
  struct sockaddr_storage addr;
  struct addrinfo hints = {0};
  struct addrinfo *res = NULL;
  int rc = 0;

  memset(&addr, 0, sizeof(addr));
  if (!host || !*host) {
    uv_ip6_addr("::", port, (struct sockaddr_in6 *)&addr);
    if (tlsuv_listener_bind(&server->listener, (struct sockaddr *)&addr, 0) == 0) return 0;
    
    uv_ip4_addr("0.0.0.0", port, (struct sockaddr_in *)&addr);
    return tlsuv_listener_bind(&server->listener, (struct sockaddr *)&addr, 0);
  }

  if (uv_ip4_addr(host, port, (struct sockaddr_in *)&addr) == 0 ||
      uv_ip6_addr(host, port, (struct sockaddr_in6 *)&addr) == 0)
    return tlsuv_listener_bind(&server->listener, (struct sockaddr *)&addr, 0);

  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  if (getaddrinfo(host, NULL, &hints, &res) != 0 || !res) return UV_EAI_NONAME;

  memcpy(&addr, res->ai_addr, res->ai_addrlen);
  if (addr.ss_family == AF_INET6) ((struct sockaddr_in6 *)&addr)->sin6_port = htons((uint16_t)port);
  else ((struct sockaddr_in *)&addr)->sin_port = htons((uint16_t)port);
  freeaddrinfo(res);

  rc = tlsuv_listener_bind(&server->listener, (struct sockaddr *)&addr, 0);
  return rc;
}

static ant_value_t tls_server_emit_listening(ant_params_t) {
  ant_value_t obj = js_get_slot(call_func, SLOT_DATA);
  ant_tls_server_t *server = tls_server_data(obj);
  if (server && server->listening) eventemitter_emit_args(js, obj, "listening", NULL, 0);
  return Ant_Value_Undefined;
}

static ant_value_t js_tls_server_listen(ant_params_t) {
  ant_tls_server_t *server = tls_require_server(js, call_this);
  net_listen_args_t parsed;
  int rc = 0;

  if (!server) return Ant_Exception_Current(js);
  if (server->listening || server->listener_open)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Server is already listening");

  if (!net_parse_listen_args(js, args, nargs, &parsed)) return parsed.error;
  if (parsed.path) return js_mkerr_typed(js, JS_ERR_TYPE, "tls.Server cannot listen on a path");
  if (parsed.fd >= 0) return js_mkerr_typed(js, JS_ERR_TYPE, "tls.Server cannot listen on an fd");
  Ant_AsyncContext_Rebind(js, server->obj);

  ant_value_t callback = parsed.callback;
  const char *host = parsed.host;
  
  int port = parsed.port;
  int backlog = parsed.backlog > 0 ? parsed.backlog : 511;

  if (port == 0 && Ant_Net_ListenPolicy_Restricted(js)) return js_mkerr_typed(
    js, JS_ERR_TYPE | JS_ERR_NO_STACK,
    "sandbox listen on port 0 is not supported; use a fixed port with --forward <port>"
  );

  if (!Ant_Net_ListenPolicy_PortAllowed(js, port)) return js_mkerr_typed(
    js, JS_ERR_TYPE | JS_ERR_NO_STACK,
    "sandbox listen on port %d requires --forward %d or --forward <host>:%d",
    port, port, port
  );

  if (!server->ctx_wrap->ctx)
    return js_mkerr_typed(js, JS_ERR_TYPE, "TLS secure context is closed");

  tlsuv_listener_set_data(&server->listener, server);
  rc = tlsuv_listener_init(js->loop, &server->listener, server->ctx_wrap->ctx);
  if (rc == UV_ENOTSUP) return js_mkerr_typed(js, JS_ERR_TYPE, "TLS engine does not support servers");
  if (rc != 0) return js_mkerr_typed(js, JS_ERR_TYPE, "%s", uv_strerror(rc));

  server->listener_open = true;
  Ant_List_Insert(&js->tls_servers, server);

  if (server->alpn_count > 0)
    rc = tlsuv_listener_set_protocols(&server->listener, server->alpn_count, (const char **)server->alpn_protocols);
  tlsuv_listener_set_client_auth(&server->listener, server->request_cert);
  if (vtype(server->sni_callback) != kTypeUndefined)
    tlsuv_listener_set_server_name_cb(&server->listener, tls_server_on_server_name);
  if (vtype(server->alpn_callback) != kTypeUndefined)
    tlsuv_listener_set_alpn_cb(&server->listener, tls_server_on_alpn);
  if (rc == 0) rc = tls_server_bind(server, host, port);
  if (rc == 0) rc = tlsuv_listener_start_listen(&server->listener, backlog, tls_server_on_accept, tls_server_on_handshake);

  if (rc != 0) {
    tlsuv_listener_close(&server->listener, tls_server_listener_closed);
    return js_mkerr_typed(js, JS_ERR_TYPE, "%s", uv_strerror(rc));
  }

  if (server->unref) uv_unref((uv_handle_t *)&server->listener);
  server->listening = true;
  server->closing = false;
  tls_server_sync_state(server);

  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, callback);
  
  if (is_callable(callback)) eventemitter_add_listener(js, server->obj, "listening", callback, true);
  ant_value_t emit = js_make_data_cfunc(js, server->obj, tls_server_emit_listening);
  
  if (!is_err(emit)) queue_next_tick(js, emit);

  return call_this;
}

static ant_value_t js_tls_server_close(ant_params_t) {
  ant_tls_server_t *server = tls_require_server(js, call_this);
  ant_value_t callback = nargs > 0 && is_callable(args[0]) ? args[0] : Ant_Value_Undefined;

  if (!server) return Ant_Exception_Current(js);
  if (!server->listening) {
    if (is_callable(callback)) {
      ant_value_t err = Ant_Error_Create(js, JS_ERR_TYPE, "Server is not running.");
      js_set(js, err, "code", js_mkstr(js, "ERR_SERVER_NOT_RUNNING", 22));
      sv_call_value(js, callback, Ant_Value_Undefined, &err, 1);
    }
    return call_this;
  }

  if (is_callable(callback))
    eventemitter_add_listener(js, server->obj, "close", Ant_AsyncContext_Capture(js, callback), true);
  server->listening = false;
  server->closing = true;
  
  tls_server_sync_state(server);
  tlsuv_listener_close(&server->listener, tls_server_listener_closed);
  
  return call_this;
}

static ant_value_t js_tls_server_address(ant_params_t) {
  ant_tls_server_t *server = tls_require_server(js, call_this);
  struct sockaddr_storage addr;
  int len = sizeof(addr);

  if (!server) return Ant_Exception_Current(js);
  if (!server->listening) return Ant_Value_Null;
  if (tlsuv_listener_getsockname(&server->listener, (struct sockaddr *)&addr, &len) != 0) return Ant_Value_Null;
  
  return tls_sockaddr_object(js, (struct sockaddr *)&addr);
}

static ant_value_t js_tls_server_getConnections(ant_params_t) {
  ant_tls_server_t *server = tls_require_server(js, call_this);
  ant_value_t argv[2] = { Ant_Value_Null, Ant_Value_FromNumber(0) };

  if (!server) return Ant_Exception_Current(js);
  argv[1] = Ant_Value_FromNumber((double)server->connections);
  if (nargs > 0 && is_callable(args[0])) sv_call_value(js, args[0], Ant_Value_Undefined, argv, 2);
  return call_this;
}

static ant_value_t tls_server_set_ref(ant_t *js, ant_value_t call_this, bool ref) {
  ant_tls_server_t *server = tls_require_server(js, call_this);

  if (!server) return Ant_Exception_Current(js);
  server->unref = !ref;
  
  if (server->listening && server->listener.bound) {
    if (ref) uv_ref((uv_handle_t *)&server->listener);
    else uv_unref((uv_handle_t *)&server->listener);
  }
  
  return call_this;
}

static ant_value_t js_tls_server_ref(ant_params_t) {
  return tls_server_set_ref(js, call_this, true);
}

static ant_value_t js_tls_server_unref(ant_params_t) {
  return tls_server_set_ref(js, call_this, false);
}

static void tls_init_server_proto(ant_t *js) {
  ant_value_t net = 0;
  ant_value_t net_server_proto = 0;
  ant_value_t proto = 0;

  if (js->builtins.tls_server_proto && js->builtins.tls_server_ctor) return;

  net = net_library(js);
  net_server_proto = js_get(js, js_get(js, net, "Server"), "prototype");

  proto = Ant_Object_CreateBare(js);
  if (is_object_type(net_server_proto)) js_set_proto_init(proto, net_server_proto);
  js_set(js, proto, "listen", Ant_Function_Create(js_tls_server_listen));
  js_set(js, proto, "close", Ant_Function_CreateWithArity(js_tls_server_close, 1));
  js_set(js, proto, "address", Ant_Function_Create(js_tls_server_address));
  js_set(js, proto, "getConnections", Ant_Function_CreateWithArity(js_tls_server_getConnections, 1));
  js_set(js, proto, "ref", Ant_Function_Create(js_tls_server_ref));
  js_set(js, proto, "unref", Ant_Function_Create(js_tls_server_unref));
  js_set_tostringtag(js, proto, js_mkstr(js, "Server", 6));

  js->builtins.tls_server_proto = proto;
  js->builtins.tls_server_ctor = Ant_Function_CreateConstructor(js, js_tls_server_ctor, proto, "Server", 2);
}

void cleanup_tls_module(ant_t *js) {
  for (ant_tls_server_t *server = js->tls_servers; server; server = server->next) {
    if (!server->listener_open || server->listener.closing) continue;
    server->listening = false;
    tlsuv_listener_close(&server->listener, tls_server_listener_closed);
  }

  for (ant_tls_socket_t *socket = js->tls_sockets; socket; socket = socket->next)
    tls_socket_close(socket);
}

typedef struct {
  char *data;
  size_t len;
  size_t cap;
} tls_strbuf_t;

static void tls_strbuf_append(tls_strbuf_t *buf, const char *data, size_t len) {
  if (buf->len + len + 1 > buf->cap) {
    size_t cap = buf->cap ? buf->cap * 2 : 128;
    char *next = NULL;
    while (cap < buf->len + len + 1) cap *= 2;
    next = realloc(buf->data, cap);
    if (!next) return;
    buf->data = next;
    buf->cap = cap;
  }
  
  memcpy(buf->data + buf->len, data, len);
  buf->len += len;
  buf->data[buf->len] = '\0';
}

static void tls_strbuf_puts(tls_strbuf_t *buf, const char *str) {
  tls_strbuf_append(buf, str, strlen(str));
}

static bool tls_canonical_ip(const char *ip, char *out, size_t out_len) {
  unsigned char addr[sizeof(struct in6_addr)];
  int family = strchr(ip, ':') ? AF_INET6 : AF_INET;
  return !strchr(ip, '%') && uv_inet_pton(family, ip, addr) == 0 &&
    uv_inet_ntop(family, addr, out, out_len) == 0;
}

static bool tls_host_is_numeric(const char *host) {
  if (*host < '0' || *host > '9') return false;

  const char *p = host;
  for (;;) {
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
      p += 2;
      p += strspn(p, "0123456789abcdefABCDEF");
    } else {
      p += strspn(p, "0123456789");
    }
    if (!*p) return true;
    if (*p++ != '.') return false;
  }
}

static int tls_split_host(char *host, char **parts, int max_parts) {
  size_t len = strlen(host);
  int count = 0;

  if (len > 0 && host[len - 1] == '.') host[--len] = '\0';
  for (size_t i = 0; i < len; i++) if (host[i] >= 'A' && host[i] <= 'Z') host[i] = (char)(host[i] - 'A' + 'a');

  parts[count++] = host;
  for (char *p = host; *p; p++) if (*p == '.') {
    if (count == max_parts) return -1;
    *p = '\0';
    parts[count++] = p + 1;
  }
  return count;
}

static bool tls_host_matches(char **host_parts, int host_count, const char *pattern_in, bool wildcards) {
  char pattern[256];
  char *parts[128];
  int count = 0;
  
  const char *star = NULL;
  const char *prefix = NULL;
  const char *host_sub = host_parts[0];
  
  size_t prefix_len = 0;
  size_t suffix_len = 0;
  size_t host_len = strlen(host_sub);

  if (!pattern_in || !*pattern_in || strlen(pattern_in) >= sizeof(pattern)) return false;
  strcpy(pattern, pattern_in);
  count = tls_split_host(pattern, parts, 128);
  if (count != host_count) return false;

  for (int i = 0; i < count; i++) {
    if (!*parts[i]) return false;
    for (const unsigned char *c = (const unsigned char *)parts[i]; *c; c++)
      if (*c < 0x21 || *c > 0x7f) return false;
  }

  for (int i = count - 1; i > 0; i--) if (strcmp(host_parts[i], parts[i]) != 0) return false;

  prefix = parts[0];
  star = strchr(prefix, '*');
  if (!star || strstr(prefix, "xn--")) return strcmp(host_sub, prefix) == 0;
  if (!wildcards || strchr(star + 1, '*') || count <= 2) return false;

  prefix_len = (size_t)(star - prefix);
  suffix_len = strlen(star + 1);
  if (prefix_len + suffix_len > host_len) return false;
  return strncmp(host_sub, prefix, prefix_len) == 0 &&
    strcmp(host_sub + host_len - suffix_len, star + 1) == 0;
}

static char *tls_value_cstr(ant_t *js, ant_value_t value, size_t *length) {
  ant_value_t str = js_tostring_val(js, value);
  size_t len = 0;
  
  const char *data = is_err(str) ? NULL : js_getstr(js, str, &len);
  char *out = data ? malloc(len + 1) : NULL;
  
  if (!out) return NULL;
  memcpy(out, data, len);
  out[len] = '\0';
  if (length) *length = len;
  
  return out;
}

static ant_value_t js_tls_check_server_identity(ant_params_t) {
  ant_value_t cert = nargs > 1 ? args[1] : Ant_Value_Undefined;
  ant_value_t cn = Ant_Value_Undefined;
  ant_value_t err = Ant_Value_Undefined;
  
  char *hostname = NULL;
  char *altnames = NULL;
  char *host_copy = NULL;
  char *host_parts[128];
  
  int host_count = 0;
  char canonical[INET6_ADDRSTRLEN];
  
  bool valid = false;
  bool has_dns = false;
  bool host_is_ip = false;
  
  tls_strbuf_t ips = {0};
  tls_strbuf_t reason = {0};
  tls_strbuf_t message = {0};

  if (!is_object_type(cert))
    return js_mkerr_typed(js, JS_ERR_TYPE, "The \"cert\" argument must be of type object");

  size_t host_len = 0;
  hostname = tls_value_cstr(js, nargs > 0 ? args[0] : Ant_Value_Undefined, &host_len);
  if (!hostname) return Ant_Error_CreateOutOfMemory(js);

  for (size_t i = 0; i < host_len; i++) {
    unsigned char c = hostname[i];
    if (c == ':') host_is_ip = true;
    if (c < 0x21 || c > 0x7e || c == '[' || c == ']' || (c == '.' && (!i || hostname[i - 1] == '.'))) {
      tls_strbuf_puts(&reason, "Host contains invalid characters");
      goto done;
    }
  }
  if (host_len && hostname[host_len - 1] == '.') hostname[--host_len] = '\0';

  host_is_ip = host_is_ip || tls_host_is_numeric(hostname);
  if (host_is_ip && !tls_canonical_ip(hostname, canonical, sizeof(canonical))) {
    tls_strbuf_puts(&reason, "Host is a non-canonical IP address");
    goto done;
  }

  ant_value_t san = js_get(js, cert, "subjectaltname");
  if (vtype(san) == kTypeString) altnames = tls_value_cstr(js, san, NULL);

  if (!host_is_ip) {
    host_copy = strdup(hostname);
    host_count = host_copy ? tls_split_host(host_copy, host_parts, 128) : -1;
  }

  for (char *entry = altnames; entry && *entry;) {
    char *end = entry;
    bool quoted = false;
    for (; *end; end++) {
      if (*end == '"' && (end == entry || end[-1] != '\\')) quoted = !quoted;
      else if (!quoted && end[0] == ',' && end[1] == ' ') break;
    }
    char saved = *end;
    *end = '\0';

    if (!host_is_ip && strncmp(entry, "DNS:", 4) == 0) {
      has_dns = true;
      valid = host_count > 0 && tls_host_matches(host_parts, host_count, entry + 4, true);
    } else if (host_is_ip && strncmp(entry, "IP Address:", 11) == 0) {
      char address[INET6_ADDRSTRLEN];
      bool parsed = tls_canonical_ip(entry + 11, address, sizeof(address));
      valid = parsed && strcmp(address, canonical) == 0;
      if (!valid) {
        if (ips.len > 0) tls_strbuf_puts(&ips, ", ");
        tls_strbuf_puts(&ips, parsed ? address : entry + 11);
      }
    }

    if (valid) goto done;
    *end = saved;
    entry = saved ? end + 2 : end;
  }

  if (host_is_ip) {
    tls_strbuf_puts(&reason, "IP: ");
    tls_strbuf_puts(&reason, hostname);
    tls_strbuf_puts(&reason, " is not in the cert's list: ");
    tls_strbuf_puts(&reason, ips.data ? ips.data : "");
  } else if (has_dns) {
    tls_strbuf_puts(&reason, "Host: ");
    tls_strbuf_puts(&reason, hostname);
    tls_strbuf_puts(&reason, ". is not in the cert's altnames: ");
    tls_strbuf_puts(&reason, altnames);
  } else {
    ant_value_t subject = js_get(js, cert, "subject");
    if (is_object_type(subject)) cn = js_get(js, subject, "CN");
    if (!js_truthy(js, cn)) {
      tls_strbuf_puts(&reason, "Cert does not contain a DNS name");
      goto done;
    }

    char *cn_text = tls_value_cstr(js, cn, NULL);
    if (vtype(cn) == kTypeArray) {
      ant_offset_t len = js_arr_len(js, cn);
      for (ant_offset_t i = 0; i < len && !valid; i++) {
        char *item = tls_value_cstr(js, js_arr_get(js, cn, i), NULL);
        valid = item && host_count > 0 && tls_host_matches(host_parts, host_count, item, true);
        free(item);
      }
    } else valid = cn_text && host_count > 0 && tls_host_matches(host_parts, host_count, cn_text, true);

    if (!valid) {
      tls_strbuf_puts(&reason, "Host: ");
      tls_strbuf_puts(&reason, hostname);
      tls_strbuf_puts(&reason, ". is not cert's CN: ");
      tls_strbuf_puts(&reason, cn_text ? cn_text : "");
    }
    free(cn_text);
  }

done:
  if (!valid) {
    tls_strbuf_puts(&message, "Hostname/IP does not match certificate's altnames: ");
    tls_strbuf_puts(&message, reason.data ? reason.data : "");
    err = Ant_Error_Create(js, JS_ERR_TYPE, message.data ? message.data : "Hostname/IP mismatch");
    js_set(js, err, "name", js_mkstr(js, "Error", 5));
    js_set(js, err, "code", js_mkstr(js, "ERR_TLS_CERT_ALTNAME_INVALID", 28));
    js_set(js, err, "reason", js_mkstr(js, reason.data ? reason.data : "", reason.len));
    js_set(js, err, "host", js_mkstr(js, hostname, host_len));
    js_set(js, err, "cert", cert);
  }

  free(hostname);
  free(altnames);
  free(host_copy);
  free(ips.data);
  free(reason.data);
  free(message.data);
  
  return err;
}

static int tls_strcmp_ptr(const void *a, const void *b) {
  return strcmp(*(char *const *)a, *(char *const *)b);
}

static ant_value_t js_tls_get_ciphers(ant_params_t) {
#ifdef OPENSSL_IS_BORINGSSL
  static const uint16_t tls13_suites[] = { 0x1301, 0x1302, 0x1303 };
  const size_t tls13_count = sizeof(tls13_suites) / sizeof(tls13_suites[0]);
#else
  const size_t tls13_count = 0;
#endif
  SSL_CTX *ctx = SSL_CTX_new(TLS_method());
  STACK_OF(SSL_CIPHER) *ciphers = ctx ? SSL_CTX_get_ciphers(ctx) : NULL;
  
  size_t count = ciphers ? sk_SSL_CIPHER_num(ciphers) : 0;
  size_t total = count + tls13_count;
  
  char **names = calloc(total, sizeof(char *));
  ant_value_t out = Ant_Array_Create(js);
  size_t n = 0;

  for (size_t i = 0; names && i < count; i++)
    names[n++] = strdup(SSL_CIPHER_get_name(sk_SSL_CIPHER_value(ciphers, i)));
#ifdef OPENSSL_IS_BORINGSSL
  for (size_t i = 0; names && i < tls13_count; i++) {
    const SSL_CIPHER *cipher = SSL_get_cipher_by_value(tls13_suites[i]);
    if (cipher) names[n++] = strdup(SSL_CIPHER_standard_name(cipher));
  }
#endif

  for (size_t i = 0; i < n; i++)
    for (char *c = names[i]; c && *c; c++) if (*c >= 'A' && *c <= 'Z') *c = (char)(*c - 'A' + 'a');
  if (names) qsort(names, n, sizeof(char *), tls_strcmp_ptr);

  for (size_t i = 0; i < n; i++) {
    if (names[i] && (i == 0 || !names[i - 1] || strcmp(names[i], names[i - 1]) != 0))
      js_arr_push(js, out, js_mkstr(js, names[i], strlen(names[i])));
  }

  for (size_t i = 0; i < n; i++) free(names[i]);
  free(names);
  if (ctx) SSL_CTX_free(ctx);
  return out;
}

static void tls_push_der_as_pem(ant_t *js, ant_value_t out, const uint8_t *der, size_t der_len) {
  static const char header[] = "-----BEGIN CERTIFICATE-----\n";
  static const char footer[] = "-----END CERTIFICATE-----";
  
  size_t b64_len = 4 * ((der_len + 2) / 3);
  uint8_t *b64 = malloc(b64_len + 1);
  tls_strbuf_t pem = {0};

  if (!b64) return;
  EVP_EncodeBlock(b64, der, der_len);
  tls_strbuf_puts(&pem, header);
  
  for (size_t i = 0; i < b64_len; i += 64) {
    tls_strbuf_append(&pem, (const char *)b64 + i, b64_len - i < 64 ? b64_len - i : 64);
    tls_strbuf_puts(&pem, "\n");
  }
  
  tls_strbuf_puts(&pem, footer);
  if (pem.data) js_arr_push(js, out, js_mkstr(js, pem.data, pem.len));
  free(pem.data);
  free(b64);
}

#if defined(__APPLE__)
static void tls_load_root_certificates(ant_t *js, ant_value_t out) {
  void *cf = dlopen("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation", RTLD_LAZY | RTLD_LOCAL);
  void *sec = dlopen("/System/Library/Frameworks/Security.framework/Security", RTLD_LAZY | RTLD_LOCAL);
  
  int32_t (*copy_anchors)(const void **) = sec ? dlsym(sec, "SecTrustCopyAnchorCertificates") : NULL;
  const void *(*copy_data)(const void *) = sec ? dlsym(sec, "SecCertificateCopyData") : NULL;
  
  long (*array_count)(const void *) = cf ? dlsym(cf, "CFArrayGetCount") : NULL;
  const void *(*array_get)(const void *, long) = cf ? dlsym(cf, "CFArrayGetValueAtIndex") : NULL;
  const uint8_t *(*data_bytes)(const void *) = cf ? dlsym(cf, "CFDataGetBytePtr") : NULL;
  
  long (*data_len)(const void *) = cf ? dlsym(cf, "CFDataGetLength") : NULL;
  void (*release)(const void *) = cf ? dlsym(cf, "CFRelease") : NULL;
  const void *anchors = NULL;

  if (!copy_anchors || !copy_data || !array_count || !array_get || !data_bytes || !data_len || !release) return;
  if (copy_anchors(&anchors) != 0 || !anchors) return;

  for (long i = 0; i < array_count(anchors); i++) {
    const void *data = copy_data(array_get(anchors, i));
    if (!data) continue;
    tls_push_der_as_pem(js, out, data_bytes(data), (size_t)data_len(data));
    release(data);
  }
  
  release(anchors);
}
#elif defined(_WIN32)
static void tls_load_root_certificates(ant_t *js, ant_value_t out) {
  HCERTSTORE store = CertOpenSystemStoreA(0, "ROOT");
  PCCERT_CONTEXT cert = NULL;

  if (!store) return;
  while ((cert = CertEnumCertificatesInStore(store, cert)) != NULL)
    tls_push_der_as_pem(js, out, cert->pbCertEncoded, cert->cbCertEncoded);
  CertCloseStore(store, 0);
}
#else
static void tls_load_root_certificates(ant_t *js, ant_value_t out) {
  static const char *const bundles[] = {
    "/etc/ssl/certs/ca-certificates.crt",
    "/etc/pki/tls/certs/ca-bundle.crt",
    "/etc/ssl/ca-bundle.pem",
    "/etc/pki/tls/cacert.pem",
    "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem",
    "/etc/ssl/certs/ca-bundle.crt",
  };
  
  const char *path = getenv(X509_get_default_cert_file_env());
  BIO *bio = NULL;
  X509 *cert = NULL;

  if (!path || access(path, R_OK) != 0) path = X509_get_default_cert_file();
  for (size_t i = 0; access(path, R_OK) != 0 && i < sizeof(bundles) / sizeof(bundles[0]); i++) path = bundles[i];

  bio = BIO_new_file(path, "r");
  if (!bio) return;

  while ((cert = PEM_read_bio_X509(bio, NULL, NULL, NULL)) != NULL) {
    uint8_t *der = NULL;
    int der_len = i2d_X509(cert, &der);
    if (der_len > 0) tls_push_der_as_pem(js, out, der, (size_t)der_len);
    OPENSSL_free(der);
    X509_free(cert);
  }
  
  ERR_clear_error();
  BIO_free(bio);
}
#endif

static ant_value_t js_tls_root_certificates(ant_params_t) {
  ant_value_t cached = js_get_slot(call_func, SLOT_DATA);
  ant_value_t out = 0;

  if (vtype(cached) == kTypeArray) return cached;

  out = Ant_Array_Create(js);
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, out);
  
  tls_load_root_certificates(js, out);
  builtin_object_freeze(js, &out, 1, Ant_Value_Undefined, call_this, call_func);
  
  js_set_slot_wb(js, call_func, SLOT_DATA, out);
  
  return out;
}

ant_value_t tls_library(ant_t *js) {
  ant_value_t lib = Ant_Object_CreateBare(js);
  ant_value_t version = js_mkstr(js, "unknown", 7);
  ant_value_t connect = Ant_Function_Create(js_tls_connect);
  ant_value_t create_secure_context = Ant_Function_Create(js_tls_create_context);
  
  tls_context *ctx = default_tls_context();
  const char *version_str = NULL;

  if (ctx && ctx->version) {
    version_str = ctx->version();
    if (version_str) version = js_mkstr(js, version_str, strlen(version_str));
  }
  
  if (ctx && ctx->free_ctx) ctx->free_ctx(ctx);
  tls_init_context_proto(js);
  tls_init_socket_proto(js);
  tls_init_server_proto(js);
  
  if (!js->builtins.tls_context_ctor) js->builtins.tls_context_ctor = Ant_Function_CreateConstructor(
    js, js_tls_secure_context_ctor, 
    js->builtins.tls_context_proto, "SecureContext", 4
  );
  
  js_set(js, lib, "version", version);
  js_set(js, lib, "TLSSocket", js->builtins.tls_socket_ctor);
  js_set(js, lib, "Server", js->builtins.tls_server_ctor);
  js_set(js, lib, "createServer", Ant_Function_Create(js_tls_create_server));
  js_set(js, lib, "SecureContext", js->builtins.tls_context_ctor);
  js_set(js, lib, "createSecureContext", create_secure_context);
  js_set(js, lib, "connect", connect);
  js_set(js, lib, "createConnection", connect);
  js_set(js, lib, "isSecureContext", Ant_Function_Create(js_tls_is_context));
  js_set(js, lib, "setConfigPath", Ant_Function_Create(js_tls_set_config_path));
  js_set(js, lib, "checkServerIdentity", Ant_Function_Create(js_tls_check_server_identity));
  js_set(js, lib, "getCiphers", Ant_Function_Create(js_tls_get_ciphers));
  
  js_set_getter_desc(
    js, lib, "rootCertificates", 16,
    js_heavy_mkfun(js, js_tls_root_certificates, Ant_Value_Undefined), JS_DESC_E
  );
  
  js_set(js, lib, "DEFAULT_ECDH_CURVE", js_mkstr(js, "auto", 4));
  js_set(js, lib, "DEFAULT_MIN_VERSION", js_mkstr(js, "TLSv1.2", 7));
  js_set(js, lib, "DEFAULT_MAX_VERSION", js_mkstr(js, "TLSv1.3", 7));
  js_set(js, lib, "CLIENT_RENEG_LIMIT", Ant_Value_FromNumber(3));
  js_set(js, lib, "CLIENT_RENEG_WINDOW", Ant_Value_FromNumber(600));
  js_set(js, lib, "default", lib);
  js_set_tostringtag(js, lib, js_mkstr(js, "tls", 3));
  
  return lib;
}

void gc_mark_tls(ant_t *js, gc_mark_fn mark) {
  for (ant_tls_server_t *server = js->tls_servers; server; server = server->next) {
    mark(js, server->obj);
    if (vtype(server->secure_context) != kTypeUndefined) mark(js, server->secure_context);
    if (vtype(server->sni_callback) != kTypeUndefined) mark(js, server->sni_callback);
    if (vtype(server->alpn_callback) != kTypeUndefined) mark(js, server->alpn_callback);
  }

  ant_tls_socket_t *socket = NULL;
  for (socket = js->tls_sockets; socket; socket = socket->next) {
    mark(js, socket->obj);
    if (vtype(socket->secure_context) != kTypeUndefined) mark(js, socket->secure_context);
    if (vtype(socket->hook_error) != kTypeUndefined) mark(js, socket->hook_error);
    for (tls_write_req_t *write = socket->writes; write; write = write->next) 
      if (vtype(write->callback) != kTypeUndefined) mark(js, write->callback);
    for (tls_write_req_t *write = socket->pending_writes; write; write = write->next) 
      if (vtype(write->callback) != kTypeUndefined) mark(js, write->callback);
  }
}
