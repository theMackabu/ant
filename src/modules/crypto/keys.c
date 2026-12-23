#include <compat.h> // IWYU pragma: keep

#include <math.h>
#include <stddefer.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <openssl/crypto.h>
#include <openssl/objects.h>

#include "ant.h"
#include "cfunc.h"
#include "errors.h"
#include "gc.h"
#include "internal.h"
#include "ptr.h"

#include "gc/roots.h"
#include "modules/buffer.h"
#include "modules/crypto.h"
#include "crypto_internal.h"

typedef enum {
  RECORD_KEY,
  RECORD_HMAC,
  RECORD_AES_GCM,
  RECORD_PBKDF2,
  RECORD_SHA1,
  RECORD_SHA256,
  RECORD_SHA384,
  RECORD_SHA512,
  RECORD_COUNT,
} key_record_t;

enum {
  KEY_SLOT_EXTRACTABLE = 1,
  KEY_SLOT_ALGORITHM = 2,
  KEY_SLOT_USAGES = 3,
  ALGORITHM_SLOT_LENGTH = 1,
  ALGORITHM_SLOT_HASH = 2,
};

const char *const crypto_key_usage_names[CRYPTO_KEY_USAGE_COUNT] = {
  "encrypt", "decrypt", "sign", "verify",
  "deriveKey", "deriveBits", "wrapKey", "unwrapKey",
};

static const char *const record_names[RECORD_COUNT] = {
  [RECORD_HMAC]    = "HMAC",
  [RECORD_AES_GCM] = "AES-GCM",
  [RECORD_PBKDF2]  = "PBKDF2",
  [RECORD_SHA1]    = "SHA-1",
  [RECORD_SHA256]  = "SHA-256",
  [RECORD_SHA384]  = "SHA-384",
  [RECORD_SHA512]  = "SHA-512",
};

static_assert(RECORD_COUNT == countof(((ant_t *)0)->mutable_roots.crypto_key_templates), "one template root per key record");

static void key_free(crypto_key_t *key) {
  if (!key) return;
  OPENSSL_cleanse(key->key, key->key_len);
  free(key);
}

static void key_finalize(ant_t *js, ant_object_t *obj) {
  ant_value_t value = js_obj_from_ptr(obj);
  crypto_key_t *key = js_get_native(value, CRYPTO_KEY_NATIVE_TAG);

  js_clear_native(value, CRYPTO_KEY_NATIVE_TAG);
  key_free(key);
}

static crypto_key_t *key_alloc(size_t len) {
  size_t capacity = len ? len : 1;
  if (capacity > SIZE_MAX - sizeof(crypto_key_t)) return NULL;

  crypto_key_t *key = malloc(sizeof(*key) + capacity);
  if (!key) return NULL;

  *key = (crypto_key_t){ .key = (uint8_t *)(key + 1), .key_len = len };
  return key;
}

crypto_key_t *crypto_key_get(ant_value_t value) {
  return js_get_native(value, CRYPTO_KEY_NATIVE_TAG);
}

ant_value_t crypto_key_authorize(
  ant_t *js, ant_value_t value, crypto_key_kind_t kind, uint8_t usage, crypto_key_t **out
) {
  crypto_key_t *key = crypto_key_get(value);
  if (!key) return js_mkerr_typed(js, JS_ERR_TYPE, "Operation requires a CryptoKey");

  if (key->kind != kind || !(key->usages & usage))
    return crypto_dom_error(js, "CryptoKey does not permit this operation", "InvalidAccessError");

  *out = key;
  return Ant_Value_Undefined;
}

static uint8_t usage_bit(ant_t *js, ant_value_t string) {
  size_t len = 0;
  const char *name = js_getstr(js, string, &len);

  for (unsigned i = 0; i < CRYPTO_KEY_USAGE_COUNT; i++) if (
    strlen(crypto_key_usage_names[i]) == len &&
    memcmp(name, crypto_key_usage_names[i], len) == 0
  ) return (uint8_t)(1u << i);

  return 0;
}

