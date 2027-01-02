#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <openssl/evp.h>

#include "types.h"
#include "value.h"
#include "native_tag.h"
#include "ant/values.h"
#include "modules/buffer.h"
#include "string/encoding.h"

static constexpr uint32_t CRYPTO_KEY_NATIVE_TAG = Ant_NativeTag("CKEY");
static constexpr unsigned CRYPTO_KEY_USAGE_COUNT = 8;

typedef enum {
  CRYPTO_PROTO_HASH,
  CRYPTO_PROTO_HMAC,
  CRYPTO_PROTO_CIPHER,
  CRYPTO_PROTO_KEY,
  CRYPTO_PROTO_COUNT,
} crypto_proto_t;

typedef enum {
  CRYPTO_KEY_HMAC = 1,
  CRYPTO_KEY_AES_GCM,
  CRYPTO_KEY_PBKDF2,
} crypto_key_kind_t;

typedef enum {
  CRYPTO_KEY_USAGE_ENCRYPT     = 1u << 0,
  CRYPTO_KEY_USAGE_DECRYPT     = 1u << 1,
  CRYPTO_KEY_USAGE_SIGN        = 1u << 2,
  CRYPTO_KEY_USAGE_VERIFY      = 1u << 3,
  CRYPTO_KEY_USAGE_DERIVE_KEY  = 1u << 4,
  CRYPTO_KEY_USAGE_DERIVE_BITS = 1u << 5,
  CRYPTO_KEY_USAGE_WRAP_KEY    = 1u << 6,
  CRYPTO_KEY_USAGE_UNWRAP_KEY  = 1u << 7,
} crypto_key_usage_t;

typedef struct {
  crypto_key_kind_t kind;
  const EVP_MD *md;
  uint8_t *key;
  size_t key_len;
  uint8_t usages;
  bool extractable;
} crypto_key_t;

typedef struct {
  crypto_proto_t proto;
  const char *tag;
  const ant_cfunc_meta_t *methods;
  size_t count;
} crypto_class_t;

typedef struct {
  uint8_t *owned;
  const uint8_t *bytes;
  size_t len;
} crypto_input_t;

extern const char *const crypto_key_usage_names[CRYPTO_KEY_USAGE_COUNT];

ant_value_t crypto_random_error(ant_t *js);
ant_value_t crypto_dom_error(ant_t *js, const char *message, const char *name);
ant_value_t crypto_instance(ant_t *js, const crypto_class_t *cls);

ant_value_t crypto_make_buffer(ant_t *js, const uint8_t *data, size_t len);
ant_value_t crypto_encode_bytes(ant_t *js, const uint8_t *data, size_t len, ant_value_t encoding);
bool crypto_input_moved(ant_t *js, ant_value_t value, const uint8_t *bytes, size_t len);

ant_value_t crypto_input_decode(ant_t *js, ant_value_t value, ant_value_t encoding, crypto_input_t *out);

const EVP_MD *crypto_digest_by_name(const char *name, size_t len);
const EVP_CIPHER *crypto_cipher_by_name(const char *name, size_t len);
const EVP_CIPHER *crypto_aes_gcm_cipher(size_t key_len);

ant_value_t crypto_to_string(ant_t *js, ant_value_t value);
ant_value_t crypto_algorithm_name(ant_t *js, ant_value_t algorithm);
ant_value_t crypto_hmac_digest(ant_t *js, ant_value_t algorithm, const EVP_MD **out);
ant_value_t crypto_algorithm_member(ant_t *js, ant_value_t object, const char *interned_name);
ant_value_t crypto_key_authorize(ant_t *js, ant_value_t value, crypto_key_kind_t kind, uint8_t usage, crypto_key_t **out);

bool crypto_algorithm_is(ant_t *js, ant_value_t algorithm, const char *expected);
const EVP_MD *crypto_web_digest(const char *name, size_t len, bool dashed_only);
const EVP_MD *crypto_digest_from_algorithm(ant_t *js, ant_value_t algorithm);

void crypto_keys_init(ant_t *js);
ant_value_t crypto_key_constructor(ant_t *js);
void crypto_subtle_define(ant_t *js, ant_value_t subtle);
crypto_key_t *crypto_key_get(ant_value_t value);

#define CRYPTO_SUBTLE_METHOD(id, name, arity) ant_value_t crypto_subtle_##id(ant_params_t);
#include "crypto/methods.h"

ant_value_t crypto_random(ant_params_t);
ant_value_t crypto_random_bytes(ant_params_t);
ant_value_t crypto_random_fill(ant_params_t);
ant_value_t crypto_random_fill_sync(ant_params_t);
ant_value_t crypto_random_int(ant_params_t);
ant_value_t crypto_web_random_uuid(ant_params_t);
ant_value_t crypto_node_random_uuid(ant_params_t);
ant_value_t crypto_random_uuid_v7(ant_params_t);
ant_value_t crypto_get_random_values(ant_params_t);
ant_value_t crypto_deprecated_random_bytes(ant_params_t);

ant_value_t crypto_hash(ant_params_t);
ant_value_t crypto_create_hash(ant_params_t);
ant_value_t crypto_create_hmac(ant_params_t);
ant_value_t crypto_create_cipheriv(ant_params_t);
ant_value_t crypto_create_decipheriv(ant_params_t);
ant_value_t crypto_pbkdf2(ant_params_t);
ant_value_t crypto_pbkdf2_sync(ant_params_t);
ant_value_t crypto_scrypt(ant_params_t);
ant_value_t crypto_scrypt_sync(ant_params_t);

ant_value_t crypto_timing_safe_equal(ant_params_t);
ant_value_t crypto_get_ciphers(ant_params_t);
ant_value_t crypto_get_curves(ant_params_t);
ant_value_t crypto_get_hashes(ant_params_t);

static inline bool crypto_is_callback(ant_value_t value) {
  return is_callable(value);
}

static inline bool crypto_input_intact(ant_t *js, ant_value_t value, const crypto_input_t *input) {
  return input->owned || vtype(value) == kTypeString || !crypto_input_moved(js, value, input->bytes, input->len);
}

static inline ant_value_t crypto_input_read(ant_t *js, ant_value_t value, ant_value_t encoding, crypto_input_t *out) {
  if (vtype(value) == kTypeString) {
    const ant_flat_string_t *flat = ant_str_flat_ptr(value);
    if (flat && vtype(encoding) != kTypeString && str_is_well_formed(flat->bytes, (size_t)flat->len)) {
      out->bytes = (const uint8_t *)flat->bytes;
      out->len = (size_t)flat->len;
      return Ant_Value_Undefined;
    }
  } else if (buffer_source_get_bytes(js, value, &out->bytes, &out->len)) return Ant_Value_Undefined;

  return crypto_input_decode(js, value, encoding, out);
}
