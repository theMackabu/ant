#include <compat.h>

#ifndef _WIN32
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#else
#include <winsock2.h>
#include <ws2tcpip.h>
#endif
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "gc/uv.h"
#include "net/connection.h"
#include "net/listener.h"

static constexpr size_t ANT_CONN_READ_BUFFER_SIZE = 16 * 1024;

typedef struct ant_conn_write_req_s ant_conn_write_req_t;
typedef struct ant_conn_connect_req_s ant_conn_connect_req_t;

struct ant_conn_write_req_s {
  uv_write_t req;
  uv_buf_t buf;
  ant_conn_t *conn;
  ant_conn_write_cb cb;
  void *user_data;
  ant_conn_write_req_t *next;
};

typedef struct {
  uv_shutdown_t req;
  ant_conn_t *conn;
} ant_conn_shutdown_req_t;

typedef struct {
  uv_timer_t timer;
  struct ant_conn_connect_req_s *req;
} ant_conn_attempt_timer_t;

struct ant_conn_connect_req_s {
  uv_connect_t connect_req;
  uv_getaddrinfo_t resolver_req;
  ant_conn_attempt_timer_t *attempt;
  uint64_t attempt_timeout_ms;
  bool attempt_timed_out;
  ant_conn_t *conn;
  ant_conn_connect_cb cb;
  void *user_data;
  struct sockaddr_storage *targets;
  uint32_t target_count;
  uint32_t target_next;
  struct sockaddr_storage target;
  int port;
};

static void ant_conn_restart_timer(ant_conn_t *conn);
static void ant_conn_close_cb(uv_handle_t *handle);
static void ant_conn_finish_close(ant_conn_t *conn);
static void ant_conn_submit_shutdown(ant_conn_t *conn);

static void ant_listener_remove_conn(ant_listener_t *listener, ant_conn_t *conn) {
  ant_conn_t **it = NULL;
  if (!listener || !conn) return;
  for (it = &listener->connections; *it; it = &(*it)->next) 
    if (*it == conn) { *it = conn->next; return; }
}

static bool ant_conn_format_addr(
  const struct sockaddr_storage *addr,
  char *out_addr, size_t out_addr_len, char *out_family,
  size_t out_family_len, uint16_t *out_port
) {
  if (addr->ss_family == AF_INET) {
    const struct sockaddr_in *in = (const struct sockaddr_in *)addr;
    uv_ip4_name(in, out_addr, out_addr_len);
    memcpy(out_family, "IPv4", out_family_len < 5 ? out_family_len : 5);
    *out_port = ntohs(in->sin_port);
    return true;
  }

  if (addr->ss_family == AF_INET6) {
    const struct sockaddr_in6 *in6 = (const struct sockaddr_in6 *)addr;
    uv_ip6_name(in6, out_addr, out_addr_len);
    memcpy(out_family, "IPv6", out_family_len < 5 ? out_family_len : 5);
    *out_port = ntohs(in6->sin6_port);
    return true;
  }

  return false;
}

static bool ant_conn_store_addr(
  uv_tcp_t *handle,
  int (*get_name)(const uv_tcp_t *, struct sockaddr *, int *),
  char *out_addr, size_t out_addr_len, char *out_family,
  size_t out_family_len, uint16_t *out_port
) {
  struct sockaddr_storage addr;
  int len = sizeof(addr);
  if (get_name(handle, (struct sockaddr *)&addr, &len) != 0) return false;
  return ant_conn_format_addr(&addr, out_addr, out_addr_len, out_family, out_family_len, out_port);
}

static bool ant_conn_store_peer_addr(ant_conn_t *conn) {
  if (!conn || conn->kind != ANT_CONN_KIND_TCP) return false;
  bool stored = ant_conn_store_addr(
    &conn->handle.tcp,
    (int (*)(const uv_tcp_t *, struct sockaddr *, int *))uv_tcp_getpeername,
    conn->remote_addr,
    sizeof(conn->remote_addr), conn->remote_family,
    sizeof(conn->remote_family), &conn->remote_port
  );
  
  if (stored) conn->has_remote_addr = true;
  return stored;
}

static bool ant_conn_store_local_addr(ant_conn_t *conn) {
  if (!conn || conn->kind != ANT_CONN_KIND_TCP) return false;
  bool stored = ant_conn_store_addr(
    &conn->handle.tcp,
    (int (*)(const uv_tcp_t *, struct sockaddr *, int *))uv_tcp_getsockname,
    conn->local_addr,
    sizeof(conn->local_addr), conn->local_family,
    sizeof(conn->local_family), &conn->local_port
  );
  
  if (stored) conn->has_local_addr = true;
  return stored;
}