static bool read_usage(ant_t *js, ant_value_t value, void *ctx) {
  ant_value_t string = crypto_to_string(js, value);
  if (is_err(string)) return false;

  uint8_t bit = usage_bit(js, string);
  if (!bit) {
    js_mkerr_typed(js, JS_ERR_TYPE, "Invalid WebCrypto key usage");
    return false;
  }

  *(uint8_t *)ctx |= bit;
  return true;
}

static bool plain_data_prop(ant_prop_loc_t loc) {
  if (!loc.obj || loc.obj->flags.is_exotic) return false;
  const ant_shape_prop_t *prop = ant_shape_prop_at(loc.obj->shape, loc.slot);
  return prop && !prop->has_getter && !prop->has_setter;
}

static bool read_dense_usages(ant_t *js, ant_value_t input, uint8_t *mask) {
  if (vtype(input) != kTypeArray) return false;

  ant_object_t *array = js_obj_ptr(input);
  if (
    !array->flags.fast_array || array->flags.is_exotic || array->flags.may_have_holes ||
    js_get_proto(js, input) != js->sym.array_proto
  ) return false;

  ant_offset_t symbol = (ant_offset_t)vdata(js->sym.iterator_sym);
  if (lkp_sym(input, symbol).obj) return false;

  ant_prop_loc_t method = lkp_sym(js->sym.array_proto, symbol);
  if (!method.obj || js_prop_load(method) != js->sym.array_values_fn || !plain_data_prop(method)) return false;

  ant_prop_loc_t next = lkp(js, js->sym.array_iterator_proto, "next", 4);
  if (!next.obj || js_prop_load(next) != js->mutable_roots.crypto_array_iterator_next || !plain_data_prop(next)) return false;

  uint8_t usages = 0;
  for (uint32_t i = 0; i < array->u.array.len; i++) {
    ant_value_t value = array->u.array.data[i];
    if (vtype(value) != kTypeString) return false;

    uint8_t bit = usage_bit(js, value);
    if (!bit) return false;
    usages |= bit;
  }

  *mask = usages;
  return true;
}

static ant_value_t read_usages(ant_t *js, ant_value_t input, uint8_t *mask) {
  if (!is_object_type(input)) return js_mkerr_typed(js, JS_ERR_TYPE, "keyUsages must be an iterable sequence");

  *mask = 0;
  if (read_dense_usages(js, input, mask)) return Ant_Value_Undefined;

  // TODO: align js_iter with WebCrypto sequence semantics (getters, cached next,
  // TypeError validation, and preserving conversion exceptions during IteratorClose).
  bool iterated = js_iter(js, input, read_usage, mask);
  if (Ant_Exception_Pending(js)) return Ant_Exception_Current(js);
  if (!iterated) return js_mkerr_typed(js, JS_ERR_TYPE, "Failed to iterate keyUsages");

  return Ant_Value_Undefined;
}

static ant_value_t check_usages(ant_t *js, crypto_key_kind_t kind, uint8_t usages) {
  uint8_t allowed;

  switch (kind) {
  case CRYPTO_KEY_AES_GCM:
    allowed = CRYPTO_KEY_USAGE_ENCRYPT | CRYPTO_KEY_USAGE_DECRYPT | CRYPTO_KEY_USAGE_WRAP_KEY | CRYPTO_KEY_USAGE_UNWRAP_KEY;
    break;
  case CRYPTO_KEY_HMAC:
    allowed = CRYPTO_KEY_USAGE_SIGN | CRYPTO_KEY_USAGE_VERIFY;
    break;
  default:
    allowed = CRYPTO_KEY_USAGE_DERIVE_KEY | CRYPTO_KEY_USAGE_DERIVE_BITS;
    break;
  }

  if (usages & ~allowed) return crypto_dom_error(js, "Unsupported key usage for algorithm", "SyntaxError");
  return Ant_Value_Undefined;
}

static ant_value_t require_usages(ant_t *js, uint8_t usages) {
  if (usages) return Ant_Value_Undefined;
  return crypto_dom_error(js, "Usages cannot be empty when creating a secret key", "SyntaxError");
}

