#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "types.h"
#include "modules/url.h"

typedef struct {
  ant_value_t (*open_stream)(ant_t *js, void *ctx);
  void (*consume)(ant_t *js, void *ctx, ant_value_t promise, int mode);
} request_body_source_t;

typedef struct {
  char *method;
  url_state_t url;
  char *referrer;
  char *referrer_policy;
  char *mode;
  char *credentials;
  char *cache;
  char *redirect;
  char *integrity;
  
  uint8_t *body_data;
  size_t body_size;
  char *body_type;
  
  const request_body_source_t *body_source;
  void *body_source_ctx;
  
  bool keepalive;
  bool reload_navigation;
  bool history_navigation;
  bool body_is_stream;
  bool has_body;
  bool body_used;
  bool shared_defaults;
} request_data_t;

typedef struct {
  const char *method;
  const char *target;
  const char *host;
  const char *server_hostname;
  const char *content_type;
  
  ant_value_t headers;
  uint8_t *body;
  size_t body_len;
  
  const request_body_source_t *body_source;
  void *body_source_ctx;
  
  int server_port;
  bool absolute_target;
  bool canonical_host;
} request_server_init_t;

__attribute__((cold, minsize))
void init_request_module(ant_t *js);
void request_fail_server_body(ant_value_t request_obj);

request_data_t *request_get_data(ant_value_t obj);
ant_value_t request_get_headers(ant_value_t obj);
ant_value_t request_get_signal(ant_t *js, ant_value_t obj);

ant_value_t request_create_server(ant_t *js, const request_server_init_t *init);
ant_value_t request_create_from_input_init(ant_t *js, ant_value_t input, ant_value_t init);

void request_complete_server_body(
  ant_t *js, ant_value_t request_obj, uint8_t *data, 
  size_t len, ant_value_t waiter, int mode
);
