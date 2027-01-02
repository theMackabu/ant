#pragma once

#include "types.h"
#include "string/flat.h"

static constexpr uint32_t ANT_STRING_WINDOW_SETS = 4;
static constexpr uint32_t ANT_STRING_WINDOW_WAYS = 2;
static constexpr uint32_t ANT_STRING_WINDOW_UNITS = 1024;

typedef struct {
  const ant_flat_string_t *string;
  uint16_t *units;
  uint32_t start;
  uint32_t count;
  size_t end_byte;
  uint32_t last;
  uint32_t grow;
} ant_string_window_t;

typedef struct {
  ant_string_window_t ways[ANT_STRING_WINDOW_WAYS];
} ant_string_window_set_t;

static inline uint32_t ant_string_window_set_of(const ant_flat_string_t *flat) {
  uintptr_t address = (uintptr_t)flat;
  return (uint32_t)((address >> 4) ^ (address >> 9)) & (ANT_STRING_WINDOW_SETS - 1);
}

uint32_t ant_string_window_read(ant_t *js, const ant_flat_string_t *flat, uint32_t index);
void ant_string_windows_clear(ant_t *js);
void ant_string_windows_destroy(ant_t *js);