static ant_value_t read_algorithm_kind(ant_t *js, ant_value_t algorithm, crypto_key_kind_t *kind) {
  static const struct { const char *name; crypto_key_kind_t kind; } kinds[] = {
    { "AES-GCM", CRYPTO_KEY_AES_GCM },
    { "HMAC",    CRYPTO_KEY_HMAC    },
    { "PBKDF2",  CRYPTO_KEY_PBKDF2  },
  };

  ant_value_t name_val = crypto_algorithm_name(js, algorithm);
  if (is_err(name_val)) return name_val;

  size_t len = 0;
  const char *name = js_getstr(js, name_val, &len);

  for (size_t i = 0; name && i < countof(kinds); i++) {
    if (len != strlen(kinds[i].name) || strncasecmp(name, kinds[i].name, len) != 0) continue;
    *kind = kinds[i].kind;
    return Ant_Value_Undefined;
  }

  return crypto_dom_error(js, "Unsupported key algorithm", "NotSupportedError");
}

static ant_value_t read_format(ant_t *js, ant_value_t value, bool *raw) {
  static const char *const formats[] = { "raw", "jwk", "spki", "pkcs8" };

  ant_value_t string = crypto_to_string(js, value);
  if (is_err(string)) return string;

  size_t len = 0;
  const char *format = js_getstr(js, string, &len);

  for (size_t i = 0; i < countof(formats); i++) {
    if (len != strlen(formats[i]) || memcmp(format, formats[i], len) != 0) continue;
    *raw = i == 0;
    return Ant_Value_Undefined;
  }

  return js_mkerr_typed(js, JS_ERR_TYPE, "Invalid CryptoKey format");
}

static ant_value_t read_length(
  ant_t *js, ant_value_t object, bool required, uint32_t maximum, bool *present, uint32_t *result
) {
  ant_value_t value = crypto_algorithm_member(js, object, js->intern.length);
  if (is_err(value)) return value;

  if (is_undefined(value)) {
    *present = false;
    if (required) return js_mkerr_typed(js, JS_ERR_TYPE, "Algorithm.length is required");
    return Ant_Value_Undefined;
  }

  if (is_object_type(value) || vtype(value) == kTypeBuiltin) value = js_to_primitive(js, value, 2);
  if (is_err(value)) return value;

  if (vtype(value) == kTypeBigInt || vtype(value) == kTypeSymbol)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Algorithm.length must be a number");

  double number = trunc(js_to_number(js, value));
  if (Ant_Exception_Pending(js)) return Ant_Exception_Current(js);

  if (!isfinite(number) || number < 0 || number > (double)maximum)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Algorithm.length is outside its accepted range");

  *present = true;
  *result = (uint32_t)number;

  return Ant_Value_Undefined;
}

static key_record_t algorithm_record(crypto_key_kind_t kind) {
  switch (kind) {
    case CRYPTO_KEY_HMAC: return RECORD_HMAC;
    case CRYPTO_KEY_AES_GCM: return RECORD_AES_GCM;
    default: return RECORD_PBKDF2;
  }
}

static bool hash_record(const EVP_MD *md, key_record_t *out) {
  if (!md) return false;

  switch (EVP_MD_type(md)) {
    case NID_sha1: *out = RECORD_SHA1; return true;
    case NID_sha256: *out = RECORD_SHA256; return true;
    case NID_sha384: *out = RECORD_SHA384; return true;
    case NID_sha512: *out = RECORD_SHA512; return true;
    default: return false;
  }
}

static void seed_key_record(ant_t *js, ant_value_t seed) {
  mkprop(js, seed, Ant_String_FromLiteral(js, "type"), Ant_String_FromLiteral(js, "secret"), ANT_PROP_ATTR_ENUMERABLE);
  mkprop(js, seed, Ant_String_FromLiteral(js, "extractable"), Ant_Value_False, ANT_PROP_ATTR_ENUMERABLE);
  mkprop(js, seed, Ant_String_FromLiteral(js, "algorithm"), Ant_Value_Undefined, ANT_PROP_ATTR_ENUMERABLE);
  mkprop(js, seed, Ant_String_FromLiteral(js, "usages"), Ant_Value_Undefined, ANT_PROP_ATTR_ENUMERABLE);
}

