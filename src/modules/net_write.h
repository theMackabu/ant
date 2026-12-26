#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "types.h"
#include "gc/modules.h"

typedef struct net_write_callback_s net_write_callback_t;

typedef struct {
  const uint8_t *bytes;
  size_t len;
  uint8_t *owned;

  ant_value_t callback;
  bool has_chunk;
  bool ending;
} net_write_args_t;

typedef struct {
  net_write_callback_t *head;
  net_write_callback_t *tail;

  uint64_t submitted;
  uint64_t completed;
  bool started;
  bool finished;
} net_write_queue_t;

bool net_try_empty_write(ant_t *js, const net_write_queue_t *queue, ant_value_t chunk, ant_value_t callback);
ant_value_t net_parse_write_args(ant_native_params_t, bool ending, net_write_args_t *out);
char *net_take_write_bytes(net_write_args_t *write, size_t offset);

bool net_defer_write(ant_t *js, net_write_queue_t *queue, const net_write_args_t *write, bool connecting);
void net_flush_writes(ant_t *js, net_write_queue_t *queue);
void net_finish_writes(ant_t *js, net_write_queue_t *queue, ant_value_t error);
void net_cancel_writes(ant_t *js, net_write_queue_t *queue, bool connecting, ant_value_t cause);
void net_mark_writes(ant_t *js, net_write_queue_t *queue, gc_mark_fn mark);

void net_fail_write(
  ant_t *js, ant_value_t self, net_write_queue_t *queue,
  ant_value_t callback, ant_value_t error
);

ant_value_t net_reject_write(
  ant_t *js, ant_value_t self, net_write_queue_t *queue,
  const net_write_args_t *write, bool closed, bool connecting
);