static void ant_conn_timeout_cb(uv_timer_t *handle) {
  ant_conn_t *conn = (ant_conn_t *)handle->data;
  ant_listener_t *listener = conn ? conn->listener : NULL;

  if (!conn || conn->timeout_deadline == 0) return;

  uint64_t now = uv_now(handle->loop);
  if (conn->timeout_deadline > now) {
    conn->timer_fires_at = conn->timeout_deadline;
    uv_timer_start(handle, ant_conn_timeout_cb, conn->timeout_deadline - now, 0);
    return;
  }

  size_t queued = conn->timeout_reads_only ? 0 : ant_conn_write_queue_size(conn);
  if (queued > 0 && queued < conn->timeout_queued) {
    ant_conn_restart_timer(conn);
    return;
  }

  conn->timeout_deadline = 0;
  if (listener && listener->callbacks.on_timeout) {
    listener->callbacks.on_timeout(conn, listener->user_data);
    return;
  }

  ant_conn_close(conn);
}

static void ant_conn_restart_timer(ant_conn_t *conn) {
  if (!conn || conn->closing) return;
  if (conn->timeout_ms == 0) {
    conn->timeout_deadline = 0;
    return;
  }

  conn->timeout_queued = ant_conn_write_queue_size(conn);
  conn->timeout_deadline = uv_now(conn->timer.loop) + conn->timeout_ms;
  if (uv_is_active((uv_handle_t *)&conn->timer) && conn->timer_fires_at <= conn->timeout_deadline) return;

  conn->timer_fires_at = conn->timeout_deadline;
  uv_timer_start(&conn->timer, ant_conn_timeout_cb, conn->timeout_ms, 0);
}

static void ant_conn_alloc_cb(uv_handle_t *handle, size_t suggested_size, uv_buf_t *buf) {
  ant_conn_t *conn = (ant_conn_t *)handle->data;
  size_t next_cap = 0;
  char *next = NULL;

  if (!conn) {
    buf->base = NULL;
    buf->len = 0;
    return;
  }

  if (conn->buffer_len + suggested_size > conn->buffer_cap - conn->buffer_offset) {
  if (conn->buffer_offset > 0 && conn->buffer_len > 0) memmove(conn->buffer, conn->buffer + conn->buffer_offset, conn->buffer_len);
  else if (conn->buffer_offset > 0) conn->buffer_len = 0;
  conn->buffer_offset = 0;

  if (conn->buffer_len + suggested_size > conn->buffer_cap) {
    next_cap = conn->buffer_cap ? conn->buffer_cap * 2 : ANT_CONN_READ_BUFFER_SIZE;
    while (next_cap < conn->buffer_len + suggested_size) next_cap *= 2;
    next = realloc(conn->buffer, next_cap);
    if (!next) {
      buf->base = NULL;
      buf->len = 0;
      return;
    }
    conn->buffer = next;
    conn->buffer_cap = next_cap;
  }}

  buf->base = conn->buffer + conn->buffer_offset + conn->buffer_len;
  buf->len = conn->buffer_cap - conn->buffer_offset - conn->buffer_len;
}

static void ant_conn_read_cb(uv_stream_t *stream, ssize_t nread, const uv_buf_t *buf) {
  GC_UV_CALLBACK(stream);
  ant_conn_t *conn = (ant_conn_t *)stream->data;
  ant_listener_t *listener = conn ? conn->listener : NULL;
  if (!conn || !listener) return;

  if (nread < 0) {
    if (nread == UV_EOF) {
      conn->read_eof = true;
      uv_read_stop(ant_conn_stream(conn));
      if (listener->callbacks.on_end)
        listener->callbacks.on_end(conn, listener->user_data);
      return;
    }

    if (listener->callbacks.on_error) listener->callbacks.on_error(
      conn, (int)nread, listener->user_data
    );
    
    ant_conn_close(conn);
    return;
  }

  if (nread == 0) return;

  conn->bytes_read += (uint64_t)nread;
  conn->buffer_len += (size_t)nread;
  ant_conn_restart_timer(conn);

  if (listener->callbacks.on_read)
    listener->callbacks.on_read(conn, nread, listener->user_data);
}

static void ant_conn_finish_writes(ant_conn_write_req_t *wr, int status) {
  while (wr) {
    ant_conn_write_req_t *next = wr->next;
    if (status >= 0) wr->conn->bytes_written += (uint64_t)wr->buf.len;
    if (wr->cb) wr->cb(wr->conn, status, wr->user_data);
    free(wr->buf.base);
    free(wr);
    wr = next;
  }
}

static void ant_conn_write_cb_impl(uv_write_t *req, int status) {
  GC_UV_CALLBACK(req->handle);

  ant_conn_write_req_t *wr = (ant_conn_write_req_t *)req;
  ant_conn_t *conn = wr->conn;

  if (status == 0 && conn->timeout_ms && !conn->timeout_reads_only) ant_conn_restart_timer(conn);

  ant_conn_finish_writes(wr, status);
}

