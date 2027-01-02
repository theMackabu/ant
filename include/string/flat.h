#pragma once

#include <stdbool.h>
#include <string.h>

#include "pool.h"
#include "value.h"

enum: uint64_t {
  STR_HEAP_TAG_MASK    = 0x3,
  STR_HEAP_TAG_FLAT    = 0x0,
  STR_HEAP_TAG_ROPE    = 0x1,
  STR_HEAP_TAG_BUILDER = 0x2,
};

enum {
  STR_ASCII_UNKNOWN = 0,
  STR_ASCII_YES     = 1,
  STR_ASCII_NO      = 2,
};

enum {
  STR_UTF_UNKNOWN             = 0,
  STR_UTF_VALID               = 1,
  STR_UTF_INVALID             = 2,
  STR_UTF_INVALID_SAME_LENGTH = 3,
};

static constexpr uint64_t STR_META_ASCII_SHIFT = 56;
static constexpr uint64_t STR_META_VALID_SHIFT = 58;
static constexpr uint64_t STR_META_FIELD_MASK  = 0x3;

static constexpr uint64_t STR_META_PERMANENT        = UINT64_C(1) << 60;
static constexpr uint64_t STR_META_WELL_FORMED      = UINT64_C(1) << 61;
static constexpr uint64_t STR_META_WTF8_CHECKED     = UINT64_C(1) << 62;
static constexpr uint64_t STR_META_WTF8_VALID       = UINT64_C(1) << 63;
static constexpr uint64_t STR_META_LONE_SURROGATE   = UINT64_C(1) << 55;
static constexpr uint64_t STR_META_SUPPLEMENTARY    = UINT64_C(1) << 54;
static constexpr uint64_t STR_META_NO_SUPPLEMENTARY = UINT64_C(1) << 53;
static constexpr uint64_t STR_META_CODE_UNIT_VIEW   = UINT64_C(1) << 52;

static constexpr uint64_t STR_META_UTF16_MASK   = STR_META_CODE_UNIT_VIEW - 1;
static constexpr uint64_t STR_META_ASCII_MASK   = STR_META_FIELD_MASK << STR_META_ASCII_SHIFT;
static constexpr uint64_t STR_META_VALID_MASK   = STR_META_FIELD_MASK << STR_META_VALID_SHIFT;
static constexpr uint64_t STR_META_STATE_MASK   = ~STR_META_UTF16_MASK;
static constexpr uint64_t STR_UTF16_LEN_UNKNOWN = STR_META_UTF16_MASK;

typedef struct {
  ant_offset_t len;
  uint64_t meta;
  char bytes[];
} ant_flat_string_t;

static_assert(
  sizeof(ant_flat_string_t) == 16,
  "flat string header must remain 16 bytes"
);

static_assert(
  offsetof(ant_flat_string_t, bytes) == sizeof(ant_flat_string_t),
  "flat string bytes must follow packed metadata"
);

static_assert(
  offsetof(ant_large_string_alloc_t, meta) - offsetof(ant_large_string_alloc_t, len) ==
    offsetof(ant_flat_string_t, meta),
  "large and pooled string metadata layouts must match"
);

static_assert(
  offsetof(ant_large_string_alloc_t, bytes) - offsetof(ant_large_string_alloc_t, len) ==
    offsetof(ant_flat_string_t, bytes),
  "large and pooled string byte layouts must match"
);

static inline ant_flat_string_t *str_flat_from_bytes(const char *str) {
  return (ant_flat_string_t *)((char *)str - offsetof(ant_flat_string_t, bytes));
}

static inline ant_flat_string_t *ant_str_flat_ptr(ant_value_t value) {
  if (vtype(value) != kTypeString) return NULL;
  if ((vdata(value) & STR_HEAP_TAG_MASK) != STR_HEAP_TAG_FLAT) return NULL;
  return (ant_flat_string_t *)vptr(value);
}

static inline ant_flat_string_t *large_string_flat_ptr(ant_large_string_alloc_t *alloc) {
  return alloc ? (ant_flat_string_t *)&alloc->len : NULL;
}

static inline bool str_flat_is_permanent(const ant_flat_string_t *flat) {
  return (flat->meta & STR_META_PERMANENT) != 0;
}

static inline uint8_t str_flat_ascii_state(const ant_flat_string_t *flat) {
  if (!flat) return STR_ASCII_UNKNOWN;
  return (uint8_t)((flat->meta & STR_META_ASCII_MASK) >> STR_META_ASCII_SHIFT);
}

static inline uint8_t str_flat_utf_valid_state(const ant_flat_string_t *flat) {
  if (!flat) return STR_UTF_UNKNOWN;
  return (uint8_t)((flat->meta & STR_META_VALID_MASK) >> STR_META_VALID_SHIFT);
}

static inline ant_offset_t str_flat_cached_utf16_len(const ant_flat_string_t *flat) {
  return flat ? (ant_offset_t)(flat->meta & STR_META_UTF16_MASK) : STR_UTF16_LEN_UNKNOWN;
}

static inline void str_flat_init_meta(ant_flat_string_t *flat, uint8_t ascii_state) {
  if (!flat) return;
  flat->meta = ((uint64_t)ascii_state << STR_META_ASCII_SHIFT) | STR_UTF16_LEN_UNKNOWN;
}

static inline void str_flat_set_ascii_state(ant_flat_string_t *flat, uint8_t state) {
  if (!flat) return;
  flat->meta = (flat->meta & ~STR_META_ASCII_MASK) | 
    (((uint64_t)state << STR_META_ASCII_SHIFT) & STR_META_ASCII_MASK);
}

static inline void str_flat_set_utf_valid_state(ant_flat_string_t *flat, uint8_t state) {
  if (!flat) return;
  flat->meta = (flat->meta & ~STR_META_VALID_MASK) | (
    ((uint64_t)state << STR_META_VALID_SHIFT) & STR_META_VALID_MASK);
}

static inline void str_flat_set_utf16_len(ant_flat_string_t *flat, ant_offset_t len) {
  if (!flat) return;
  flat->meta = (flat->meta & STR_META_STATE_MASK) | (len & STR_META_UTF16_MASK);
}

static inline void str_set_ascii_state(const char *str, uint8_t state) {
  str_flat_set_ascii_state(str_flat_from_bytes(str), state);
}

static inline uint8_t str_detect_ascii_bytes(const char *str, size_t len) {
  const unsigned char *s = (const unsigned char *)str;
  
  while (len >= 4 * sizeof(uint64_t)) {
    uint64_t words[4];
    memcpy(words, s, sizeof(words));
    if ((words[0] | words[1] | words[2] | words[3]) & UINT64_C(0x8080808080808080))
      return STR_ASCII_NO;
    s += sizeof(words);
    len -= sizeof(words);
  }
  
  while (len >= sizeof(uint64_t)) {
    uint64_t word;
    memcpy(&word, s, sizeof(word));
    if (word & UINT64_C(0x8080808080808080)) return STR_ASCII_NO;
    s += sizeof(word);
    len -= sizeof(word);
  }
  
  for (size_t i = 0; i < len; i++) if (s[i] >= 0x80) return STR_ASCII_NO;
  return STR_ASCII_YES;
}

static inline bool str_is_ascii(const char *str) {
  ant_flat_string_t *flat = str_flat_from_bytes(str);
  uint8_t state = str_flat_ascii_state(flat);
  
  if (state == STR_ASCII_UNKNOWN) {
    state = str_detect_ascii_bytes(flat->bytes, (size_t)flat->len);
    str_flat_set_ascii_state(flat, state);
  }
  
  return state == STR_ASCII_YES;
}
