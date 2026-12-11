#include <compat.h> // IWYU pragma: keep

#include <limits.h>
#include <math.h>
#include <stddefer.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <openssl/crypto.h>
#include <openssl/hmac.h>

#include "ant.h"
#include "cfunc.h"
#include "errors.h"
#include "internal.h"

#include "gc/roots.h"
#include "gc/strings.h"
#include "modules/buffer.h"
#include "modules/domexception.h"
#include "crypto_internal.h"

static constexpr int GCM_TAG_MAX = 16;

typedef struct {
  const char *name;
  const char *compact;
  const EVP_MD *(*md)(void);
} web_digest_t;

static const web_digest_t web_digests[] = {
  { "SHA-1",   "SHA1",   EVP_sha1   },
  { "SHA-256", "SHA256", EVP_sha256 },
  { "SHA-384", "SHA384", EVP_sha384 },
  { "SHA-512", "SHA512", EVP_sha512 },
};

ant_value_t crypto_dom_error(ant_t *js, const char *message, const char *name) {
  return js_throw(js, make_dom_exception(js, message, name));
}

ant_value_t crypto_to_string(ant_t *js, ant_value_t value) {
  if (vtype(value) == kTypeString) return value;
  if (is_object_type(value) || vtype(value) == kTypeBuiltin) value = js_to_primitive(js, value, 1);
  if (is_err(value)) return value;

  if (vtype(value) == kTypeSymbol)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Cannot convert a Symbol to a string");

  return js_tostring_val(js, value);
}

ant_value_t crypto_algorithm_member(ant_t *js, ant_value_t object, const char *interned_name) {
  if (!interned_name) return js_mkerr(js, "oom");
  if (vtype(object) != kTypeObject) return js_get(js, object, interned_name);

  ant_object_t *obj = js_obj_ptr(object);
  if (obj->flags.is_exotic) return js_get(js, object, interned_name);

  int32_t slot = ant_shape_lookup_interned(obj->shape, interned_name);
  if (slot >= 0) {
    const ant_shape_prop_t *prop = ant_shape_prop_at(obj->shape, (uint32_t)slot);
    if (prop->has_getter || prop->has_setter) return js_get(js, object, interned_name);
    return ant_object_prop_get_unchecked(obj, (uint32_t)slot);
  }

  if (js_get_proto(js, object) != js->sym.object_proto) return js_get(js, object, interned_name);
  ant_object_t *proto = js_obj_ptr(js->sym.object_proto);

  if (
    proto->flags.is_exotic || ant_shape_lookup_interned(proto->shape, interned_name) >= 0 ||
    vtype(js_get_proto(js, js->sym.object_proto)) != kTypeNull
  ) return js_get(js, object, interned_name);

  return Ant_Value_Undefined;
}

ant_value_t crypto_algorithm_name(ant_t *js, ant_value_t algorithm) {
  if (vtype(algorithm) == kTypeString) return algorithm;
  if (!is_object_type(algorithm))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Algorithm must be a string or object with a name");

  ant_value_t name = crypto_algorithm_member(js, algorithm, js->intern.name);
  if (is_err(name)) return name;
  if (is_undefined(name)) return js_mkerr_typed(js, JS_ERR_TYPE, "Algorithm.name is required");

  return crypto_to_string(js, name);
}

bool crypto_algorithm_is(ant_t *js, ant_value_t algorithm, const char *expected) {
  ant_value_t name_val = crypto_algorithm_name(js, algorithm);
  if (is_err(name_val)) return false;

  size_t len = 0;
  const char *name = js_getstr(js, name_val, &len);
  return name && strlen(expected) == len && strncasecmp(name, expected, len) == 0;
}

const EVP_MD *crypto_web_digest(const char *name, size_t len, bool dashed_only) {
  for (size_t i = 0; i < countof(web_digests); i++) {
    const web_digest_t *entry = &web_digests[i];
    if (len == strlen(entry->name) && strncasecmp(name, entry->name, len) == 0) return entry->md();
    if (dashed_only) continue;
    if (len == strlen(entry->compact) && strncasecmp(name, entry->compact, len) == 0) return entry->md();
  }

  return NULL;
}

