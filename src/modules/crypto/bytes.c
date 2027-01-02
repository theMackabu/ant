#include <compat.h> // IWYU pragma: keep

#include <stdlib.h>
#include <string.h>

#include "ant.h"
#include "errors.h"
#include "internal.h"

#include "modules/buffer.h"
#include "crypto_internal.h"

static constexpr size_t ALGORITHM_NAME_MAX = 64;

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

ant_value_t crypto_input_decode(ant_t *js, ant_value_t value, ant_value_t encoding, crypto_input_t *out) {
  ant_value_t string = vtype(value) == kTypeString ? value : js_tostring_val(js, value);
  if (is_err(string)) return string;

  ant_value_t result = Ant_Buffer_EncodeStringLoose(js, string, encoding, &out->bytes, &out->len, &out->owned);
  if (is_err(result) || out->owned || string == value) return result;

  out->owned = malloc(out->len ? out->len : 1);
  if (!out->owned) return Ant_Error_CreateOutOfMemory(js);
  
  memcpy(out->owned, out->bytes, out->len);
  out->bytes = out->owned;
  
  return result;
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
