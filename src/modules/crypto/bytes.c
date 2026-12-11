#include <compat.h> // IWYU pragma: keep

#include <stddefer.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "ant.h"
#include "ascii.h"
#include "base64.h"
#include "errors.h"
#include "internal.h"
#include "utf8.h"

#include "gc/strings.h"
#include "modules/buffer.h"
#include "crypto_internal.h"

static constexpr size_t ALGORITHM_NAME_MAX = 64;

typedef enum {
  TEXT_UTF8,
  TEXT_HEX,
  TEXT_BASE64,
  TEXT_LATIN1,
} text_encoding_t;

ant_value_t crypto_make_buffer(ant_t *js, const uint8_t *data, size_t len) {
  ArrayBufferData *buffer = create_array_buffer_data(js, len);
  if (!buffer) return js_mkerr(js, "Failed to allocate Buffer");
  if (len > 0 && data) memcpy(buffer->data, data, len);
  return create_typed_array(js, TYPED_ARRAY_UINT8, buffer, 0, len, js->builtins.buffer_proto);
}

ant_value_t crypto_encode_bytes(ant_t *js, const uint8_t *data, size_t len, ant_value_t encoding) {
  size_t name_len = 0;
  const char *name = vtype(encoding) == kTypeString ? js_getstr(js, encoding, &name_len) : NULL;
  ant_value_t result = Ant_Value_Undefined;

  if (name && buffer_bytes_to_string(js, data, len, name, name_len, &result)) return result;
  return crypto_make_buffer(js, data, len);
}

static text_encoding_t parse_encoding(ant_t *js, ant_value_t encoding) {
  size_t len = 0;
  const char *str = vtype(encoding) == kTypeString ? js_getstr(js, encoding, &len) : NULL;
  if (!str) return TEXT_UTF8;

  if (len == 3 && strncasecmp(str, "hex", 3) == 0) return TEXT_HEX;
  if (len == 6 && strncasecmp(str, "base64", 6) == 0) return TEXT_BASE64;
  if (len == 9 && strncasecmp(str, "base64url", 9) == 0) return TEXT_BASE64;

  if (
    (len == 5 && strncasecmp(str, "ascii", 5) == 0) ||
    (len == 6 && strncasecmp(str, "latin1", 6) == 0) ||
    (len == 6 && strncasecmp(str, "binary", 6) == 0)
  ) return TEXT_LATIN1;

  return TEXT_UTF8;
}

static uint8_t *decode_hex(const char *str, size_t len, size_t *out_len) {
  if (len & 1u) return NULL;

  uint8_t *buf = malloc(len ? len / 2u : 1);
  defer free(buf);
  if (!buf) return NULL;

  for (size_t i = 0; i < len; i += 2u) {
    int hi = ant_ascii_hex_value((unsigned char)str[i]);
    int lo = ant_ascii_hex_value((unsigned char)str[i + 1u]);
    if (hi < 0 || lo < 0) return NULL;
    buf[i / 2u] = (uint8_t)((hi << 4u) | lo);
  }

  uint8_t *out = buf;
  buf = NULL;
  *out_len = len / 2u;

  return out;
}

static uint8_t *decode_latin1(ant_t *js, ant_value_t string, const char *str, size_t len, size_t *out_len) {
  size_t units = (size_t)str_utf16_len(js, string);
  uint8_t *buf = malloc(units ? units : 1);
  if (!buf) return NULL;

  for (size_t i = 0; i < units; i++) buf[i] = (uint8_t)utf16_code_unit_at(str, len, i);
  *out_len = units;

  return buf;
}

static uint8_t *copy_bytes(const char *str, size_t len) {
  uint8_t *buf = malloc(len ? len : 1);
  if (buf && len) memcpy(buf, str, len);
  return buf;
}

ant_value_t crypto_input_decode(ant_t *js, ant_value_t value, ant_value_t encoding, crypto_input_t *out) {
  ant_value_t string = js_tostring_val(js, value);
  if (is_err(string)) return string;

  size_t str_len = 0;
  const char *str = js_getstr(js, string, &str_len);
  if (!str) return js_mkerr(js, "Failed to convert hash input to string");

  switch (parse_encoding(js, encoding)) {
  case TEXT_HEX:
    out->owned = decode_hex(str, str_len, &out->len);
    if (!out->owned) return js_mkerr(js, "Invalid hex string");
    break;

  case TEXT_BASE64:
    out->owned = ant_base64_decode_loose(str, str_len, &out->len);
    if (!out->owned) return Ant_Error_CreateOutOfMemory(js);
    break;

  case TEXT_LATIN1:
    out->owned = decode_latin1(js, string, str, str_len, &out->len);
    if (!out->owned) return Ant_Error_CreateOutOfMemory(js);
    break;

  case TEXT_UTF8:
    out->len = str_len;
    if (vtype(value) == kTypeString) {
      out->bytes = (const uint8_t *)str;
      return Ant_Value_Undefined;
    }

    out->owned = copy_bytes(str, str_len);
    if (!out->owned) return Ant_Error_CreateOutOfMemory(js);
    break;
  }

  out->bytes = out->owned;
  return Ant_Value_Undefined;
}

bool crypto_input_moved(ant_t *js, ant_value_t value, const uint8_t *bytes, size_t len) {
  const uint8_t *current = NULL;
  size_t current_len = 0;

  if (!buffer_source_get_bytes(js, value, &current, &current_len)) return false;
  return current != bytes || current_len != len;
}

const EVP_MD *crypto_digest_by_name(const char *name, size_t len) {
  char copy[ALGORITHM_NAME_MAX];
  if (!name || len == 0 || len >= sizeof(copy)) return NULL;

  memcpy(copy, name, len);
  copy[len] = '\0';
  return EVP_get_digestbyname(copy);
}

const EVP_CIPHER *crypto_cipher_by_name(const char *name, size_t len) {
  char copy[ALGORITHM_NAME_MAX];
  if (!name || len >= sizeof(copy)) return NULL;

  memcpy(copy, name, len);
  copy[len] = '\0';
  return EVP_get_cipherbyname(copy);
}

const EVP_CIPHER *crypto_aes_gcm_cipher(size_t key_len) {
  switch (key_len) {
    case 16: return EVP_aes_128_gcm();
    case 24: return EVP_aes_192_gcm();
    case 32: return EVP_aes_256_gcm();
    default: return NULL;
  }
}