static void seed_algorithm_record(ant_t *js, ant_value_t seed, key_record_t record) {
  const char *name = record_names[record];

  js_mkprop_fast(js, seed, "name", 4, js_mkstr(js, name, strlen(name)));
  if (record == RECORD_AES_GCM || record == RECORD_HMAC) js_mkprop_fast(js, seed, "length", 6, Ant_Value_FromNumber(0));
  if (record == RECORD_HMAC) js_mkprop_fast(js, seed, "hash", 4, Ant_Value_Undefined);
}

static ant_value_t new_record(ant_t *js, key_record_t record) {
  ant_value_t seed = js->mutable_roots.crypto_key_templates[record];
  if (vtype(seed) == kTypeObject) return js_mkobj_from_template(js, seed);

  seed = Ant_Object_CreateBare(js);
  if (is_err(seed)) return seed;

  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, seed);
  js_set_proto_init(seed, record == RECORD_KEY ? js->mutable_roots.crypto_protos[CRYPTO_PROTO_KEY] : js->sym.object_proto);

  if (record == RECORD_KEY) seed_key_record(js, seed);
  else seed_algorithm_record(js, seed, record);

  GC_ROOT_RESTORE(js, mark);
  if (Ant_Exception_Pending(js)) return Ant_Exception_Current(js);

  js->mutable_roots.crypto_key_templates[record] = seed;
  return js_mkobj_from_template(js, seed);
}

static inline void record_set(ant_t *js, ant_value_t obj, uint32_t slot, ant_value_t value) {
  ant_object_t *target = js_obj_ptr(obj);
  ant_object_prop_set_unchecked(target, slot, value);
  gc_write_barrier(js, target, value);
}

static ant_value_t make_algorithm(ant_t *js, crypto_key_kind_t kind, const EVP_MD *md, uint32_t key_bits) {
  key_record_t hash_kind = RECORD_KEY;
  if (kind == CRYPTO_KEY_HMAC && !hash_record(md, &hash_kind))
    return crypto_dom_error(js, "Unsupported HMAC hash algorithm", "NotSupportedError");

  ant_value_t algorithm = new_record(js, algorithm_record(kind));
  if (is_err(algorithm) || kind == CRYPTO_KEY_PBKDF2) return algorithm;

  record_set(js, algorithm, ALGORITHM_SLOT_LENGTH, Ant_Value_FromNumber((double)key_bits));
  if (kind != CRYPTO_KEY_HMAC) return algorithm;

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, algorithm);

  ant_value_t hash = new_record(js, hash_kind);
  GC_ROOT_RESTORE(js, root_mark);

  if (is_err(hash)) return hash;
  record_set(js, algorithm, ALGORITHM_SLOT_HASH, hash);

  return algorithm;
}

static ant_value_t make_key_object(ant_t *js, crypto_key_t *key, uint32_t bits) {
  if (key->kind == CRYPTO_KEY_HMAC && bits % 8)
    key->key[key->key_len - 1] &= (uint8_t)(0xffu << (8 - bits % 8));

  GC_ROOT_SCOPE(root_mark, js);
  
  defer key_free(key);
  ant_value_t algorithm = Ant_Value_Undefined, usages = Ant_Value_Undefined, obj = Ant_Value_Undefined;
  
  GC_ROOT_PIN(js, algorithm);
  GC_ROOT_PIN(js, usages);
  GC_ROOT_PIN(js, obj);

  algorithm = make_algorithm(js, key->kind, key->md, bits);
  if (is_err(algorithm)) return algorithm;

  ant_value_t usage_values[CRYPTO_KEY_USAGE_COUNT];
  uint32_t usage_count = 0;
  for (unsigned i = 0; i < CRYPTO_KEY_USAGE_COUNT; i++)
    if (key->usages & (1u << i)) usage_values[usage_count++] = js->mutable_roots.crypto_usage_strings[i];

  usages = js_mkarr_dense_literal(js, usage_values, usage_count);
  if (is_err(usages)) return usages;

  obj = new_record(js, RECORD_KEY);
  if (is_err(obj)) return obj;

  record_set(js, obj, KEY_SLOT_EXTRACTABLE, Ant_Value_FromBool(key->extractable));
  record_set(js, obj, KEY_SLOT_ALGORITHM, algorithm);
  record_set(js, obj, KEY_SLOT_USAGES, usages);

  if (Ant_Exception_Pending(js)) return Ant_Exception_Current(js);
  js_set_native(obj, key, CRYPTO_KEY_NATIVE_TAG);
  js_set_finalizer(obj, key_finalize);
  key = NULL;

  return obj;
}

