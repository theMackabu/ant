#include <compat.h> // IWYU pragma: keep

#include <stddefer.h>
#include <stdlib.h>
#include <strings.h>
#include <openssl/hmac.h>

#include "ant.h"
#include "errors.h"
#include "internal.h"
#include "ptr.h"
#include "crypto_internal.h"

typedef enum {
  DIGEST_HASH,
  DIGEST_HMAC,
} digest_kind_t;

typedef struct {
  uint32_t tag;
  crypto_class_t class;
} digest_info_t;

static ant_value_t hash_update(ant_params_t);
static ant_value_t hash_digest(ant_params_t);
static ant_value_t hmac_update(ant_params_t);
static ant_value_t hmac_digest(ant_params_t);

static const ant_cfunc_meta_t hash_methods[] = {
  { hash_update, "update", 2, 0 },
  { hash_digest, "digest", 1, 0 },
};

static const ant_cfunc_meta_t hmac_methods[] = {
  { hmac_update, "update", 2, 0 },
  { hmac_digest, "digest", 1, 0 },
};

static const digest_info_t digest_kinds[] = {
  [DIGEST_HASH] = { Ant_NativeTag("HASH"), { CRYPTO_PROTO_HASH, "Hash", hash_methods, countof(hash_methods) } },
  [DIGEST_HMAC] = { Ant_NativeTag("HMAC"), { CRYPTO_PROTO_HMAC, "Hmac", hmac_methods, countof(hmac_methods) } },
};

static inline __attribute__((always_inline)) void digest_free(digest_kind_t kind, void *ctx) {
  if (kind == DIGEST_HASH) EVP_MD_CTX_free(ctx);
  else HMAC_CTX_free(ctx);
}

static inline __attribute__((always_inline)) void digest_release(ant_object_t *obj, digest_kind_t kind) {
  ant_value_t value = js_obj_from_ptr(obj);
  void *ctx = js_get_native(value, digest_kinds[kind].tag);

  js_clear_native(value, digest_kinds[kind].tag);
  digest_free(kind, ctx);
}

static void hash_finalize(ant_t *js, ant_object_t *obj) {
  digest_release(obj, DIGEST_HASH);
}

static void hmac_finalize(ant_t *js, ant_object_t *obj) {
  digest_release(obj, DIGEST_HMAC);
}

static inline __attribute__((always_inline)) ant_value_t digest_update(ant_t *js, ant_args_t, ant_value_t self, digest_kind_t kind) {
  const digest_info_t *info = &digest_kinds[kind];
  void *ctx = js_get_native(self, info->tag);

  if (!ctx) return js_mkerr(js, "Invalid %s state", info->class.tag);
  if (nargs < 1) return js_mkerr(js, "%s.update requires data", info->class.tag);

  crypto_input_t data = {0};
  defer free(data.owned);
  ant_value_t err = crypto_input_read(js, args[0], nargs > 1 ? args[1] : Ant_Value_Undefined, &data);
  if (is_err(err)) return err;

  int ok = kind == DIGEST_HASH
    ? EVP_DigestUpdate(ctx, data.bytes, data.len)
    : HMAC_Update(ctx, data.bytes, data.len);

  if (ok != 1) return js_mkerr(js, "%s update failed", info->class.tag);
  return self;
}

static inline __attribute__((always_inline)) ant_value_t digest_final(ant_t *js, ant_args_t, ant_value_t self, digest_kind_t kind) {
  const digest_info_t *info = &digest_kinds[kind];
  void *ctx = js_get_native(self, info->tag);
  if (!ctx) return js_mkerr(js, "Invalid %s state", info->class.tag);

  unsigned char digest[EVP_MAX_MD_SIZE];
  unsigned int digest_len = 0;

  int ok = kind == DIGEST_HASH
    ? EVP_DigestFinal_ex(ctx, digest, &digest_len)
    : HMAC_Final(ctx, digest, &digest_len);

  if (ok != 1) return js_mkerr(js, "%s digest failed", info->class.tag);

  js_clear_native(self, info->tag);
  digest_free(kind, ctx);

  return crypto_encode_bytes(js, digest, digest_len, nargs > 0 ? args[0] : Ant_Value_Undefined);
}

static inline __attribute__((always_inline)) ant_value_t digest_instance(ant_t *js, digest_kind_t kind, void *ctx) {
  ant_value_t obj = crypto_instance(js, &digest_kinds[kind].class);
  if (is_err(obj)) {
    digest_free(kind, ctx);
    return obj;
  }

  js_set_native(obj, ctx, digest_kinds[kind].tag);
  js_set_finalizer(obj, kind == DIGEST_HASH ? hash_finalize : hmac_finalize);

  return obj;
}

static ant_value_t hash_update(ant_params_t) {
  return digest_update(js, args, nargs, call_this, DIGEST_HASH);
}