static void ant_conn_finish_shutdown(ant_conn_t *conn, int status) {
  ant_listener_t *listener = conn->listener;
  conn->write_done = true;

  if (listener && listener->callbacks.on_shutdown)
    listener->callbacks.on_shutdown(conn, status, listener->user_data);

  if (!conn->close_after_read_done || conn->read_done || status < 0) ant_conn_close(conn);
}

static void ant_conn_shutdown_cb(uv_shutdown_t *req, int status) {
  GC_UV_CALLBACK(req->handle);
  
  ant_conn_shutdown_req_t *shutdown_req = (ant_conn_shutdown_req_t *)req;
  ant_conn_t *conn = shutdown_req ? shutdown_req->conn : NULL;
  free(shutdown_req);
  
  if (conn) ant_conn_finish_shutdown(conn, status);
}

static void ant_conn_finish_close(ant_conn_t *conn) {
  ant_listener_t *listener = conn ? conn->listener : NULL;
  if (!conn) return;

  ant_conn_write_req_t *pending = conn->early_writes;
  conn->early_writes = conn->early_writes_tail = NULL;
  conn->early_bytes = 0;
  ant_conn_finish_writes(pending, UV_ECANCELED);

  if (listener) {
    ant_listener_remove_conn(listener, conn);
    if (listener->callbacks.on_conn_close) 
      listener->callbacks.on_conn_close(conn, listener->user_data);
  }

  free(conn->buffer);
  free(conn);
}

static void ant_conn_close_cb(uv_handle_t *handle) {
  ant_conn_t *conn = (ant_conn_t *)handle->data;
  if (!conn) return;
  if (--conn->close_handles > 0) return;
  ant_conn_finish_close(conn);
}

ant_conn_t *ant_conn_create_tcp(ant_listener_t *listener, uint64_t timeout_ms) {
  ant_conn_t *conn = NULL;

  if (!listener || !listener->loop) return NULL;

  conn = calloc(1, sizeof(*conn));
  if (!conn) return NULL;

  conn->kind = ANT_CONN_KIND_TCP;
  conn->listener = listener;
  conn->timeout_ms = timeout_ms;
  conn->buffer_cap = ANT_CONN_READ_BUFFER_SIZE;
  conn->buffer = malloc(conn->buffer_cap);
  
  if (!conn->buffer) {
    free(conn);
    return NULL;
  }

  uv_tcp_init(listener->loop, &conn->handle.tcp);
  uv_timer_init(listener->loop, &conn->timer);
  conn->handle.tcp.data = conn;
  conn->timer.data = conn;
  
  return conn;
}

ant_conn_t *ant_conn_create_pipe(ant_listener_t *listener, uint64_t timeout_ms) {
  ant_conn_t *conn = NULL;

  if (!listener || !listener->loop) return NULL;

  conn = calloc(1, sizeof(*conn));
  if (!conn) return NULL;

  conn->kind = ANT_CONN_KIND_PIPE;
  conn->listener = listener;
  conn->timeout_ms = timeout_ms;
  conn->buffer_cap = ANT_CONN_READ_BUFFER_SIZE;
  conn->buffer = malloc(conn->buffer_cap);
  
  if (!conn->buffer) {
    free(conn);
    return NULL;
  }

  uv_pipe_init(listener->loop, &conn->handle.pipe, 0);
  uv_timer_init(listener->loop, &conn->timer);
  conn->handle.pipe.data = conn;
  conn->timer.data = conn;
  
  return conn;
}

int ant_conn_accept(ant_conn_t *conn, uv_stream_t *server_stream) {
  if (!conn || !server_stream) return UV_EINVAL;

  if (uv_accept(server_stream, ant_conn_stream(conn)) != 0)
    return UV_ECONNABORTED;

  if (conn->kind == ANT_CONN_KIND_TCP) {
    ant_conn_store_peer_addr(conn);
    ant_conn_store_local_addr(conn);
  }
  
  conn->next = conn->listener->connections;
  conn->listener->connections = conn;
  
  return 0;
}

int ant_conn_open_fd(ant_listener_t *listener, int fd, uint64_t timeout_ms, ant_conn_t **out) {
#ifdef _WIN32
  return UV_ENOTSUP;
#else
  ant_conn_t *conn = NULL;
  int rc = 0;

  if (!listener || !out || fd < 0) return UV_EINVAL;

  uv_handle_type type = uv_guess_handle(fd);
  if (type != UV_TCP && type != UV_NAMED_PIPE) return UV_EINVAL;

  conn = type == UV_TCP
    ? ant_conn_create_tcp(listener, timeout_ms)
    : ant_conn_create_pipe(listener, timeout_ms);
  if (!conn) return UV_ENOMEM;

  rc = type == UV_TCP
    ? uv_tcp_open(&conn->handle.tcp, fd)
    : uv_pipe_open(&conn->handle.pipe, fd);

  if (rc != 0) {
    conn->listener = NULL;
    ant_conn_close(conn);
    return rc;
  }

  ant_conn_store_peer_addr(conn);
  ant_conn_store_local_addr(conn);
  *out = conn;

  return 0;
#endif
}