static ant_value_t validate_import(
  ant_t *js, ant_value_t algorithm, crypto_key_t *key, size_t len, uint32_t *bits
) {
  ant_value_t err = read_algorithm_kind(js, algorithm, &key->kind);
  if (is_err(err)) return err;

  bool length_present = false;
  if (key->kind == CRYPTO_KEY_HMAC) {
    err = crypto_hmac_digest(js, algorithm, &key->md);
    if (is_err(err)) return err;
    err = read_length(js, algorithm, false, UINT32_MAX, &length_present, bits);
    if (is_err(err)) return err;
  }

  err = check_usages(js, key->kind, key->usages);
  if (is_err(err)) return err;

  switch (key->kind) {
  case CRYPTO_KEY_AES_GCM:
    if (!crypto_aes_gcm_cipher(len)) return crypto_dom_error(js, "Invalid AES-GCM key length", "DataError");
    *bits = (uint32_t)(len * 8);
    break;

  case CRYPTO_KEY_HMAC: {
    if (!len || len > UINT32_MAX / 8u) return crypto_dom_error(js, "Invalid HMAC key length", "DataError");
    uint32_t data_bits = (uint32_t)(len * 8);
    if (!length_present) *bits = data_bits;
    if (*bits > data_bits || *bits <= data_bits - 8) return crypto_dom_error(js, "Invalid HMAC key length", "DataError");
    break;
  }

  case CRYPTO_KEY_PBKDF2:
    if (key->extractable) return crypto_dom_error(js, "PBKDF2 keys must not be extractable", "SyntaxError");
    break;
  }

  return require_usages(js, key->usages);
}

ant_value_t crypto_subtle_import_key(ant_params_t) {
  if (nargs < 5) return js_mkerr_typed(
    js, JS_ERR_TYPE,
    "subtle.importKey requires format, keyData, algorithm, extractable, and keyUsages"
  );

  bool raw = false;
  ant_value_t err = read_format(js, args[0], &raw);
  if (is_err(err)) return err;
  if (!raw) return crypto_dom_error(js, "Only raw key import is supported", "NotSupportedError");

  uint8_t usages = 0;
  err = read_usages(js, args[4], &usages);
  if (is_err(err)) return err;

  const uint8_t *bytes = NULL;
  size_t len = 0;
  if (!buffer_source_get_bytes(js, args[1], &bytes, &len))
    return js_mkerr_typed(js, JS_ERR_TYPE, "keyData must be a BufferSource");

  crypto_key_t *key = key_alloc(len);
  if (!key) return Ant_Error_CreateOutOfMemory(js);

  if (len) memcpy(key->key, bytes, len);
  key->extractable = js_truthy(js, args[3]);
  key->usages = usages;

  uint32_t bits = 0;
  err = validate_import(js, args[2], key, len, &bits);
  if (is_err(err)) {
    key_free(key);
    return err;
  }

  return make_key_object(js, key, bits);
}

