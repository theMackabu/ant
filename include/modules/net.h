#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "types.h"

__attribute__((cold, minsize)) 
ant_value_t net_library(ant_t *js);
void cleanup_net_module(ant_t *js);

static constexpr size_t NET_SERVER_KEY_MAX = 32;

typedef enum {
  NET_HANDLE_NONE = 0,
  NET_HANDLE_SOCKET,
  NET_HANDLE_SERVER,
} net_handle_kind_t;

int net_socket_fileno(ant_value_t value);
net_handle_kind_t net_handle_kind(ant_value_t value);
ant_value_t net_socket_share_server(ant_value_t value, char out[NET_SERVER_KEY_MAX]);

void net_socket_handoff(ant_value_t value, bool keep_open);
void net_server_remote_closed(ant_value_t value);
void net_server_close_inactive(ant_t *js, ant_value_t server, ant_value_t callback, bool closing);
void net_server_emit_close(ant_t *js, ant_value_t server);

ant_value_t net_socket_from_fd(ant_t *js, int fd);
ant_value_t net_server_from_fd(ant_t *js, int fd);
ant_value_t net_syscall_error(ant_t *js, int status, const char *syscall, const char *address, int port);

typedef struct net_listen_args_s {
  const char *host;
  const char *path;
  
  int port;
  int fd;
  bool dup_fd;
  bool ipv6_only;
  int backlog;
  
  ant_value_t callback;
  ant_value_t handle;
  ant_value_t error;
} net_listen_args_t;

typedef struct net_write_args_s {
  const uint8_t *bytes;
  size_t len;
  ant_value_t encoded_buf;
  ant_value_t callback;
  ant_value_t error;
} net_write_args_t;

bool net_parse_write_args(ant_native_params_t, net_write_args_t *out);
void net_update_timeout_listener(ant_t *js, ant_value_t socket_obj, uint64_t timeout, ant_value_t callback);
void net_emit_timeout(ant_t *js, ant_value_t socket_obj);
bool net_value_is_port(ant_t *js, ant_value_t value);
bool net_parse_listen_args(ant_native_params_t, net_listen_args_t *out);
bool net_parse_port(ant_t *js, ant_value_t value, const char *range_name, int *out_port, ant_value_t *out_error);