static void ant_conn_init_tcp(ant_conn_t *conn, uv_loop_t *loop) {
  uv_tcp_init(loop, &conn->handle.tcp);
  conn->handle.tcp.data = conn;
  if (conn->unrefd) uv_unref((uv_handle_t *)&conn->handle.tcp);
}

static bool ant_conn_store_target(ant_conn_connect_req_t *req) {
  ant_conn_t *conn = req->conn;
  return ant_conn_format_addr(
    &req->target, conn->remote_addr, sizeof(conn->remote_addr),
    conn->remote_family, sizeof(conn->remote_family), &conn->remote_port
  );
}

static bool ant_conn_is_any_addr(const struct sockaddr_storage *addr) {
  if (addr->ss_family == AF_INET) return ((const struct sockaddr_in *)addr)->sin_addr.s_addr == htonl(INADDR_ANY);
  return addr->ss_family == AF_INET6 && IN6_IS_ADDR_UNSPECIFIED(&((const struct sockaddr_in6 *)addr)->sin6_addr);
}

static void ant_conn_attempt_closed(uv_handle_t *handle) {
  free(handle->data);
}

static void ant_conn_connect_req_free(ant_conn_connect_req_t *req) {
  if (req->attempt) {
    req->attempt->req = NULL;
    uv_close((uv_handle_t *)&req->attempt->timer, ant_conn_attempt_closed);
  }
  free(req->targets);
  free(req);
}

static void ant_conn_flush_early(ant_conn_t *conn) {
  uv_stream_t *stream = ant_conn_stream(conn);
  uv_buf_t buffers[16];

  while (conn->early_writes) {
    ant_conn_write_req_t *first = conn->early_writes;
    ant_conn_write_req_t *last;
    unsigned count = 0;

    do {
      last = conn->early_writes;
      conn->early_writes = last->next;
      conn->early_bytes -= last->buf.len;
      buffers[count++] = last->buf;
    } while (conn->early_writes && count < countof(buffers));

    last->next = NULL;
    if (!conn->early_writes) conn->early_writes_tail = NULL;

    int rc = uv_write(&first->req, stream, buffers, count, ant_conn_write_cb_impl);
    if (rc == 0) continue;

    ant_conn_finish_writes(first, rc);
    if (conn->closing) return;
  }

  if (conn->shutting_down) ant_conn_submit_shutdown(conn);
}

static void ant_conn_connect_finish(ant_conn_connect_req_t *req, int status) {
  ant_conn_t *conn = req->conn;
  ant_conn_connect_cb cb = req->cb;
  void *user_data = req->user_data;

  if (conn->kind == ANT_CONN_KIND_TCP && !conn->closing) {
    bool stored = ant_conn_store_target(req);
    if (status == 0) conn->has_remote_addr = ant_conn_is_any_addr(&req->target) ? ant_conn_store_peer_addr(conn) : stored;
  }

  conn->connect = NULL;
  ant_conn_connect_req_free(req);
  if (conn->closing) return;

  if (status == 0) {
    if (conn->kind == ANT_CONN_KIND_TCP) {
      ant_conn_store_local_addr(conn);
      if (conn->no_delay) uv_tcp_nodelay(&conn->handle.tcp, 1);
      if (conn->keep_alive) uv_tcp_keepalive(&conn->handle.tcp, 1, conn->keep_alive_delay_secs);
    }
    ant_conn_flush_early(conn);
    if (conn->closing) return;
  }

  if (cb) cb(conn, status, user_data);
}

static int sockaddr_from_addrinfo(const struct addrinfo *res, int port, struct sockaddr_storage *out) {
  if (!res || !out) return UV_EINVAL;

  memset(out, 0, sizeof(*out));
  if (res->ai_family == AF_INET) {
    struct sockaddr_in sa;
    memcpy(&sa, res->ai_addr, sizeof(sa));
    sa.sin_port = htons((uint16_t)port);
    memcpy(out, &sa, sizeof(sa));
    return 0;
  }

  if (res->ai_family == AF_INET6) {
    struct sockaddr_in6 sa6;
    memcpy(&sa6, res->ai_addr, sizeof(sa6));
    sa6.sin6_port = htons((uint16_t)port);
    memcpy(out, &sa6, sizeof(sa6));
    return 0;
  }
  
  return UV_ENOENT;
}

