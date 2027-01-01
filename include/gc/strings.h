#pragma once

#include "pool.h"
#include "value.h"
#include "inspect.h"
#include <stdbool.h>
#include <string.h>

static constexpr uint8_t STR_SHORT_CONS_THRESHOLD = 64;
static constexpr uint8_t STR_SHORT_CONS_NON_ASCII_THRESHOLD = 32;

static constexpr size_t STR_BUILDER_TAIL_CAP = 256;
static constexpr size_t ANT_STRING_MAX_LENGTH = INT32_MAX;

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

typedef struct ant_builder_chunk {
  struct ant_builder_chunk *next;
  ant_value_t value;
} ant_builder_chunk_t;

struct ant_string_builder {
  ant_offset_t len;
  ant_value_t snapshot;
  ant_builder_chunk_t *head;
  ant_builder_chunk_t *chunk_tail;
  ant_value_t cached;
  uint16_t tail_len;
  uint8_t ascii_state;
  uint8_t in_remember_set;
  char tail[STR_BUILDER_TAIL_CAP];
};

typedef struct {
  const char *ptr;
  size_t len;
  bool needs_free;
} js_cstr_t;

typedef struct utf16_pos_slot utf16_pos_slot_t;

typedef struct {
  const char *str;
  size_t len;
  size_t byte;
  size_t units;
  utf16_pos_slot_t *slot;
  bool ascii;
  bool truncated_tail;
} utf16_pos_t;

typedef struct {
  size_t count;
  size_t bytes;
} js_intern_stats_t;

bool utf8_validate_bytes(const char *str, size_t byte_len);
bool wtf8_validate_bytes(const char *str, size_t byte_len);
size_t utf8_export_length_slow(const char *str, size_t str_len);
size_t wtf8_join_surrogate_pairs(char *bytes, size_t len);
int wtf8_compare_utf16_slow(const char *a, size_t na, const char *b, size_t nb);

void utf16_pos_init_slow(utf16_pos_t *pos, const char *str, size_t len);
void utf16_pos_save_slow(utf16_pos_t *pos);
size_t utf16_pos_seek_slow(utf16_pos_t *pos, size_t units);
size_t utf16_pos_units_slow(utf16_pos_t *pos, size_t byte);

static inline bool str_is_heap_rope(ant_value_t value) {
  return vtype(value) == kTypeString && ((vdata(value) & STR_HEAP_TAG_MASK) == STR_HEAP_TAG_ROPE);
}

static inline bool str_is_heap_builder(ant_value_t value) {
  return vtype(value) == kTypeString && ((vdata(value) & STR_HEAP_TAG_MASK) == STR_HEAP_TAG_BUILDER);
}

static inline ant_rope_heap_t *ant_str_rope_ptr(ant_value_t value) {
  return (ant_rope_heap_t *)vptr_masked(value, STR_HEAP_TAG_MASK);
}

static inline ant_string_builder_t *ant_str_builder_ptr(ant_value_t value) {
  return (ant_string_builder_t *)vptr_masked(value, STR_HEAP_TAG_MASK);
}

static inline ant_value_t ant_mkrope_value(ant_rope_heap_t *rope) {
  return mkref_tagged(kTypeString, rope, STR_HEAP_TAG_ROPE);
}

static inline ant_value_t ant_mkbuilder_value(ant_string_builder_t *builder) {
  return mkref_tagged(kTypeString, builder, STR_HEAP_TAG_BUILDER);
}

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

