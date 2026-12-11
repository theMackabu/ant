#ifdef CRYPTO_SUBTLE_METHOD
CRYPTO_SUBTLE_METHOD(digest,       "digest",      0)
CRYPTO_SUBTLE_METHOD(import_key,   "importKey",   0)
CRYPTO_SUBTLE_METHOD(generate_key, "generateKey", 0)
CRYPTO_SUBTLE_METHOD(export_key,   "exportKey",   0)
CRYPTO_SUBTLE_METHOD(derive_bits,  "deriveBits",  0)
CRYPTO_SUBTLE_METHOD(sign,         "sign",        0)
CRYPTO_SUBTLE_METHOD(verify,       "verify",      0)
CRYPTO_SUBTLE_METHOD(encrypt,      "encrypt",     0)
CRYPTO_SUBTLE_METHOD(decrypt,      "decrypt",     0)
#undef CRYPTO_SUBTLE_METHOD
#endif
