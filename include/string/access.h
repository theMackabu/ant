#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "types.h"
#include "inspect.h"

static constexpr size_t ANT_STRING_MAX_LENGTH = INT32_MAX;

typedef struct {
  const char *ptr;
  size_t len;
  bool needs_free;
} js_cstr_t;

ant_offset_t vstr(ant_t *js, ant_value_t value, ant_offset_t *len);
ant_offset_t vstrlen(ant_t *js, ant_value_t value);
ant_offset_t str_len_fast(ant_t *js, ant_value_t str);
ant_offset_t assert_flat_string_len(ant_value_t value, const char **out_ptr);

ant_value_t str_materialize(ant_t *js, ant_value_t value);
ant_value_t js_empty_string(ant_t *js);
ant_value_t js_mkstr_int32(ant_t *js, int32_t value);
ant_value_t js_mkstr_ascii(ant_t *js, const void *ptr, size_t len);
ant_value_t mkstr_with_ascii(ant_t *js, const void *ptr, size_t len, bool known_ascii);
ant_value_t js_mkstr_byte_range(ant_t *js, const char *parent, size_t start, size_t len);

js_cstr_t js_to_cstr(ant_t *js, ant_value_t value, char *stack_buf, size_t stack_size);
js_cstr_t js_inspect_cstr(ant_t *js, ant_value_t value, char *stack_buf, size_t stack_size);
js_cstr_t js_inspect_cstr_opts(ant_t *js, ant_value_t value, char *stack_buf, size_t stack_size, const ant_inspect_options_t *options);