static int sockaddr_from_ip_literal(const char *hostname, int port, struct sockaddr_storage *out) {
  int rc = 0;

  if (!hostname || !out) return UV_EINVAL;
  memset(out, 0, sizeof(*out));

  rc = uv_ip4_addr(hostname, port, (struct sockaddr_in *)out);
  if (rc == 0) return 0;

  rc = uv_ip6_addr(hostname, port, (struct sockaddr_in6 *)out);
  return rc;
}

static void ant_conn_connect_cb_impl(uv_connect_t *connect_req, int status);
static void ant_conn_connect_failed(ant_conn_connect_req_t *req, int status);

static void ant_conn_attempt_timeout_cb(uv_timer_t *timer) {
  GC_UV_CALLBACK(timer);
  ant_conn_connect_req_t *req = ((ant_conn_attempt_timer_t *)timer->data)->req;
  if (!req || req->conn->closing || req->conn->connect_waiting) return;

  req->attempt_timed_out = true;
  ant_conn_connect_failed(req, UV_ETIMEDOUT);
}

static void ant_conn_attempt_arm(ant_conn_connect_req_t *req) {
  if (!req->attempt_timeout_ms || req->target_next >= req->target_count) return;

  if (!req->attempt) {
    ant_conn_attempt_timer_t *attempt = calloc(1, sizeof(*attempt));
    if (!attempt) return;
    uv_timer_init(req->conn->handle.tcp.loop, &attempt->timer);
    attempt->timer.data = attempt;
    attempt->req = req;
    req->attempt = attempt;
  }

  if (req->conn->unrefd) uv_unref((uv_handle_t *)&req->attempt->timer);
  uv_timer_start(&req->attempt->timer, ant_conn_attempt_timeout_cb, req->attempt_timeout_ms, 0);
}

static int ant_conn_start_connect(ant_conn_connect_req_t *req) {
  const struct sockaddr *target = (const struct sockaddr *)&req->target;
  req->connect_req.data = req;
  int rc = uv_tcp_connect(&req->connect_req, &req->conn->handle.tcp, target, ant_conn_connect_cb_impl);
  if (rc == 0) ant_conn_attempt_arm(req);
  return rc;
}

static void ant_conn_connect_retry_cb(uv_handle_t *handle);

static void ant_conn_connect_failed(ant_conn_connect_req_t *req, int status) {
  ant_conn_t *conn = req->conn;
  if (conn->closing || req->target_next >= req->target_count) {
    ant_conn_connect_finish(req, status);
    return;
  }

  conn->connect_waiting = true;
  uv_close((uv_handle_t *)&conn->handle.tcp, ant_conn_connect_retry_cb);
}

static void ant_conn_connect_next(ant_conn_connect_req_t *req) {
  if (req->target_next >= req->target_count) {
    ant_conn_connect_finish(req, UV_EAI_NODATA);
    return;
  }

  req->target = req->targets[req->target_next++];
  int rc = ant_conn_start_connect(req);
  if (rc != 0) ant_conn_connect_failed(req, rc);
}

static void ant_conn_connect_cb_impl(uv_connect_t *connect_req, int status) {
  GC_UV_CALLBACK(connect_req->handle);
  ant_conn_connect_req_t *req = (ant_conn_connect_req_t *)connect_req->data;
  if (req->attempt) uv_timer_stop(&req->attempt->timer);

  if (req->attempt_timed_out) {
    req->attempt_timed_out = false;
    return;
  }

  if (status == 0) ant_conn_connect_finish(req, 0);
  else ant_conn_connect_failed(req, status);
}

static bool ant_conn_connect_resume(ant_conn_connect_req_t *req) {
  ant_conn_t *conn = req->conn;
  conn->connect_waiting = false;
  if (!conn->closing) return true;

  conn->connect = NULL;
  ant_conn_connect_req_free(req);
  if (--conn->close_handles == 0) ant_conn_finish_close(conn);
  return false;
}

static void ant_conn_connect_retry_cb(uv_handle_t *handle) {
  GC_UV_CALLBACK(handle);
  ant_conn_t *conn = (ant_conn_t *)handle->data;
  ant_conn_connect_req_t *req = conn->connect;
  if (!ant_conn_connect_resume(req)) return;

  ant_conn_init_tcp(conn, handle->loop);
  ant_conn_connect_next(req);
}

static bool ant_conn_targets_from_addrinfo(ant_conn_connect_req_t *req, const struct addrinfo *res) {
  uint32_t count = 0;
  for (const struct addrinfo *it = res; it; it = it->ai_next) count++;

  req->targets = calloc(count ? count : 1, sizeof(*req->targets));
  if (!req->targets) return false;

  for (const struct addrinfo *it = res; it; it = it->ai_next)
    if (sockaddr_from_addrinfo(it, req->port, &req->targets[req->target_count]) == 0) req->target_count++;

  return true;
}

