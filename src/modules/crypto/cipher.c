#include <compat.h> // IWYU pragma: keep
#include <limits.h>
#include <stddefer.h>
#include <stdlib.h>
#include <string.h>

#include "ant.h"
#include "errors.h"
#include "internal.h"
#include "ptr.h"

#include "modules/buffer.h"
#include "crypto_internal.h"

static constexpr uint32_t CIPHER_NATIVE_TAG = Ant_NativeTag("CIPH");
static constexpr size_t GCM_TAG_LENGTH = 16;

typedef struct {
  EVP_CIPHER_CTX *ctx;
  size_t auth_tag_len;
  uint8_t auth_tag[GCM_TAG_LENGTH];
  bool encrypt;
  bool finalized;
  bool is_gcm;
} cipher_state_t;

static void cipher_free(cipher_state_t *state) {
  if (!state) return;
  EVP_CIPHER_CTX_free(state->ctx);
  free(state);
}

static void cipher_finalize(ant_t *js, ant_object_t *obj) {
  ant_value_t value = js_obj_from_ptr(obj);
  cipher_state_t *state = js_get_native(value, CIPHER_NATIVE_TAG);

  js_clear_native(value, CIPHER_NATIVE_TAG);
  cipher_free(state);
}

static ant_value_t cipher_update(ant_params_t) {
  cipher_state_t *state = js_get_native(call_this, CIPHER_NATIVE_TAG);
  if (!state) return js_mkerr(js, "Invalid Cipher state");
  if (state->finalized) return js_mkerr(js, "Cipher already finalized");
  if (nargs < 1) return js_mkerr(js, "Cipher.update requires data");

  crypto_input_t input = {0};
  defer free(input.owned);
  
  ant_value_t err = crypto_input_read(js, args[0], nargs > 1 ? args[1] : Ant_Value_Undefined, &input);
  if (is_err(err)) return err;
  if (input.len > INT_MAX) return js_mkerr_typed(js, JS_ERR_RANGE, "data is too long");

  int block_size = EVP_CIPHER_CTX_block_size(state->ctx);
  size_t out_cap = input.len + (block_size > 0 ? (size_t)block_size : GCM_TAG_LENGTH);

  uint8_t *out = malloc(out_cap);
  defer free(out);
  if (!out) return Ant_Error_CreateOutOfMemory(js);

  int out_len = 0;
  if (!EVP_CipherUpdate(state->ctx, out, &out_len, input.bytes, (int)input.len)) return js_mkerr(js, "Cipher update failed");

  return crypto_encode_bytes(js, out, (size_t)out_len, nargs > 2 ? args[2] : Ant_Value_Undefined);
}

static ant_value_t cipher_final(ant_params_t) {
  cipher_state_t *state = js_get_native(call_this, CIPHER_NATIVE_TAG);
  if (!state) return js_mkerr(js, "Invalid Cipher state");
  if (state->finalized) return js_mkerr(js, "Cipher already finalized");

  uint8_t out[EVP_MAX_BLOCK_LENGTH + GCM_TAG_LENGTH];
  int out_len = 0;

  int ok = EVP_CipherFinal_ex(state->ctx, out, &out_len);
  state->finalized = true;
  if (!ok) return js_mkerr(js, "Cipher final failed");

  if (state->encrypt && state->is_gcm) {
    state->auth_tag_len = GCM_TAG_LENGTH;
    EVP_CIPHER_CTX_ctrl(state->ctx, EVP_CTRL_GCM_GET_TAG, (int)GCM_TAG_LENGTH, state->auth_tag);
  }

  return crypto_encode_bytes(js, out, (size_t)out_len, nargs > 0 ? args[0] : Ant_Value_Undefined);
}

static ant_value_t cipher_set_aad(ant_params_t) {
  cipher_state_t *state = js_get_native(call_this, CIPHER_NATIVE_TAG);
  if (!state) return js_mkerr(js, "Invalid Cipher state");
  if (nargs < 1) return js_mkerr(js, "setAAD requires data");

  const uint8_t *aad = NULL;
  size_t aad_len = 0;
  if (!buffer_source_get_bytes(js, args[0], &aad, &aad_len))
    return js_mkerr(js, "setAAD data must be a Buffer, TypedArray, DataView, or ArrayBuffer");

  int out_len = 0;
  if (!EVP_CipherUpdate(state->ctx, NULL, &out_len, aad, (int)aad_len)) return js_mkerr(js, "setAAD failed");

  return call_this;
}

static ant_value_t cipher_get_auth_tag(ant_params_t) {
  cipher_state_t *state = js_get_native(call_this, CIPHER_NATIVE_TAG);
  if (!state) return js_mkerr(js, "Invalid Cipher state");

  if (!state->is_gcm || !state->encrypt || state->auth_tag_len == 0)
    return js_mkerr(js, "Auth tag is not available");

  return crypto_make_buffer(js, state->auth_tag, state->auth_tag_len);
}