static ant_value_t hash_digest(ant_params_t) {
  return digest_final(js, args, nargs, call_this, DIGEST_HASH);
}

static ant_value_t hmac_update(ant_params_t) {
  return digest_update(js, args, nargs, call_this, DIGEST_HMAC);
}

static ant_value_t hmac_digest(ant_params_t) {
  return digest_final(js, args, nargs, call_this, DIGEST_HMAC);
}

static ant_value_t hash_algorithm(ant_t *js, ant_value_t value, const EVP_MD **out) {
  ant_value_t name_val = js_tostring_val(js, value);
  if (is_err(name_val)) return name_val;

  size_t len = 0;
  const char *name = js_getstr(js, name_val, &len);
  if (!name || len == 0) return js_mkerr(js, "Invalid hash algorithm");

  *out = crypto_digest_by_name(name, len);
  return *out ? Ant_Value_Undefined : js_mkerr_typed(js, JS_ERR_TYPE, "Unsupported hash algorithm");
}

ant_value_t crypto_create_hash(ant_params_t) {
  if (nargs < 1) return js_mkerr(js, "createHash requires an algorithm");

  const EVP_MD *md = NULL;
  ant_value_t err = hash_algorithm(js, args[0], &md);
  if (is_err(err)) return err;

  EVP_MD_CTX *ctx = EVP_MD_CTX_new();
  if (!ctx || EVP_DigestInit_ex(ctx, md, NULL) != 1) {
    EVP_MD_CTX_free(ctx);
    return js_mkerr(js, "Failed to initialize hash");
  }

  return digest_instance(js, DIGEST_HASH, ctx);
}

ant_value_t crypto_create_hmac(ant_params_t) {
  if (nargs < 2) return js_mkerr(js, "createHmac requires an algorithm and key");

  ant_value_t name_val = js_tostring_val(js, args[0]);
  if (is_err(name_val)) return name_val;

  size_t name_len = 0;
  const char *name = js_getstr(js, name_val, &name_len);
  const EVP_MD *md = crypto_digest_by_name(name, name_len);
  if (!md) return js_mkerr_typed(js, JS_ERR_TYPE, "Unsupported HMAC algorithm");

  crypto_input_t key = {0};
  defer free(key.owned);
  
  ant_value_t err = crypto_input_read(js, args[1], Ant_Value_Undefined, &key);
  if (is_err(err)) return err;

  HMAC_CTX *ctx = HMAC_CTX_new();
  if (!ctx || HMAC_Init_ex(ctx, key.bytes, (int)key.len, md, NULL) != 1) {
    HMAC_CTX_free(ctx);
    return js_mkerr(js, "Failed to initialize Hmac");
  }

  return digest_instance(js, DIGEST_HMAC, ctx);
}

static ant_value_t hash_output_encoding(ant_t *js, ant_value_t *encoding) {
  if (!is_undefined(*encoding) && vtype(*encoding) != kTypeString) {
    if (!is_object_type(*encoding)) return Ant_Error_CreateInvalidArgType(js, "options", "of type object", *encoding);
    *encoding = js_get(js, *encoding, "outputEncoding");
    if (is_err(*encoding)) return *encoding;
  }

  if (is_nullish(*encoding)) *encoding = Ant_String_FromLiteral(js, "hex");
  if (vtype(*encoding) != kTypeString) return Ant_Error_CreateInvalidArgType(js, "outputEncoding", "of type string", *encoding);
  if (Ant_Buffer_IsEncoding(js, *encoding)) return Ant_Value_Undefined;

  size_t len = 0;
  const char *name = js_getstr(js, *encoding, &len);
  if (len == 6 && strncasecmp(name, "buffer", 6) == 0) return Ant_Value_Undefined;
  
  return Ant_Error_CreateInvalidArgValue(js, "outputEncoding", NULL, *encoding);
}

ant_value_t crypto_hash(ant_params_t) {
  if (nargs < 2) return js_mkerr(js, "hash requires algorithm and data");

  const EVP_MD *md = NULL;
  ant_value_t err = hash_algorithm(js, args[0], &md);
  if (is_err(err)) return err;

  ant_value_t encoding = nargs > 2 ? args[2] : Ant_Value_Undefined;
  err = hash_output_encoding(js, &encoding);
  if (is_err(err)) return err;

  crypto_input_t data = {0};
  defer free(data.owned);
  
  err = crypto_input_read(js, args[1], Ant_Value_Undefined, &data);
  if (is_err(err)) return err;

  unsigned char digest[EVP_MAX_MD_SIZE];
  unsigned int digest_len = 0;
  if (EVP_Digest(data.bytes, data.len, digest, &digest_len, md, NULL) != 1) return js_mkerr(js, "Hash failed");

  return crypto_encode_bytes(js, digest, digest_len, encoding);
}