static void ant_conn_resolved_cb(uv_getaddrinfo_t *resolver, int status, struct addrinfo *res) {
  GC_UV_CALLBACK(resolver);
  ant_conn_connect_req_t *req = (ant_conn_connect_req_t *)resolver->data;
  if (status == 0 && !ant_conn_targets_from_addrinfo(req, res)) status = UV_ENOMEM;
  if (res) uv_freeaddrinfo(res);

  if (!ant_conn_connect_resume(req)) return;
  if (status == 0) ant_conn_connect_next(req);
  else ant_conn_connect_finish(req, status);
}

static ant_conn_connect_req_t *ant_conn_connect_begin(ant_conn_t *conn, int port, ant_conn_connect_cb cb, void *user_data) {
  ant_conn_connect_req_t *req = calloc(1, sizeof(*req));
  if (!req) return NULL;

  req->conn = conn;
  req->cb = cb;
  req->user_data = user_data;
  req->port = port;
  conn->connect = req;
  return req;
}

static int ant_conn_connect_abort(ant_conn_connect_req_t *req, int status) {
  if (req->conn->kind == ANT_CONN_KIND_TCP) ant_conn_store_target(req);
  req->conn->connect = NULL;
  req->conn->connect_waiting = false;
  ant_conn_connect_req_free(req);
  return status;
}

int ant_conn_connect_tcp(
  ant_conn_t *conn,
  const char *hostname,
  int port,
  uint64_t attempt_timeout_ms,
  ant_conn_connect_cb cb,
  void *user_data
) {
  struct addrinfo hints = { .ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM };

  if (!conn || conn->kind != ANT_CONN_KIND_TCP || !hostname || port <= 0 || port > 65535) return UV_EINVAL;

  ant_conn_connect_req_t *req = ant_conn_connect_begin(conn, port, cb, user_data);
  if (!req) return UV_ENOMEM;
  req->attempt_timeout_ms = attempt_timeout_ms;

  if (sockaddr_from_ip_literal(hostname, port, &req->target) == 0) {
    int rc = ant_conn_start_connect(req);
    return rc == 0 ? 0 : ant_conn_connect_abort(req, rc);
  }

  req->target.ss_family = AF_UNSPEC;
  conn->connect_waiting = true;
  req->resolver_req.data = req;
  int rc = uv_getaddrinfo(conn->handle.tcp.loop, &req->resolver_req, ant_conn_resolved_cb, hostname, NULL, &hints);
  return rc == 0 ? 0 : ant_conn_connect_abort(req, rc);
}

int ant_conn_connect_addresses(
  ant_conn_t *conn,
  const struct sockaddr_storage *addresses,
  uint32_t count,
  uint64_t attempt_timeout_ms,
  ant_conn_connect_cb cb,
  void *user_data
) {
  if (!conn || conn->kind != ANT_CONN_KIND_TCP || !addresses || count == 0) return UV_EINVAL;

  ant_conn_connect_req_t *req = ant_conn_connect_begin(conn, 0, cb, user_data);
  if (!req) return UV_ENOMEM;
  req->attempt_timeout_ms = attempt_timeout_ms;

  req->targets = malloc((size_t)count * sizeof(*req->targets));
  if (!req->targets) return ant_conn_connect_abort(req, UV_ENOMEM);
  memcpy(req->targets, addresses, (size_t)count * sizeof(*req->targets));
  req->target_count = count;
  req->target_next = 1;
  req->target = req->targets[0];

  int rc = ant_conn_start_connect(req);
  return rc == 0 ? 0 : ant_conn_connect_abort(req, rc);
}

int ant_conn_connect_pipe(
  ant_conn_t *conn,
  const char *path,
  ant_conn_connect_cb cb,
  void *user_data
) {
  if (!conn || conn->kind != ANT_CONN_KIND_PIPE || !path || !*path) return UV_EINVAL;

  ant_conn_connect_req_t *req = ant_conn_connect_begin(conn, 0, cb, user_data);
  if (!req) return UV_ENOMEM;

  req->connect_req.data = req;
  uv_pipe_connect(&req->connect_req, &conn->handle.pipe, path, ant_conn_connect_cb_impl);
  return 0;
}

void ant_conn_start(ant_conn_t *conn) {
  if (!conn || conn->closing) return;
  conn->read_paused = false;
  ant_conn_restart_timer(conn);
  uv_read_start(ant_conn_stream(conn), ant_conn_alloc_cb, ant_conn_read_cb);
}

void ant_conn_set_user_data(ant_conn_t *conn, void *user_data) {
  if (conn) conn->user_data = user_data;
}