static ant_value_t cipher_set_auth_tag(ant_params_t) {
  cipher_state_t *state = js_get_native(call_this, CIPHER_NATIVE_TAG);
  if (!state) return js_mkerr(js, "Invalid Cipher state");
  if (nargs < 1) return js_mkerr(js, "setAuthTag requires a tag");

  const uint8_t *tag = NULL;
  size_t tag_len = 0;
  if (!buffer_source_get_bytes(js, args[0], &tag, &tag_len) || tag_len > sizeof(state->auth_tag))
    return js_mkerr(js, "Invalid authentication tag");

  if (tag_len) memcpy(state->auth_tag, tag, tag_len);
  state->auth_tag_len = tag_len;

  if (!state->encrypt && state->is_gcm)
    EVP_CIPHER_CTX_ctrl(state->ctx, EVP_CTRL_GCM_SET_TAG, (int)tag_len, state->auth_tag);

  return call_this;
}

static ant_value_t cipher_set_auto_padding(ant_params_t) {
  cipher_state_t *state = js_get_native(call_this, CIPHER_NATIVE_TAG);
  if (!state) return js_mkerr(js, "Invalid Cipher state");

  EVP_CIPHER_CTX_set_padding(state->ctx, nargs < 1 || js_truthy(js, args[0]));
  return call_this;
}

static const ant_cfunc_meta_t cipher_methods[] = {
  { cipher_update,           "update",         3, 0 },
  { cipher_final,            "final",          1, 0 },
  { cipher_set_aad,          "setAAD",         2, 0 },
  { cipher_get_auth_tag,     "getAuthTag",     0, 0 },
  { cipher_set_auth_tag,     "setAuthTag",     2, 0 },
  { cipher_set_auto_padding, "setAutoPadding", 1, 0 },
};

static const crypto_class_t cipher_class = { 
  CRYPTO_PROTO_CIPHER, NULL, 
  cipher_methods, countof(cipher_methods) 
};

static bool cipher_init(cipher_state_t *state, const EVP_CIPHER *cipher, const uint8_t *key, const uint8_t *iv, size_t iv_len) {
  EVP_CIPHER_CTX *ctx = state->ctx;
  if (!ctx || !EVP_CipherInit_ex(ctx, cipher, NULL, NULL, NULL, state->encrypt)) return false;
  if (state->is_gcm && iv && !EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, (int)iv_len, NULL)) return false;
  return EVP_CipherInit_ex(ctx, NULL, NULL, key, iv, state->encrypt);
}

static ant_value_t cipher_create(ant_native_params_t, bool encrypt) {
  if (nargs < 3) return js_mkerr(js, "createCipheriv requires algorithm, key, and iv");

  ant_value_t name_val = js_tostring_val(js, args[0]);
  if (is_err(name_val)) return name_val;

  size_t name_len = 0;
  const char *name = js_getstr(js, name_val, &name_len);
  const EVP_CIPHER *cipher = crypto_cipher_by_name(name, name_len);
  if (!cipher) return js_mkerr_typed(js, JS_ERR_TYPE, "Unsupported cipher algorithm");

  crypto_input_t key = {0};
  defer free(key.owned);
  crypto_input_t iv = {0};
  defer free(iv.owned);

  ant_value_t err = crypto_input_read(js, args[1], Ant_Value_Undefined, &key);
  if (is_err(err)) return err;

  if (!is_nullish(args[2])) {
    err = crypto_input_read(js, args[2], Ant_Value_Undefined, &iv);
    if (is_err(err)) return err;
  }

  if (!crypto_input_intact(js, args[1], &key))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Cipher key was detached");

  cipher_state_t *state = calloc(1, sizeof(*state));
  if (!state) return Ant_Error_CreateOutOfMemory(js);

  state->ctx = EVP_CIPHER_CTX_new();
  state->encrypt = encrypt;
  state->is_gcm = EVP_CIPHER_mode(cipher) == EVP_CIPH_GCM_MODE;

  ant_value_t obj = cipher_init(state, cipher, key.bytes, iv.bytes, iv.len)
    ? crypto_instance(js, &cipher_class)
    : js_mkerr(js, "Cipher initialization failed");

  if (is_err(obj)) {
    cipher_free(state);
    return obj;
  }

  js_set_native(obj, state, CIPHER_NATIVE_TAG);
  js_set_finalizer(obj, cipher_finalize);

  return obj;
}

ant_value_t crypto_create_cipheriv(ant_params_t) {
  return cipher_create(js, args, nargs, true);
}

ant_value_t crypto_create_decipheriv(ant_params_t) {
  return cipher_create(js, args, nargs, false);
}