ant_value_t crypto_subtle_generate_key(ant_params_t) {
  if (nargs < 3) return js_mkerr_typed(
    js, JS_ERR_TYPE,
    "subtle.generateKey requires algorithm, extractable, and keyUsages"
  );

  uint8_t usages = 0;
  ant_value_t err = read_usages(js, args[2], &usages);
  if (is_err(err)) return err;

  crypto_key_kind_t kind = 0;
  err = read_algorithm_kind(js, args[0], &kind);
  if (is_err(err)) return err;

  bool aes = kind == CRYPTO_KEY_AES_GCM;
  if (kind == CRYPTO_KEY_PBKDF2) return crypto_dom_error(js, "Unsupported generateKey algorithm", "NotSupportedError");

  const EVP_MD *md = NULL;
  if (kind == CRYPTO_KEY_HMAC) {
    err = crypto_hmac_digest(js, args[0], &md);
    if (is_err(err)) return err;
  }

  bool length_present = false;
  uint32_t bits = 0;
  err = read_length(js, args[0], aes, aes ? UINT16_MAX : UINT32_MAX, &length_present, &bits);
  if (is_err(err)) return err;

  err = check_usages(js, kind, usages);
  if (is_err(err)) return err;

  if (aes) {
    if (bits != 128 && bits != 192 && bits != 256)
      return crypto_dom_error(js, "AES-GCM key length must be 128, 192, or 256", "OperationError");
  } else {
    if (!length_present) bits = (uint32_t)EVP_MD_block_size(md) * 8u;
    if (!bits) return crypto_dom_error(js, "HMAC key length must be non-zero", "OperationError");
  }

  err = require_usages(js, usages);
  if (is_err(err)) return err;

  crypto_key_t *key = key_alloc(bits / 8u + (bits % 8u != 0));
  if (!key) return Ant_Error_CreateOutOfMemory(js);

  key->kind = kind;
  key->md = md;
  key->usages = usages;
  key->extractable = js_truthy(js, args[1]);

  if (Ant_Crypto_FillRandom(key->key, key->key_len) != 0) {
    key_free(key);
    return crypto_dom_error(js, "Key generation failed", "OperationError");
  }

  return make_key_object(js, key, bits);
}

ant_value_t crypto_subtle_export_key(ant_params_t) {
  if (nargs < 2) return js_mkerr_typed(js, JS_ERR_TYPE, "subtle.exportKey requires format and key");

  bool raw = false;
  ant_value_t err = read_format(js, args[0], &raw);
  if (is_err(err)) return err;

  crypto_key_t *key = crypto_key_get(args[1]);
  if (!key) return js_mkerr_typed(js, JS_ERR_TYPE, "subtle.exportKey requires a CryptoKey");

  if (key->kind != CRYPTO_KEY_AES_GCM && key->kind != CRYPTO_KEY_HMAC)
    return crypto_dom_error(js, "CryptoKey algorithm cannot be exported", "NotSupportedError");
  if (!key->extractable) return crypto_dom_error(js, "CryptoKey is not extractable", "InvalidAccessError");
  if (!raw) return crypto_dom_error(js, "Only raw key export is supported", "NotSupportedError");

  return create_arraybuffer_copy(js, key->key, key->key_len);
}

static ant_value_t key_ctor(ant_params_t) {
  return js_mkerr_typed(js, JS_ERR_TYPE, "Illegal constructor");
}

ant_value_t crypto_key_constructor(ant_t *js) {
  return js_get(js, js->mutable_roots.crypto_protos[CRYPTO_PROTO_KEY], "constructor");
}

void crypto_keys_init(ant_t *js) {
  if (is_object_type(js->mutable_roots.crypto_protos[CRYPTO_PROTO_KEY])) return;

  ant_value_t proto = Ant_Object_Create(js);
  js->mutable_roots.crypto_protos[CRYPTO_PROTO_KEY] = proto;
  
  js_set_tostringtag(js, proto, Ant_String_FromLiteral(js, "CryptoKey"));
  Ant_Function_CreateIntrinsicConstructor(js, key_ctor, proto, "CryptoKey", 0);
  js->mutable_roots.crypto_array_iterator_next = js_get(js, js->sym.array_iterator_proto, "next");

  for (unsigned i = 0; i < CRYPTO_KEY_USAGE_COUNT; i++) {
    const char *name = crypto_key_usage_names[i];
    js->mutable_roots.crypto_usage_strings[i] = js_mkstr(js, name, strlen(name));
  }
}
