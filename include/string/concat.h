#pragma once

#include "string/flat.h"

static constexpr uint8_t STR_SHORT_CONS_THRESHOLD = 64;
static constexpr uint8_t STR_SHORT_CONS_NON_ASCII_THRESHOLD = 32;

size_t wtf8_join_surrogate_pairs(char *bytes, size_t len);

static inline bool str_concat_stays_flat(size_t total, const char *left, const char *right) {
  if (total < STR_SHORT_CONS_NON_ASCII_THRESHOLD) return true;
  return total < STR_SHORT_CONS_THRESHOLD && (!left || str_is_ascii(left)) && (!right || str_is_ascii(right));
}

static inline uint8_t str_concat_ascii_state(uint8_t left, uint8_t right) {
  if (left == STR_ASCII_NO || right == STR_ASCII_NO) return STR_ASCII_NO;
  return (left == STR_ASCII_YES && right == STR_ASCII_YES) ? STR_ASCII_YES : STR_ASCII_UNKNOWN;
}

static inline bool wtf8_seam_joins_pair(const char *a, size_t na, const char *b, size_t nb) {
  if (na < 3 || nb < 3) return false;
  const unsigned char *tail = (const unsigned char *)a + na - 3, *head = (const unsigned char *)b;
  return tail[0] == 0xED && (tail[1] & 0xF0) == 0xA0 && head[0] == 0xED && (head[1] & 0xF0) == 0xB0;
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

static inline void str_flat_finish(ant_flat_string_t *flat, uint8_t ascii_state) {
  if (ascii_state != STR_ASCII_YES) {
    flat->len = (ant_offset_t)wtf8_join_surrogate_pairs(flat->bytes, (size_t)flat->len);
    flat->bytes[flat->len] = '\0';
  }
  str_flat_init_meta(flat, ascii_state);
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
