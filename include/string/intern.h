#pragma once

#include <stddef.h>
#include "types.h"

typedef struct {
  size_t count;
  size_t bytes;
} js_intern_stats_t;

const char *intern_string(ant_t *js, const char *str, size_t len);
const char *intern_find(ant_t *js, const char *str, size_t len);
size_t intern_length(const char *interned);

ant_value_t intern_value(ant_t *js, const char *interned);
js_intern_stats_t js_intern_stats(ant_t *js);
void intern_table_free(ant_t *js);
