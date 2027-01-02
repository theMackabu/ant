#pragma once

#include "types.h"
#include "string/flat.h"

bool utf8_validate_bytes(const char *str, size_t byte_len);
bool wtf8_validate_bytes(const char *str, size_t byte_len);
bool str_is_well_formed_slow(const char *str, size_t len);

size_t utf8_export_length_slow(const char *str, size_t str_len);
ant_value_t Ant_String_ToUSVString(ant_t *js, ant_value_t value);

size_t utf8_export_into(
  const char *str, size_t str_len, uint8_t *dst, 
  size_t dst_len, size_t *out_read_units
);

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

static inline bool str_flat_known_well_formed(const ant_flat_string_t *flat) {
  if (str_flat_ascii_state(flat) == STR_ASCII_YES) return true;
  return (flat->meta & STR_META_WELL_FORMED) || str_flat_utf_valid_state(flat) == STR_UTF_VALID;
}

static inline bool str_is_well_formed(const char *str, size_t len) {
  return str_flat_known_well_formed(str_flat_from_bytes(str)) || str_is_well_formed_slow(str, len);
}

static inline char *Ant_String_ToUTF8(ant_t *js, ant_value_t *value, size_t *len) {
  ant_flat_string_t *flat = ant_str_flat_ptr(*value);
  if (!flat || !str_flat_known_well_formed(flat))
    flat = ant_str_flat_ptr(*value = Ant_String_ToUSVString(js, *value));

  if (!flat) return NULL;
  if (len) *len = (size_t)flat->len;
  return flat->bytes;
}

static inline size_t utf8_export_length(const char *str, size_t str_len) {
  if (str_len == 0) return 0;
  
  uint8_t state = str_flat_utf_valid_state(str_flat_from_bytes(str));
  if (state == STR_UTF_VALID || state == STR_UTF_INVALID_SAME_LENGTH) return str_len;  
  if (state == STR_UTF_UNKNOWN && str_is_ascii(str)) return str_len;
  
  return utf8_export_length_slow(str, str_len);
}