void *ant_conn_get_user_data(const ant_conn_t *conn) {
  return conn ? conn->user_data : NULL;
}

const char *ant_conn_buffer(const ant_conn_t *conn) {
  return conn ? conn->buffer + conn->buffer_offset : NULL;
}

size_t ant_conn_buffer_len(const ant_conn_t *conn) {
  return conn ? conn->buffer_len : 0;
}

void ant_conn_set_timeout_ms(ant_conn_t *conn, uint64_t timeout_ms) {
  if (!conn) return;
  conn->timeout_ms = timeout_ms;
  ant_conn_restart_timer(conn);
}

void ant_conn_set_timeout_reads_only(ant_conn_t *conn, bool enable) {
  if (conn) conn->timeout_reads_only = enable;
}

uint64_t ant_conn_timeout_ms(const ant_conn_t *conn) {
  return conn ? conn->timeout_ms : 0;
}

bool ant_conn_is_closing(const ant_conn_t *conn) {
  return !conn || conn->closing;
}

bool ant_conn_has_local_addr(const ant_conn_t *conn) {
  return conn && conn->has_local_addr;
}

bool ant_conn_has_remote_addr(const ant_conn_t *conn) {
  return conn && conn->has_remote_addr;
}

const char *ant_conn_local_addr(const ant_conn_t *conn) {
  return conn ? conn->local_addr : NULL;
}

const char *ant_conn_remote_addr(const ant_conn_t *conn) {
  return conn ? conn->remote_addr : NULL;
}

const char *ant_conn_local_family(const ant_conn_t *conn) {
  return conn ? conn->local_family : NULL;
}

const char *ant_conn_remote_family(const ant_conn_t *conn) {
  return conn ? conn->remote_family : NULL;
}

int ant_conn_local_port(const ant_conn_t *conn) {
  return conn ? conn->local_port : 0;
}

int ant_conn_remote_port(const ant_conn_t *conn) {
  return conn ? conn->remote_port : 0;
}

void ant_conn_pause_read(ant_conn_t *conn) {
  if (!conn || conn->closing) return;
  conn->read_paused = true;
  uv_read_stop(ant_conn_stream(conn));
}

void ant_conn_resume_read(ant_conn_t *conn) {
  if (!conn || conn->closing || conn->read_eof || !conn->read_paused) return;
  conn->read_paused = false;
  ant_conn_restart_timer(conn);
  uv_read_start(ant_conn_stream(conn), ant_conn_alloc_cb, ant_conn_read_cb);
}

static void ant_conn_submit_shutdown(ant_conn_t *conn) {
  ant_conn_shutdown_req_t *req = calloc(1, sizeof(*req));
  if (!req) {
    ant_conn_finish_shutdown(conn, UV_ENOMEM);
    return;
  }

  req->conn = conn;
  int rc = uv_shutdown(&req->req, ant_conn_stream(conn), ant_conn_shutdown_cb);
  if (rc == 0) return;
  free(req);
  ant_conn_finish_shutdown(conn, rc);
}

void ant_conn_shutdown(ant_conn_t *conn) {
  if (!conn || conn->closing || conn->shutting_down) return;
  conn->shutting_down = true;
  if (!conn->connect && !conn->resolving) ant_conn_submit_shutdown(conn);
}

void ant_conn_shutdown_write(ant_conn_t *conn) {
  if (!conn) return;
  conn->close_after_read_done = true;
  ant_conn_shutdown(conn);
}

void ant_conn_mark_read_done(ant_conn_t *conn) {
  if (!conn) return;
  conn->read_done = true;
  if (conn->write_done) ant_conn_close(conn);
}

void ant_conn_ref(ant_conn_t *conn) {
  if (!conn) return;
  conn->unrefd = false;
  if (!uv_is_closing((uv_handle_t *)ant_conn_stream(conn))) uv_ref((uv_handle_t *)ant_conn_stream(conn));
  if (!uv_is_closing((uv_handle_t *)&conn->timer)) uv_ref((uv_handle_t *)&conn->timer);
}

void ant_conn_unref(ant_conn_t *conn) {
  if (!conn) return;
  conn->unrefd = true;
  if (!uv_is_closing((uv_handle_t *)ant_conn_stream(conn))) uv_unref((uv_handle_t *)ant_conn_stream(conn));
  if (!uv_is_closing((uv_handle_t *)&conn->timer)) uv_unref((uv_handle_t *)&conn->timer);
}

int ant_conn_set_no_delay(ant_conn_t *conn, bool enable) {
  if (!conn || conn->closing) return UV_EINVAL;
  if (conn->kind != ANT_CONN_KIND_TCP) return UV_ENOTSUP;
  conn->no_delay = enable;
  return conn->connect ? 0 : uv_tcp_nodelay(&conn->handle.tcp, enable ? 1 : 0);
}

