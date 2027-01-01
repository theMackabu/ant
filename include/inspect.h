#pragma once

#include "types.h"
#include "value.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
  ANT_INSPECT_SHOW_HIDDEN  = 1 << 0,
  ANT_INSPECT_EXPAND       = 1 << 1,
  ANT_INSPECT_SORTED       = 1 << 2,
  ANT_INSPECT_SHOW_PROXY   = 1 << 3,
  ANT_INSPECT_INLINE       = 1 << 4,
  ANT_INSPECT_COLORS       = 1 << 5,
  ANT_INSPECT_SEPARATORS   = 1 << 6,
  ANT_INSPECT_GETTERS      = 1 << 7,
  ANT_INSPECT_GETTER_PAIRS = 1 << 8,
  ANT_INSPECT_NO_CUSTOM    = 1 << 9,
  ANT_INSPECT_THROWS       = 1 << 10,
  ANT_INSPECT_STYLIZE      = 1 << 11,
} ant_inspect_flags_t;

typedef enum: uint8_t {
  INSPECT_STYLE_SPECIAL,
  INSPECT_STYLE_NUMBER,
  INSPECT_STYLE_BIGINT,
  INSPECT_STYLE_BOOLEAN,
  INSPECT_STYLE_UNDEFINED,
  INSPECT_STYLE_NULL,
  INSPECT_STYLE_STRING,
  INSPECT_STYLE_SYMBOL,
  INSPECT_STYLE_DATE,
  INSPECT_STYLE_REGEXP,
  INSPECT_STYLE_MODULE,
  INSPECT_STYLE_COUNT
} ant_inspect_style_t;

typedef struct {
  uint8_t open;
  uint8_t close;
} ant_inspect_color_t;

static constexpr uint8_t ANT_INSPECT_MAX_DEPTH    = 2;
static constexpr uint32_t ANT_INSPECT_MAX_ENTRIES = 100;
static constexpr uint32_t ANT_INSPECT_MAX_STRING  = 10000;
static constexpr uint32_t ANT_INSPECT_UNLIMITED   = UINT32_MAX;

typedef struct {
  ant_value_t source;
  uint32_t max_entries;
  uint32_t max_string;
  uint16_t flags;
  uint8_t max_depth;
  ant_inspect_color_t palette[INSPECT_STYLE_MODULE];
} ant_inspect_options_t;

static constexpr ant_inspect_options_t ANT_INSPECT_DEFAULTS = {
  .source = Ant_Value_Undefined,
  .max_entries = ANT_INSPECT_MAX_ENTRIES,
  .max_string = ANT_INSPECT_MAX_STRING,
  .max_depth = ANT_INSPECT_MAX_DEPTH,
};

ant_inspect_options_t ant_inspect_options(ant_t *js, ant_value_t options);
ant_inspect_options_t ant_inspect_options_detailed(const ant_inspect_options_t *options);

ant_value_t ant_inspect_function(ant_t *js);
ant_value_t ant_inspect_user_options(ant_t *js, const ant_inspect_options_t *options);
const ant_inspect_color_t *ant_inspect_find_color(const char *name);
