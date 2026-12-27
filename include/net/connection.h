#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <uv.h>

typedef struct ant_listener_s ant_listener_t;
typedef struct ant_conn_s ant_conn_t;

typedef enum: uint8_t {
  ANT_CONN_KIND_TCP = 0,
  ANT_CONN_KIND_PIPE,
} ant_conn_kind_t;

struct ant_conn_s {
  union {
    uv_tcp_t tcp;
    uv_pipe_t pipe;
  } handle;
  
  uv_timer_t timer;
  ant_listener_t *listener;
  
  void *user_data;
  char *buffer;
  struct ant_conn_s *next;
  
  struct ant_conn_connect_req_s *connect;
  struct ant_conn_write_req_s *early_writes;
  struct ant_conn_write_req_s *early_writes_tail;
  size_t early_bytes;
  
  size_t buffer_len;
  size_t buffer_cap;
  size_t buffer_offset;
  
  uint64_t timeout_ms;
  uint64_t timeout_deadline;
  uint64_t timer_fires_at;
  size_t timeout_queued;

  uint64_t bytes_read;
  uint64_t bytes_written;
  
  uint16_t local_port;
  uint16_t remote_port;
  ant_conn_kind_t kind;
  unsigned int keep_alive_delay_secs;
  uint8_t close_handles;
  
  bool connect_waiting: 1;
  bool resolving: 1;
  bool no_delay: 1;
  bool keep_alive: 1;
  bool unrefd: 1;
  bool closing: 1;
  bool shutting_down: 1;
  bool close_after_read_done: 1;
  bool write_done: 1;
  bool read_done: 1;
  bool read_paused: 1;
  bool read_eof: 1;
  bool has_local_addr: 1;
  bool has_remote_addr: 1;
  bool timeout_reads_only: 1;
  
  char local_family[8];
  char remote_family[8];
  char local_addr[64];
  char remote_addr[64];
};

void ant_conn_start(ant_conn_t *conn);
int ant_conn_try_write(ant_conn_t *conn, const char *data, size_t len);
typedef void (*ant_conn_connect_cb)(ant_conn_t *conn, int status, void *user_data);

ant_conn_t *ant_conn_create_tcp(ant_listener_t *listener, uint64_t timeout_ms);
ant_conn_t *ant_conn_create_pipe(ant_listener_t *listener, uint64_t timeout_ms);

int ant_conn_accept(ant_conn_t *conn, uv_stream_t *server_stream);
int ant_conn_open_fd(ant_listener_t *listener, int fd, uint64_t timeout_ms, ant_conn_t **out);
int ant_conn_connect_pipe(ant_conn_t *conn, const char *path, ant_conn_connect_cb cb, void *user_data);

int ant_conn_connect_tcp(
  ant_conn_t *conn, const char *hostname, int port,
  uint64_t attempt_timeout_ms, ant_conn_connect_cb cb, void *user_data
);

int ant_conn_connect_addresses(
  ant_conn_t *conn, const struct sockaddr_storage *addresses, uint32_t count,
  uint64_t attempt_timeout_ms, ant_conn_connect_cb cb, void *user_data
);

static inline uv_stream_t *ant_conn_stream(ant_conn_t *conn) {
  if (!conn) return NULL;
  switch (conn->kind) {
    case ANT_CONN_KIND_PIPE: return (uv_stream_t *)&conn->handle.pipe;
    case ANT_CONN_KIND_TCP:
    default: return (uv_stream_t *)&conn->handle.tcp;
  }
}
