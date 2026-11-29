#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "types.h"

typedef struct {
  bool (*text)(void *ctx, const char *s, size_t len);
  bool (*value)(void *ctx, ant_value_t value, char spec);
} ant_format_sink_t;

int ant_format_walk(
  ant_native_params_t, int fmt_index,
  const ant_format_sink_t *sink, void *ctx
);

__attribute__((cold, minsize)) ant_value_t util_library(ant_t *js);
__attribute__((cold, minsize)) ant_value_t util_types_library(ant_t *js);