const EVP_MD *crypto_digest_from_algorithm(ant_t *js, ant_value_t algorithm) {
  ant_value_t name_val = crypto_algorithm_name(js, algorithm);
  if (is_err(name_val)) return NULL;

  size_t len = 0;
  const char *name = js_getstr(js, name_val, &len);
  if (!name || len == 0) return NULL;

  const EVP_MD *md = crypto_web_digest(name, len, false);
  return md ? md : crypto_digest_by_name(name, len);
}

ant_value_t crypto_hmac_digest(ant_t *js, ant_value_t algorithm, const EVP_MD **out) {
  if (!is_object_type(algorithm))
    return js_mkerr_typed(js, JS_ERR_TYPE, "HMAC algorithm must be an object");

  ant_value_t hash = crypto_algorithm_member(js, algorithm, intern_string(js, "hash", 4));
  if (is_err(hash)) return hash;
  if (is_undefined(hash)) return js_mkerr_typed(js, JS_ERR_TYPE, "HMAC algorithm.hash is required");

  ant_value_t name_val = crypto_algorithm_name(js, hash);
  if (is_err(name_val)) return name_val;

  size_t len = 0;
  const char *name = js_getstr(js, name_val, &len);

  *out = crypto_web_digest(name, len, true);
  return *out ? Ant_Value_Undefined : crypto_dom_error(js, "Unsupported HMAC hash algorithm", "NotSupportedError");
}

static ant_value_t subtle_settle(ant_t *js, ant_value_t result) {
  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, result);

  ant_value_t promise = js_mkpromise(js);
  if (is_err(promise)) {
    GC_ROOT_RESTORE(js, root_mark);
    return promise;
  }

  if (is_err(result) || Ant_Exception_Pending(js)) js_reject_promise(js, promise, js_take_thrown(js, result));
  else js_resolve_promise(js, promise, result);

  GC_ROOT_RESTORE(js, root_mark);
  return promise;
}

ant_value_t crypto_subtle_digest(ant_params_t) {
  if (nargs < 2) return js_mkerr_typed(js, JS_ERR_TYPE, "subtle.digest requires algorithm and data");

  ant_value_t name_val = crypto_algorithm_name(js, args[0]);
  if (is_err(name_val)) return name_val;

  size_t name_len = 0;
  const char *name = js_getstr(js, name_val, &name_len);
  if (!name || name_len == 0) return js_mkerr_typed(js, JS_ERR_TYPE, "Invalid digest algorithm");

  const EVP_MD *md = crypto_web_digest(name, name_len, false);
  if (!md) return js_mkerr_typed(js, JS_ERR_TYPE, "Unsupported digest algorithm");

  const uint8_t *bytes = NULL;
  size_t len = 0;
  if (!buffer_source_get_bytes(js, args[1], &bytes, &len))
    return js_mkerr_typed(js, JS_ERR_TYPE, "digest data must be an ArrayBuffer, TypedArray, DataView, or Buffer");

  unsigned char digest[EVP_MAX_MD_SIZE];
  unsigned int digest_len = 0;
  if (EVP_Digest(bytes, len, digest, &digest_len, md, NULL) != 1) return js_mkerr(js, "Digest failed");

  return create_arraybuffer_copy(js, digest, digest_len);
}

static ant_value_t hmac_compute(
  ant_t *js, const crypto_key_t *key, ant_value_t data, unsigned char out[EVP_MAX_MD_SIZE], unsigned int *out_len
) {
  crypto_input_t input = {0};
  defer free(input.owned);
  
  ant_value_t err = crypto_input_read(js, data, Ant_Value_Undefined, &input);
  if (is_err(err)) return err;

  if (!HMAC(key->md, key->key, (int)key->key_len, input.bytes, input.len, out, out_len)) return js_mkerr(js, "HMAC failed");
  return Ant_Value_Undefined;
}

