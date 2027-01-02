#pragma once

#include "types.h"
#include "string/flat.h"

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

ant_offset_t str_utf16_len(ant_t *js, ant_value_t str);

size_t utf16_pos_seek_slow(utf16_pos_t *pos, size_t units);
size_t utf16_pos_units_slow(utf16_pos_t *pos, size_t byte);

int wtf8_compare_utf16_slow(const char *a, size_t na, const char *b, size_t nb);
void utf16_pos_init_slow(utf16_pos_t *pos, const char *str, size_t len);
void utf16_pos_save_slow(utf16_pos_t *pos);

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
