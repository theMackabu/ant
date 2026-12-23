#include <compat.h> // IWYU pragma: keep
#include <string.h>

#include <openssl/crypto.h>
#include <openssl/ec.h>
#include <openssl/objects.h>

#include "ant.h"
#include "cfunc.h"
#include "errors.h"
#include "internal.h"

#include "gc/roots.h"
#include "modules/buffer.h"
#include "modules/crypto.h"
#include "modules/process.h"
#include "crypto_internal.h"

static_assert(CRYPTO_PROTO_COUNT == countof(((ant_t *)0)->mutable_roots.crypto_protos), "one root per crypto prototype");
typedef bool (*name_filter_t)(const char *name);

static const char *const cipher_names[] = {
  "aes-128-cbc", "aes-128-ctr", "aes-128-ecb", "aes-128-gcm", "aes-128-ofb",
  "aes-192-cbc", "aes-192-ctr", "aes-192-ecb", "aes-192-gcm", "aes-192-ofb",
  "aes-256-cbc", "aes-256-ctr", "aes-256-ecb", "aes-256-gcm", "aes-256-ofb",
  "des-cbc", "des-ecb", "des-ede", "des-ede-cbc", "des-ede3-cbc", "rc2-cbc", "rc4",
};

static const char *const hash_names[] = {
  "DSA-SHA", "DSA-SHA1", "MD4", "MD5", "MD5-SHA1",
  "RSA-MD5", "RSA-SHA1", "RSA-SHA224", "RSA-SHA256", "RSA-SHA384", "RSA-SHA512",
  "dsaWithSHA", "dsaWithSHA1", "ecdsa-with-SHA1",
  "md4", "md5", "md5-sha1", "md5WithRSAEncryption",
  "sha1", "sha1WithRSAEncryption",
  "sha224", "sha224WithRSAEncryption",
  "sha256", "sha256WithRSAEncryption",
  "sha384", "sha384WithRSAEncryption",
  "sha512", "sha512-256", "sha512WithRSAEncryption",
};

static const char *const curve_names[] = {
  "prime256v1", "secp224r1", "secp384r1", "secp521r1",
};

static const ant_cfunc_meta_t web_methods[] = {
  { crypto_random,            "random",          0, 0 },
  { crypto_random_bytes,      "randomBytes",     2, 0 },
  { crypto_random_fill_sync,  "randomFillSync",  1, 0 },
  { crypto_web_random_uuid,   "randomUUID",      0, 0 },
  { crypto_random_uuid_v7,    "randomUUIDv7",    0, 0 },
  { crypto_get_random_values, "getRandomValues", 0, 0 },
};

static const ant_cfunc_meta_t node_methods[] = {
  { crypto_hash,              "hash",             3, 0 },
  { crypto_create_hash,       "createHash",       2, 0 },
  { crypto_create_hmac,       "createHmac",       3, 0 },
  { crypto_create_cipheriv,   "createCipheriv",   4, 0 },
  { crypto_create_decipheriv, "createDecipheriv", 4, 0 },
  { crypto_pbkdf2,            "pbkdf2",           6, 0 },
  { crypto_pbkdf2_sync,       "pbkdf2Sync",       5, 0 },
  { crypto_scrypt,            "scrypt",           4, 0 },
  { crypto_scrypt_sync,       "scryptSync",       3, 0 },
  { crypto_random_bytes,      "randomBytes",      2, 0 },
};

static const ant_cfunc_meta_t node_deprecated_random_methods[] = {
  { crypto_deprecated_random_bytes, "prng",              2, 0 },
  { crypto_deprecated_random_bytes, "pseudoRandomBytes", 2, 0 },
  { crypto_deprecated_random_bytes, "rng",               2, 0 },
};

static const ant_cfunc_meta_t node_random_methods[] = {
  { crypto_random_fill,       "randomFill",      4, 0 },
  { crypto_random_fill_sync,  "randomFillSync",  1, 0 },
  { crypto_random_int,        "randomInt",       3, 0 },
  { crypto_node_random_uuid,  "randomUUID",      1, 0 },
  { crypto_get_random_values, "getRandomValues", 0, 0 },
  { crypto_get_ciphers,       "getCiphers",      0, 0 },
  { crypto_get_curves,        "getCurves",       0, 0 },
  { crypto_get_hashes,        "getHashes",       0, 0 },
  { crypto_timing_safe_equal, "timingSafeEqual", 0, 0 },
};