ant_value_t crypto_subtle_sign(ant_params_t) {
  if (nargs < 3) return js_mkerr_typed(js, JS_ERR_TYPE, "subtle.sign requires algorithm, key, and data");

  if (!crypto_algorithm_is(js, args[0], "HMAC")) {
    if (Ant_Exception_Pending(js)) return Ant_Exception_Current(js);
    return crypto_dom_error(js, "Unsupported signing algorithm", "NotSupportedError");
  }

  crypto_key_t *key = NULL;
  ant_value_t err = crypto_key_authorize(js, args[1], CRYPTO_KEY_HMAC, CRYPTO_KEY_USAGE_SIGN, &key);
  if (is_err(err)) return err;

  unsigned char mac[EVP_MAX_MD_SIZE];
  unsigned int mac_len = 0;

  err = hmac_compute(js, key, args[2], mac, &mac_len);
  return is_err(err) ? err : create_arraybuffer_copy(js, mac, mac_len);
}

ant_value_t crypto_subtle_verify(ant_params_t) {
  if (nargs < 4) return js_mkerr_typed(js, JS_ERR_TYPE, "subtle.verify requires algorithm, key, signature, and data");

  if (!crypto_algorithm_is(js, args[0], "HMAC")) {
    if (Ant_Exception_Pending(js)) return Ant_Exception_Current(js);
    return crypto_dom_error(js, "Unsupported verification algorithm", "NotSupportedError");
  }

  crypto_key_t *key = NULL;
  ant_value_t err = crypto_key_authorize(js, args[1], CRYPTO_KEY_HMAC, CRYPTO_KEY_USAGE_VERIFY, &key);
  if (is_err(err)) return err;

  if (!buffer_is_binary_source(args[2]))
    return js_mkerr_typed(js, JS_ERR_TYPE, "signature must be an ArrayBuffer, TypedArray, DataView, or Buffer");

  unsigned char mac[EVP_MAX_MD_SIZE];
  unsigned int mac_len = 0;

  err = hmac_compute(js, key, args[3], mac, &mac_len);
  if (is_err(err)) return err;

  const uint8_t *signature = NULL;
  size_t signature_len = 0;
  buffer_source_get_bytes(js, args[2], &signature, &signature_len);

  if (signature_len != mac_len) return Ant_Value_False;
  return Ant_Value_FromBool(CRYPTO_memcmp(signature, mac, mac_len) == 0);
}

static bool gcm_run(
  EVP_CIPHER_CTX *ctx, int encrypt, const EVP_CIPHER *cipher, const crypto_key_t *key,
  const uint8_t *iv, size_t iv_len, const uint8_t *aad, size_t aad_len,
  const uint8_t *input, size_t text_len, int tag_len, uint8_t *out, int *total
) {
  int out_len = 0;
  *total = 0;

  if (!EVP_CipherInit_ex(ctx, cipher, NULL, NULL, NULL, encrypt)) return false;
  if (!EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, (int)iv_len, NULL)) return false;
  if (!EVP_CipherInit_ex(ctx, NULL, NULL, key->key, iv, encrypt)) return false;

  if (aad_len > 0 && !EVP_CipherUpdate(ctx, NULL, &out_len, aad, (int)aad_len)) return false;

  if (text_len > 0) {
    if (!EVP_CipherUpdate(ctx, out, &out_len, input, (int)text_len)) return false;
    *total += out_len;
  }

  if (!encrypt && !EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, tag_len, (void *)(input + text_len))) return false;
  if (!EVP_CipherFinal_ex(ctx, out + *total, &out_len)) return false;
  *total += out_len;

  if (!encrypt) return true;
  if (!EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, tag_len, out + *total)) return false;
  *total += tag_len;

  return true;
}