int ant_conn_set_keep_alive(ant_conn_t *conn, bool enable, unsigned int delay_secs) {
  if (!conn || conn->closing) return UV_EINVAL;
  if (conn->kind != ANT_CONN_KIND_TCP) return UV_ENOTSUP;
  conn->keep_alive = enable;
  conn->keep_alive_delay_secs = delay_secs;
  return conn->connect ? 0 : uv_tcp_keepalive(&conn->handle.tcp, enable ? 1 : 0, delay_secs);
}

void ant_conn_consume(ant_conn_t *conn, size_t len) {
  if (!conn || conn->buffer_len == 0 || len == 0) return;
  if (len >= conn->buffer_len) {
    conn->buffer_offset = 0;
    conn->buffer_len = 0;
    return;
  }

  conn->buffer_offset += len;
  conn->buffer_len -= len;
}

void ant_conn_close(ant_conn_t *conn) {
  if (!conn || conn->closing) return;
  conn->closing = true;

  conn->close_handles = 0;
  if (!uv_is_closing((uv_handle_t *)&conn->timer)) {
    uv_timer_stop(&conn->timer);
    uv_close((uv_handle_t *)&conn->timer, ant_conn_close_cb);
    conn->close_handles++;
  }

  if (!uv_is_closing((uv_handle_t *)ant_conn_stream(conn))) {
    uv_close((uv_handle_t *)ant_conn_stream(conn), ant_conn_close_cb);
    conn->close_handles++;
  }

  if (conn->connect_waiting) conn->close_handles++;
  if (conn->close_handles == 0) ant_conn_finish_close(conn);
}

int ant_conn_write(ant_conn_t *conn, char *data, size_t len, ant_conn_write_cb cb, void *user_data) {
  ant_conn_write_req_t *wr = NULL;
  int rc = 0;

  if (!conn || conn->closing) {
    free(data);
    return UV_EPIPE;
  }

  wr = calloc(1, sizeof(*wr));
  if (!wr) {
    free(data);
    return UV_ENOMEM;
  }

  wr->buf = uv_buf_init(data, (unsigned int)len);
  wr->conn = conn;
  wr->cb = cb;
  wr->user_data = user_data;

  bool timed = conn->timeout_ms && !conn->timeout_reads_only;
  bool queued = timed && ant_conn_write_queue_size(conn) > 0;

  if (conn->connect || conn->resolving) {
    if (conn->early_writes_tail) conn->early_writes_tail->next = wr;
    else conn->early_writes = wr;
    conn->early_writes_tail = wr;
    conn->early_bytes += len;
  } else {
    rc = uv_write(&wr->req, ant_conn_stream(conn), &wr->buf, 1, ant_conn_write_cb_impl);
  }

  if (rc != 0) {
    free(wr->buf.base);
    free(wr);
    return rc;
  }

  if (queued) conn->timeout_queued += len;
  else if (timed) ant_conn_restart_timer(conn);

  return 0;
}

int ant_conn_try_write(ant_conn_t *conn, const char *data, size_t len) {
  if (!conn || conn->closing) return UV_EPIPE;
  if (conn->connect || conn->resolving) return 0;

  uv_stream_t *stream = ant_conn_stream(conn);
  if (uv_stream_get_write_queue_size(stream)) return 0;

  uv_buf_t buf = uv_buf_init((char *)data, (unsigned int)len);
  int n = uv_try_write(stream, &buf, 1);
  if (n <= 0) return 0;

  conn->bytes_written += (uint64_t)n;
  if ((size_t)n == len && !conn->timeout_reads_only) ant_conn_restart_timer(conn);
  return n;
}

int ant_conn_write_copy(
  ant_conn_t *conn, const char *data, size_t len,
  ant_conn_write_cb on_queued, ant_conn_write_cb on_inline, void *user_data
) {
  int n = ant_conn_try_write(conn, data, len);
  if (n < 0) return n;

  size_t done = (size_t)n;
  if (done == len) {
    if (on_inline) on_inline(conn, 0, user_data);
    return 0;
  }

  char *rest = malloc(len - done);
  if (!rest) return UV_ENOMEM;
  memcpy(rest, data + done, len - done);

  return ant_conn_write(conn, rest, len - done, on_queued, user_data);
}

size_t ant_conn_write_queue_size(const ant_conn_t *conn) {
  if (!conn) return 0;
  return conn->early_bytes + uv_stream_get_write_queue_size((const uv_stream_t *)&conn->handle);
}

uint64_t ant_conn_bytes_read(const ant_conn_t *conn) {
  return conn ? conn->bytes_read : 0;
}

uint64_t ant_conn_bytes_written(const ant_conn_t *conn) {
  return conn ? conn->bytes_written : 0;
}
