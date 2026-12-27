#pragma once

#include <stdbool.h>
#include "types.h"

__attribute__((cold, minsize)) 
ant_value_t tls_library(ant_t *js);
void tls_init_socket_proto(ant_t *js);
void cleanup_tls_module(ant_t *js);

bool tls_is_socket(ant_value_t value);
void tls_socket_set_raw_paused(ant_value_t value, bool paused);