static ant_value_t gcm_crypt(ant_t *js, bool encrypt, ant_value_t algorithm, const crypto_key_t *key, ant_value_t data) {
  static const char *const source = "an ArrayBuffer, TypedArray, DataView, or Buffer";

  const uint8_t *iv = NULL, *input = NULL, *aad = NULL;
  size_t iv_len = 0, input_len = 0, aad_len = 0;

  ant_value_t iv_val = crypto_algorithm_member(js, algorithm, intern_string(js, "iv", 2));
  if (!buffer_source_get_bytes(js, iv_val, &iv, &iv_len)) return js_mkerr_typed(js, JS_ERR_TYPE, "AES-GCM iv must be %s", source);
  if (!buffer_source_get_bytes(js, data, &input, &input_len)) return js_mkerr_typed(js, JS_ERR_TYPE, "AES-GCM data must be %s", source);

  int tag_len = GCM_TAG_MAX;
  ant_value_t tag_len_val = crypto_algorithm_member(js, algorithm, intern_string(js, "tagLength", 9));
  if (vtype(tag_len_val) == kTypeNumber) {
    double bits = Ant_Value_AsNumberUnchecked(tag_len_val);
    if (!(bits >= 8 && bits < (GCM_TAG_MAX + 1) * 8)) return js_mkerr_typed(js, JS_ERR_TYPE, "Invalid AES-GCM tagLength");
    tag_len = (int)(bits / 8.0);
  }

  ant_value_t aad_val = crypto_algorithm_member(js, algorithm, intern_string(js, "additionalData", 14));

  buffer_source_get_bytes(js, aad_val, &aad, &aad_len);

  if (crypto_input_moved(js, iv_val, iv, iv_len) || crypto_input_moved(js, data, input, input_len))
    return js_mkerr_typed(js, JS_ERR_TYPE, "AES-GCM input was detached");

  if (!encrypt && input_len < (size_t)tag_len)
    return js_mkerr_typed(js, JS_ERR_TYPE, "AES-GCM ciphertext is shorter than tagLength");

  if (input_len > (size_t)INT_MAX - GCM_TAG_MAX || iv_len > (size_t)INT_MAX || aad_len > (size_t)INT_MAX)
    return js_mkerr_typed(js, JS_ERR_TYPE, "AES-GCM input is too large");

  const EVP_CIPHER *cipher = crypto_aes_gcm_cipher(key->key_len);
  if (!cipher) return js_mkerr_typed(js, JS_ERR_TYPE, "Invalid AES-GCM key length");

  size_t text_len = encrypt ? input_len : input_len - (size_t)tag_len;
  size_t out_len = encrypt ? input_len + (size_t)tag_len : text_len;
  uint8_t empty[1];

  ArrayBufferData *buffer = create_array_buffer_data(js, out_len);
  if (!buffer) return Ant_Error_CreateOutOfMemory(js);

  EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
  int total = 0;

  bool ok = ctx && gcm_run(
    ctx, encrypt, cipher, key, iv, iv_len, aad, aad_len,
    input, text_len, tag_len, out_len ? buffer->data : empty, &total
  );

  ant_value_t result =
    !ctx ? js_mkerr(js, "AES-GCM initialization failed") :
    !ok || (size_t)total != out_len ? js_mkerr_typed(js, JS_ERR_TYPE, "AES-GCM operation failed") :
    create_arraybuffer_obj(js, buffer);

  EVP_CIPHER_CTX_free(ctx);
  free_array_buffer_data(js, buffer);

  return result;
}

ant_value_t crypto_subtle_encrypt(ant_params_t) {
  if (nargs < 3) return js_mkerr_typed(js, JS_ERR_TYPE, "subtle.encrypt requires algorithm, key, and data");

  if (!crypto_algorithm_is(js, args[0], "AES-GCM")) {
    if (Ant_Exception_Pending(js)) return Ant_Exception_Current(js);
    return crypto_dom_error(js, "Unsupported encryption algorithm", "NotSupportedError");
  }

  crypto_key_t *key = NULL;
  ant_value_t err = crypto_key_authorize(js, args[1], CRYPTO_KEY_AES_GCM, CRYPTO_KEY_USAGE_ENCRYPT, &key);
  return is_err(err) ? err : gcm_crypt(js, true, args[0], key, args[2]);
}

ant_value_t crypto_subtle_decrypt(ant_params_t) {
  if (nargs < 3) return js_mkerr_typed(js, JS_ERR_TYPE, "subtle.decrypt requires algorithm, key, and data");

  if (!crypto_algorithm_is(js, args[0], "AES-GCM")) {
    if (Ant_Exception_Pending(js)) return Ant_Exception_Current(js);
    return crypto_dom_error(js, "Unsupported decryption algorithm", "NotSupportedError");
  }

  crypto_key_t *key = NULL;
  ant_value_t err = crypto_key_authorize(js, args[1], CRYPTO_KEY_AES_GCM, CRYPTO_KEY_USAGE_DECRYPT, &key);
  return is_err(err) ? err : gcm_crypt(js, false, args[0], key, args[2]);
}