static inline uint8_t str_concat_ascii_state(uint8_t left, uint8_t right) {
  if (left == STR_ASCII_NO || right == STR_ASCII_NO) return STR_ASCII_NO;
  return (left == STR_ASCII_YES && right == STR_ASCII_YES) ? STR_ASCII_YES : STR_ASCII_UNKNOWN;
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

static inline uint8_t str_flat_ascii_state(const ant_flat_string_t *flat) {
  if (!flat) return STR_ASCII_UNKNOWN;
  return (uint8_t)((flat->meta & STR_META_ASCII_MASK) >> STR_META_ASCII_SHIFT);
}

static inline uint8_t str_flat_utf_valid_state(const ant_flat_string_t *flat) {
  if (!flat) return STR_UTF_UNKNOWN;
  return (uint8_t)((flat->meta & STR_META_VALID_MASK) >> STR_META_VALID_SHIFT);
}

static inline void str_flat_set_utf_valid_state(ant_flat_string_t *flat, uint8_t state) {
  if (!flat) return;
  flat->meta = (flat->meta & ~STR_META_VALID_MASK) | (
    ((uint64_t)state << STR_META_VALID_SHIFT) & STR_META_VALID_MASK);
}

static inline ant_offset_t str_flat_cached_utf16_len(const ant_flat_string_t *flat) {
  return flat ? (ant_offset_t)(flat->meta & STR_META_UTF16_MASK) : STR_UTF16_LEN_UNKNOWN;
}

static inline void str_flat_set_ascii_state(ant_flat_string_t *flat, uint8_t state) {
  if (!flat) return;
  flat->meta = (flat->meta & ~STR_META_ASCII_MASK) | 
    (((uint64_t)state << STR_META_ASCII_SHIFT) & STR_META_ASCII_MASK);
}

static inline void str_flat_init_meta(ant_flat_string_t *flat, uint8_t ascii_state) {
  if (!flat) return;
  flat->meta = ((uint64_t)ascii_state << STR_META_ASCII_SHIFT) | STR_UTF16_LEN_UNKNOWN;
}

static inline void str_flat_finish(ant_flat_string_t *flat, uint8_t ascii_state) {
  if (ascii_state != STR_ASCII_YES) {
    flat->len = (ant_offset_t)wtf8_join_surrogate_pairs(flat->bytes, (size_t)flat->len);
    flat->bytes[flat->len] = '\0';
  }
  str_flat_init_meta(flat, ascii_state);
}

static inline void str_copy_small(char *dst, const char *src, size_t n) {
  if (n > 32) { 
    memcpy(dst, src, n);
    return;
  }
  
  if (n >= 16) {
    uint64_t head[2], tail[2];
    memcpy(head, src, 16); memcpy(tail, src + n - 16, 16);
    memcpy(dst, head, 16); memcpy(dst + n - 16, tail, 16);
    return;
  }
  
  if (n >= 8) {
    uint64_t head, tail;
    memcpy(&head, src, 8); memcpy(&tail, src + n - 8, 8);
    memcpy(dst, &head, 8); memcpy(dst + n - 8, &tail, 8);
    return;
  }
  
  if (n >= 4) {
    uint32_t head, tail;
    memcpy(&head, src, 4); memcpy(&tail, src + n - 4, 4);
    memcpy(dst, &head, 4); memcpy(dst + n - 4, &tail, 4);
    return;
  }
  
  if (n >= 2) {
    uint16_t head, tail;
    memcpy(&head, src, 2); memcpy(&tail, src + n - 2, 2);
    memcpy(dst, &head, 2); memcpy(dst + n - 2, &tail, 2);
    return;
  }
  
  if (n) dst[0] = src[0];
}

static inline bool wtf8_seam_joins_pair(const char *a, size_t na, const char *b, size_t nb) {
  if (na < 3 || nb < 3) return false;
  const unsigned char *tail = (const unsigned char *)a + na - 3, *head = (const unsigned char *)b;
  return tail[0] == 0xED && (tail[1] & 0xF0) == 0xA0 && head[0] == 0xED && (head[1] & 0xF0) == 0xB0;
}

static inline void str_flat_fill_concat(
  ant_flat_string_t *out,
  const char *a, size_t na, uint8_t a_ascii,
  const char *b, size_t nb, uint8_t b_ascii
) {
  str_copy_small(out->bytes, a, na);
  str_copy_small(out->bytes + na, b, nb);
  
  out->bytes[na + nb] = '\0';
  uint8_t ascii = str_concat_ascii_state(a_ascii, b_ascii);
  
  if (ascii == STR_ASCII_UNKNOWN) ascii = str_detect_ascii_bytes(out->bytes, na + nb);
  if (ascii != STR_ASCII_YES && wtf8_seam_joins_pair(a, na, b, nb)) str_flat_finish(out, ascii);
  
  else str_flat_init_meta(out, ascii);
}

static inline void str_flat_set_utf16_len(ant_flat_string_t *flat, ant_offset_t len) {
  if (!flat) return;
  flat->meta = (flat->meta & STR_META_STATE_MASK) | (len & STR_META_UTF16_MASK);
}

static inline void str_set_ascii_state(const char *str, uint8_t state) {
  str_flat_set_ascii_state(str_flat_from_bytes(str), state);
}

static inline bool str_flat_is_permanent(const ant_flat_string_t *flat) {
  return (flat->meta & STR_META_PERMANENT) != 0;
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

static inline bool str_concat_stays_flat(size_t total, const char *left, const char *right) {
  if (total < STR_SHORT_CONS_NON_ASCII_THRESHOLD) return true;
  return total < STR_SHORT_CONS_THRESHOLD && (!left || str_is_ascii(left)) && (!right || str_is_ascii(right));
}

static inline void utf16_pos_init(utf16_pos_t *pos, const char *str, size_t len) {
  if (!str_is_ascii(str)) {
    utf16_pos_init_slow(pos, str, len);
    return;
  }
  *pos = (utf16_pos_t){ .str = str, .len = len, .ascii = true };
}

static inline size_t utf16_pos_seek(utf16_pos_t *pos, size_t units) {
  if (!pos->ascii) return utf16_pos_seek_slow(pos, units);
  pos->byte = units < pos->len ? units : pos->len;
  pos->units = pos->byte;
  return pos->byte;
}

static inline size_t utf16_pos_units(utf16_pos_t *pos, size_t byte) {
  return pos->ascii ? byte : utf16_pos_units_slow(pos, byte);
}

static inline void utf16_pos_save(utf16_pos_t *pos) {
  if (!pos->ascii && pos->str) utf16_pos_save_slow(pos);
}

static inline int str_compare_utf16(const char *a, size_t na, const char *b, size_t nb) {
  size_t n = na < nb ? na : nb, i = 0;
  
  for (; i + sizeof(uint64_t) <= n; i += sizeof(uint64_t)) {
    uint64_t x, y;
    
    memcpy(&x, a + i, sizeof(x));
    memcpy(&y, b + i, sizeof(y));
    
    if (x != y) {
      #if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
      i += (size_t)__builtin_ctzll(x ^ y) >> 3;
      #endif
      break;
    }
  }
  
  while (i < n && a[i] == b[i]) i++;
  if (i == n) return (na > nb) - (na < nb);

  unsigned char x = (unsigned char)a[i], y = (unsigned char)b[i];
  if (x < 0xED || y < 0xED || (x >= 0xF0) == (y >= 0xF0)) return x < y ? -1 : 1;
  return wtf8_compare_utf16_slow(a + i, na - i, b + i, nb - i);
}

static inline bool str_is_valid_utf8(const char *str) {
  if (str_is_ascii(str)) return true;

  ant_flat_string_t *flat = str_flat_from_bytes(str);
  uint8_t state = str_flat_utf_valid_state(flat);
  
  if (state == STR_UTF_UNKNOWN) {
    state = utf8_validate_bytes(flat->bytes, (size_t)flat->len) 
      ? STR_UTF_VALID : STR_UTF_INVALID;
    str_flat_set_utf_valid_state(flat, state);
  }
  
  return state == STR_UTF_VALID;
}

static inline bool str_is_valid_wtf8(const char *str) {
  if (str_is_valid_utf8(str)) return true;

  ant_flat_string_t *flat = str_flat_from_bytes(str);
  if (!(flat->meta & STR_META_WTF8_CHECKED)) flat->meta |= STR_META_WTF8_CHECKED | (
    wtf8_validate_bytes(flat->bytes, (size_t)flat->len) ? STR_META_WTF8_VALID : 0);

  return (flat->meta & STR_META_WTF8_VALID) != 0;
}

bool wtf8_has_lone_surrogate(const char *str, size_t byte_len);
bool wtf8_has_surrogate(const char *str, size_t byte_len);

static inline bool str_is_well_formed(const char *str, size_t len) {
  if (str_is_ascii(str)) return true;

  ant_flat_string_t *flat = str_flat_from_bytes(str);
  if (flat->meta & STR_META_WELL_FORMED) return true;
  if (flat->meta & STR_META_LONE_SURROGATE) return false;
  if (str_is_valid_utf8(str)) return true;

  if (!wtf8_has_surrogate(str, len)) {
    flat->meta |= STR_META_WELL_FORMED;
    return true;
  }

  if (!wtf8_has_lone_surrogate(str, len)) return true;
  flat->meta |= STR_META_LONE_SURROGATE;
  
  return false;
}

static inline size_t utf8_export_length(const char *str, size_t str_len) {
  if (str_len == 0) return 0;
  
  uint8_t state = str_flat_utf_valid_state(str_flat_from_bytes(str));
  if (state == STR_UTF_VALID || state == STR_UTF_INVALID_SAME_LENGTH) return str_len;  
  if (state == STR_UTF_UNKNOWN && str_is_ascii(str)) return str_len;
  
  return utf8_export_length_slow(str, str_len);
}

const char *intern_string(ant_t *js, const char *str, size_t len);
const char *intern_find(ant_t *js, const char *str, size_t len);
size_t intern_length(const char *interned);

js_cstr_t js_to_cstr(ant_t *js, ant_value_t value, char *stack_buf, size_t stack_size);
js_cstr_t js_inspect_cstr(ant_t *js, ant_value_t value, char *stack_buf, size_t stack_size);
js_cstr_t js_inspect_cstr_opts(ant_t *js, ant_value_t value, char *stack_buf, size_t stack_size, const ant_inspect_options_t *options);

ant_offset_t rope_len(ant_value_t value);
ant_offset_t vstr(ant_t *js, ant_value_t value, ant_offset_t *len);
ant_offset_t vstrlen(ant_t *js, ant_value_t value);
ant_offset_t str_len_fast(ant_t *js, ant_value_t str);
ant_offset_t str_utf16_len(ant_t *js, ant_value_t str);
ant_offset_t assert_flat_string_len(ant_value_t value, const char **out_ptr);

ant_value_t rope_flatten(ant_t *js, ant_value_t rope);
ant_value_t js_empty_string(ant_t *js);
ant_value_t js_mkstr_int32(ant_t *js, int32_t value);
ant_value_t str_materialize(ant_t *js, ant_value_t value);
ant_value_t js_mkstr_byte_range(ant_t *js, const char *parent, size_t start, size_t len);
ant_value_t js_mkstr_ascii(ant_t *js, const void *ptr, size_t len);
ant_value_t js_mkrope(ant_t *js, ant_value_t left, ant_value_t right, ant_offset_t total_len, uint16_t depth);

size_t utf8_export_into(
  const char *str, size_t str_len, uint8_t *dst, 
  size_t dst_len, size_t *out_read_units
);

uint64_t gc_strings_sweep_epoch(void);
js_intern_stats_t js_intern_stats(ant_t *js);

ant_string_builder_t *assert_builder_ptr(ant_value_t value);
ant_offset_t builder_len(ant_value_t value);
ant_rope_heap_t *assert_rope_ptr(ant_value_t value);

void gc_strings_begin(ant_t *js);
void gc_strings_sweep(ant_t *js);
void gc_strings_epoch_bump(void);
void gc_strings_mark(ant_t *js, const void *ptr);
void gc_strings_mark_shared(ant_t *js, const void *ptr);
void gc_strings_destroy(ant_t *js);

void intern_table_free(ant_t *js);
uint16_t rope_depth(ant_value_t value);
ant_value_t rope_cached_flat(ant_value_t value);

ant_value_t builder_flatten(ant_t *js, ant_value_t builder);
ant_value_t intern_value(ant_t *js, const char *interned);
ant_value_t mkstr_with_ascii(ant_t *js, const void *ptr, size_t len, bool known_ascii);