ant_value_t crypto_instance(ant_t *js, const crypto_class_t *cls) {
  ant_value_t *proto = &js->mutable_roots.crypto_protos[cls->proto];
  if (is_object_type(*proto)) return js_mkobj_with_proto(js, *proto);

  ant_value_t created = Ant_Object_Create(js);
  if (is_err(created)) return created;
  *proto = created;

  js_define_methods(js, created, cls->methods, cls->count, ANT_PROP_ATTR_METHOD);
  if (cls->tag) js_set_tostringtag(js, created, js_mkstr(js, cls->tag, strlen(cls->tag)));

  return js_mkobj_with_proto(js, created);
}

static bool cipher_supported(const char *name) {
  return EVP_get_cipherbyname(name) != NULL;
}

static bool hash_supported(const char *name) {
  return EVP_get_digestbyname(name) != NULL;
}

static bool curve_supported(const char *name) {
  int nid = OBJ_sn2nid(name);
  if (nid == NID_undef) return false;

  EC_GROUP *group = EC_GROUP_new_by_curve_name(nid);
  EC_GROUP_free(group);

  return group != NULL;
}

static ant_value_t supported_names(ant_t *js, const char *const *names, size_t count, name_filter_t supported) {
  ant_value_t result = Ant_Array_Create(js);
  if (is_err(result)) return result;

  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, result);

  for (size_t i = 0; i < count; i++) {
    if (!supported(names[i])) continue;

    ant_value_t name = js_mkstr(js, names[i], strlen(names[i]));
    if (is_err(name)) {
      result = name;
      break;
    }

    js_arr_push(js, result, name);
  }

  return result;
}

ant_value_t crypto_get_ciphers(ant_params_t) {
  return supported_names(js, cipher_names, countof(cipher_names), cipher_supported);
}

ant_value_t crypto_get_hashes(ant_params_t) {
  return supported_names(js, hash_names, countof(hash_names), hash_supported);
}

ant_value_t crypto_get_curves(ant_params_t) {
  return supported_names(js, curve_names, countof(curve_names), curve_supported);
}

ant_value_t crypto_timing_safe_equal(ant_params_t) {
  const uint8_t *left = NULL, *right = NULL;
  size_t left_len = 0, right_len = 0;

  if (
    nargs < 2 ||
    !buffer_source_get_bytes(js, args[0], &left, &left_len) ||
    !buffer_source_get_bytes(js, args[1], &right, &right_len)
  ) return js_mkerr_typed(
    js, JS_ERR_TYPE,
    "timingSafeEqual arguments must be Buffer, TypedArray, DataView, or ArrayBuffer"
  );

  if (left_len != right_len)
    return js_mkerr_typed(js, JS_ERR_RANGE, "Input buffers must have the same byte length");

  return Ant_Value_FromBool(CRYPTO_memcmp(left, right, left_len) == 0);
}

static ant_value_t create_webcrypto(ant_t *js) {
  ant_value_t crypto = Ant_Object_Create(js);
  ant_value_t subtle = Ant_Object_Create(js);

  js_define_methods(js, crypto, web_methods, countof(web_methods), ANT_PROP_ATTR_DEFAULT);
  crypto_subtle_define(js, subtle);

  js_set_tostringtag(js, subtle, Ant_String_FromLiteral(js, "SubtleCrypto"));
  js_set(js, crypto, "subtle", subtle);
  js_set_tostringtag(js, crypto, Ant_String_FromLiteral(js, "Crypto"));

  return crypto;
}

static void define_random_aliases(ant_t *js, ant_value_t lib) {
  if (process_pending_deprecation()) {
    js_define_methods(js, lib, node_deprecated_random_methods, countof(node_deprecated_random_methods), ANT_PROP_ATTR_METHOD);
    return;
  }

  for (size_t i = 0; i < countof(node_deprecated_random_methods); i++)
    defalias_of(js, lib, node_deprecated_random_methods[i].name, "randomBytes");
}

void init_crypto_module(ant_t *js) {
  crypto_keys_init(js);
  js_set(js, js_glob(js), "crypto", create_webcrypto(js));
  js_set_global_builtin(js, "CryptoKey", crypto_key_constructor(js));
}

ant_value_t crypto_library(ant_t *js) {
  crypto_keys_init(js);
  ant_value_t lib = Ant_Object_CreateBare(js);
  ant_value_t webcrypto = create_webcrypto(js);

  js_set(js, lib, "webcrypto", webcrypto);
  js_set(js, lib, "subtle", js_get(js, webcrypto, "subtle"));

  js_define_methods(js, lib, node_methods, countof(node_methods), ANT_PROP_ATTR_DEFAULT);
  define_random_aliases(js, lib);
  js_define_methods(js, lib, node_random_methods, countof(node_random_methods), ANT_PROP_ATTR_DEFAULT);

  js_set_tostringtag(js, lib, Ant_String_FromLiteral(js, "crypto"));
  return lib;
}