ant_value_t crypto_subtle_derive_bits(ant_params_t) {
  static const char *const source = "an ArrayBuffer, TypedArray, DataView, or Buffer";

  if (nargs < 3) return js_mkerr_typed(js, JS_ERR_TYPE, "subtle.deriveBits requires algorithm, baseKey, and length");
  if (!crypto_algorithm_is(js, args[0], "PBKDF2"))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Unsupported deriveBits algorithm");

  crypto_key_t *key = crypto_key_get(args[1]);
  if (!key || key->kind != CRYPTO_KEY_PBKDF2)
    return js_mkerr_typed(js, JS_ERR_TYPE, "PBKDF2 deriveBits requires a PBKDF2 CryptoKey");
  if (!(key->usages & CRYPTO_KEY_USAGE_DERIVE_BITS))
    return crypto_dom_error(js, "CryptoKey does not permit deriveBits", "InvalidAccessError");

  double length = vtype(args[2]) == kTypeNumber ? Ant_Value_AsNumberUnchecked(args[2]) : ANT_NAN;
  if (!isfinite(length) || length < 0 || length > (double)INT_MAX * 8.0 || fmod(length, 8) != 0)
    return js_mkerr_typed(js, JS_ERR_TYPE, "deriveBits length must be a non-negative multiple of 8");

  const uint8_t *salt = NULL;
  size_t salt_len = 0;

  ant_value_t salt_val = crypto_algorithm_member(js, args[0], intern_string(js, "salt", 4));
  if (!buffer_source_get_bytes(js, salt_val, &salt, &salt_len)) return js_mkerr_typed(js, JS_ERR_TYPE, "PBKDF2 salt must be %s", source);

  if (salt_len > (size_t)INT_MAX || key->key_len > (size_t)INT_MAX)
    return js_mkerr_typed(js, JS_ERR_TYPE, "PBKDF2 input is too large");

  ant_value_t iterations_val = crypto_algorithm_member(js, args[0], intern_string(js, "iterations", 10));
  double iterations = vtype(iterations_val) == kTypeNumber ? Ant_Value_AsNumberUnchecked(iterations_val) : ANT_NAN;
  if (!isfinite(iterations) || iterations <= 0 || iterations > INT_MAX || floor(iterations) != iterations)
    return js_mkerr_typed(js, JS_ERR_TYPE, "PBKDF2 iterations must be a positive integer");

  ant_value_t hash_val = crypto_algorithm_member(js, args[0], intern_string(js, "hash", 4));
  const EVP_MD *md = crypto_digest_from_algorithm(js, hash_val);
  if (!md) return js_mkerr_typed(js, JS_ERR_TYPE, "Unsupported PBKDF2 hash algorithm");

  if (crypto_input_moved(js, salt_val, salt, salt_len))
    return js_mkerr_typed(js, JS_ERR_TYPE, "PBKDF2 salt was detached");

  size_t out_len = (size_t)(length / 8);
  uint8_t *out = malloc(out_len ? out_len : 1);
  defer free(out);
  if (!out) return Ant_Error_CreateOutOfMemory(js);

  if (PKCS5_PBKDF2_HMAC((const char *)key->key, (int)key->key_len, salt, (int)salt_len, (int)iterations, md, (int)out_len, out) != 1)
    return js_mkerr(js, "PBKDF2 failed");

  return create_arraybuffer_copy(js, out, out_len);
}

#define CRYPTO_SUBTLE_METHOD(id, name, arity)                                                             \
  static ant_value_t subtle_##id(ant_params_t) {                                                          \
    return subtle_settle(js, crypto_subtle_##id(js, args, nargs, call_new_target, call_this, call_func)); \
  }
#include "crypto/methods.h"

static const ant_cfunc_meta_t subtle_methods[] = {
  #define CRYPTO_SUBTLE_METHOD(id, name, arity) { subtle_##id, name, arity, 0 },
  #include "crypto/methods.h"
  { crypto_timing_safe_equal, "timingSafeEqual", 0, 0 },
};

void crypto_subtle_define(ant_t *js, ant_value_t subtle) {
  js_define_methods(js, subtle, subtle_methods, countof(subtle_methods), ANT_PROP_ATTR_DEFAULT);
}
