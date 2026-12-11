#include <compat.h> // IWYU pragma: keep
#include <stddefer.h>
#include <stdlib.h>

#include "ant.h"
#include "errors.h"
#include "internal.h"
#include "crypto_internal.h"

static ant_value_t settle_callback(ant_t *js, ant_value_t callback, ant_value_t result) {
  bool failed = is_err(result);
  ant_value_t cb_args[2] = { failed ? result : Ant_Value_Null, failed ? Ant_Value_Undefined : result };
  ant_value_t called = Ant_Error_CallCallback(js, callback, Ant_Value_Undefined, cb_args, 2);
  return is_err(called) ? called : Ant_Value_Undefined;
}

static ant_value_t pbkdf2_derive(
  ant_t *js, ant_value_t password_val, ant_value_t salt_val,
  ant_value_t iterations_val, ant_value_t keylen_val, ant_value_t digest_val
) {
  crypto_input_t password = {0};
  defer free(password.owned);
  
  crypto_input_t salt = {0};
  defer free(salt.owned);

  ant_value_t err = crypto_input_read(js, password_val, Ant_Value_Undefined, &password);
  if (is_err(err)) return err;
  err = crypto_input_read(js, salt_val, Ant_Value_Undefined, &salt);
  if (is_err(err)) return err;

  int iterations = (int)Ant_Value_AsNumberUnchecked(iterations_val);
  int keylen = (int)Ant_Value_AsNumberUnchecked(keylen_val);
  if (iterations <= 0 || keylen < 0) return js_mkerr(js, "Invalid PBKDF2 parameters");

  ant_value_t digest_str = js_tostring_val(js, digest_val);
  if (is_err(digest_str)) return digest_str;

  size_t digest_len = 0;
  const char *digest = js_getstr(js, digest_str, &digest_len);
  const EVP_MD *md = crypto_digest_by_name(digest, digest_len);
  if (!md) return js_mkerr_typed(js, JS_ERR_TYPE, "Unsupported PBKDF2 digest");

  if (!crypto_input_intact(js, password_val, &password) || !crypto_input_intact(js, salt_val, &salt))
    return js_mkerr_typed(js, JS_ERR_TYPE, "PBKDF2 input was detached");

  uint8_t *out = malloc((size_t)keylen ? (size_t)keylen : 1);
  defer free(out);
  if (!out) return Ant_Error_CreateOutOfMemory(js);

  int ok = PKCS5_PBKDF2_HMAC(
    (const char *)password.bytes, (int)password.len,
    salt.bytes, (int)salt.len,
    iterations, md, keylen, out
  );
  
  if (ok != 1) return js_mkerr(js, "PBKDF2 failed");
  return crypto_make_buffer(js, out, (size_t)keylen);
}

ant_value_t crypto_pbkdf2_sync(ant_params_t) {
  if (nargs < 5) return js_mkerr(js, "pbkdf2Sync requires password, salt, iterations, keylen, and digest");
  return pbkdf2_derive(js, args[0], args[1], args[2], args[3], args[4]);
}

ant_value_t crypto_pbkdf2(ant_params_t) {
  if (nargs < 6 || !crypto_is_callback(args[5])) return js_mkerr(js, "pbkdf2 requires a callback");
  return settle_callback(js, args[5], pbkdf2_derive(js, args[0], args[1], args[2], args[3], args[4]));
}

static ant_value_t scrypt_option(ant_t *js, ant_value_t options, const char *name, const char *alias, uint64_t *out) {
  if (!is_object_type(options)) return Ant_Value_Undefined;
  ant_value_t value = js_get(js, options, name);
  
  if (alias && is_undefined(value)) value = js_get(js, options, alias);
  if (is_err(value)) return value;
  if (vtype(value) == kTypeNumber) *out = (uint64_t)Ant_Value_AsNumberUnchecked(value);
  
  return Ant_Value_Undefined;
}

static ant_value_t scrypt_derive(ant_native_params_t, int options_index) {
  crypto_input_t password = {0};
  defer free(password.owned);
  
  crypto_input_t salt = {0};
  defer free(salt.owned);

  ant_value_t err = crypto_input_read(js, args[0], Ant_Value_Undefined, &password);
  if (is_err(err)) return err;
  
  err = crypto_input_read(js, args[1], Ant_Value_Undefined, &salt);
  if (is_err(err)) return err;

  int keylen = (int)Ant_Value_AsNumberUnchecked(args[2]);
  if (keylen < 0) return js_mkerr(js, "Invalid scrypt key length");

  uint64_t N = 16384, r = 8, p = 1, maxmem = 32 * 1024 * 1024;
  ant_value_t options = options_index >= 0 && options_index < nargs ? args[options_index] : Ant_Value_Undefined;
  if (
    is_err(err = scrypt_option(js, options, "N", "cost", &N)) ||
    is_err(err = scrypt_option(js, options, "r", "blockSize", &r)) ||
    is_err(err = scrypt_option(js, options, "p", "parallelization", &p)) ||
    is_err(err = scrypt_option(js, options, "maxmem", NULL, &maxmem))
  ) return err;

  if (!crypto_input_intact(js, args[0], &password) || !crypto_input_intact(js, args[1], &salt))
    return js_mkerr_typed(js, JS_ERR_TYPE, "scrypt input was detached");

  uint8_t *out = malloc((size_t)keylen ? (size_t)keylen : 1);
  defer free(out); 
  if (!out) return Ant_Error_CreateOutOfMemory(js);

  int ok = EVP_PBE_scrypt(
    (const char *)password.bytes, password.len,
    salt.bytes, salt.len,
    N, r, p, maxmem, out, (size_t)keylen
  );
  
  if (ok != 1) return js_mkerr(js, "scrypt failed");
  return crypto_make_buffer(js, out, (size_t)keylen);
}

ant_value_t crypto_scrypt_sync(ant_params_t) {
  if (nargs < 3) return js_mkerr(js, "scryptSync requires password, salt, and keylen");
  return scrypt_derive(js, args, nargs, 3);
}

ant_value_t crypto_scrypt(ant_params_t) {
  if (nargs < 4) return js_mkerr(js, "scrypt requires a callback");

  int callback_index = crypto_is_callback(args[3]) ? 3 : 4;
  if (callback_index >= nargs || !crypto_is_callback(args[callback_index]))
    return js_mkerr(js, "scrypt requires a callback");

  ant_value_t result = scrypt_derive(js, args, nargs, callback_index == 3 ? -1 : 3);
  return settle_callback(js, args[callback_index], result);
}
