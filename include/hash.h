#pragma once

// Ported from V8's `third_party/rapidhash-v8/rapidhash.h`: rapidhash V1 with the
// mixing primitive from wyhash, taking the seed and the three secrets as arguments
// so that a process can key it with values an attacker cannot predict. Kept as a
// port rather than a vendored header because V8's copy depends on V8 internals and
// the 32-bit multiply fallback below has no upstream equivalent.
//
//   V8          https://github.com/v8/v8/blob/main/third_party/rapidhash-v8/rapidhash.h
//               Copyright the V8 and Chromium project authors - BSD 3-Clause License
//   rapidhash   https://github.com/Nicoshev/rapidhash
//               Copyright (C) 2024 Nicolas De Carli - BSD 2-Clause License
//   wyhash      https://github.com/wangyi-fudan/wyhash
//               Wang Yi - public domain (The Unlicense)
//

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#if defined(_MSC_VER)
#include <intrin.h>
#if defined(_M_X64) && !defined(_M_ARM64EC)
#pragma intrinsic(_umul128)
#endif
#endif

static constexpr uint64_t ANT_HASH_GOLDEN = UINT64_C(0x9E3779B97F4A7C15);
static constexpr uint64_t ANT_HASH_PRIME = UINT64_C(0xC2B2AE3D27D4EB4F);

static inline uint64_t ant_hash_word(uint64_t key) { return key * ANT_HASH_GOLDEN; }

static inline uint64_t ant_hash_mix(uint64_t a, uint64_t b) {
#ifdef __SIZEOF_INT128__
  __uint128_t r = (__uint128_t)a * b;
  a = (uint64_t)r;
  b = (uint64_t)(r >> 64);
#elif defined(_MSC_VER) && (defined(_WIN64) || defined(_M_HYBRID_CHPE_ARM64))
#if defined(_M_X64)
  a = _umul128(a, b, &b);
#else
  uint64_t hi = __umulh(a, b);
  a = a * b;
  b = hi;
#endif
#else
  uint64_t ha = a >> 32, hb = b >> 32;
  uint64_t la = (uint32_t)a, lb = (uint32_t)b;
  uint64_t rh = ha * hb, rm0 = ha * lb, rm1 = hb * la, rl = la * lb;
  uint64_t t = rl + (rm0 << 32);
  uint64_t lo = t + (rm1 << 32);
  uint64_t hi = rh + (rm0 >> 32) + (rm1 >> 32) + (t < rl) + (lo < t);
  a = lo;
  b = hi;
#endif
  return a ^ b;
}

static inline void ant_hash_mum(uint64_t *a, uint64_t *b) {
#ifdef __SIZEOF_INT128__
  __uint128_t r = (__uint128_t)(*a) * (*b);
  *a = (uint64_t)r;
  *b = (uint64_t)(r >> 64);
#elif defined(_MSC_VER) && (defined(_WIN64) || defined(_M_HYBRID_CHPE_ARM64))
#if defined(_M_X64)
  *a = _umul128(*a, *b, b);
#else
  uint64_t hi = __umulh(*a, *b);
  *a = (*a) * (*b);
  *b = hi;
#endif
#else
  uint64_t ha = *a >> 32, hb = *b >> 32;
  uint64_t la = (uint32_t)(*a), lb = (uint32_t)(*b);
  uint64_t rh = ha * hb, rm0 = ha * lb, rm1 = hb * la, rl = la * lb;
  uint64_t t = rl + (rm0 << 32);
  *a = t + (rm1 << 32);
  *b = rh + (rm0 >> 32) + (rm1 >> 32) + (t < rl) + (*a < t);
#endif
}

static inline uint64_t ant_hash_read64(const uint8_t *p) {
  uint64_t v;
  memcpy(&v, p, sizeof(v));
  return v;
}

static inline uint64_t ant_hash_read32(const uint8_t *p) {
  uint32_t v;
  memcpy(&v, p, sizeof(v));
  return v;
}

static const uint64_t ant_hash_secret[8] = {
  0x2d358dccaa6c78a5ULL, 0x8bb84b93962eacc9ULL,
  0x4b33a62ed433d4a3ULL, 0x4d5a2da51de1aa47ULL,
  0xa0761d6478bd642fULL, 0xe7037ed1a0b428dbULL,
  0x90ed1765281c388cULL, 0xaaaaaaaaaaaaaaaaULL,
};

typedef struct {
  uint64_t seed;
  uint64_t secret[3];
} ant_hash_key_t;

extern ant_hash_key_t ant_hash_process_key;

void Ant_Hash_Initialize(void);
bool Ant_Hash_SetSeed(uint64_t seed);

static inline uint64_t ant_hash_premix_seed(uint64_t seed, const uint64_t secret[3]) {
  return seed ^ ant_hash_mix(seed ^ secret[0], secret[1]);
}

static inline uint64_t ant_hash_bytes(const uint8_t *p, size_t len, uint64_t seed, const uint64_t secret[3]) {
  uint64_t a = 0, b = 0;
  seed ^= len;

  if (__builtin_expect(len <= 16, 1)) {
    if (__builtin_expect(len >= 4, 1)) {
      const uint8_t *last = p + len - 4;
      const uint64_t delta = (len & 24) >> (len >> 3);
      a = (ant_hash_read32(p) << 32) | ant_hash_read32(last);
      b = (ant_hash_read32(p + delta) << 32) | ant_hash_read32(last - delta);
    } else if (len > 0) a = ((uint64_t)p[0] << 56) | ((uint64_t)p[len >> 1] << 32) | p[len - 1];
  } else {
    size_t i = len;

    if (__builtin_expect(i > 48, 0)) {
      uint64_t see1 = seed, see2 = seed;
      do {
        seed = ant_hash_mix(ant_hash_read64(p) ^ secret[0], ant_hash_read64(p + 8) ^ seed);
        see1 = ant_hash_mix(ant_hash_read64(p + 16) ^ secret[1], ant_hash_read64(p + 24) ^ see1);
        see2 = ant_hash_mix(ant_hash_read64(p + 32) ^ secret[2], ant_hash_read64(p + 40) ^ see2);
        p += 48;
        i -= 48;
      } while (i >= 48);
      seed ^= see1 ^ see2;
    }

    if (i > 16) {
      seed = ant_hash_mix(ant_hash_read64(p) ^ secret[2], ant_hash_read64(p + 8) ^ seed ^ secret[1]);
      if (i > 32) seed = ant_hash_mix(ant_hash_read64(p + 16) ^ secret[2], ant_hash_read64(p + 24) ^ seed);
    }

    a = ant_hash_read64(p + i - 16);
    b = ant_hash_read64(p + i - 8);
  }

  a ^= secret[1];
  b ^= seed;
  ant_hash_mum(&a, &b);

  return ant_hash_mix(a ^ secret[0] ^ len, b ^ secret[1]);
}

static inline uint64_t Ant_Hash_Keyed(const char *key, size_t len) {
  return ant_hash_bytes((const uint8_t *)key, len, ant_hash_process_key.seed, ant_hash_process_key.secret);
}

static inline uint64_t Ant_Hash_KeyedValue(uint64_t value) {
  return ant_hash_mix(value ^ ant_hash_process_key.secret[0], ant_hash_process_key.secret[1]);
}

static inline uint64_t Ant_Hash_Stable(const char *key, size_t len) {
  return ant_hash_bytes((const uint8_t *)key, len, 0, ant_hash_secret);
}
