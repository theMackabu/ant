#include "../regexp.hh"

#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#endif

constexpr uint64_t ByteLow = UINT64_C(0x0101010101010101);
constexpr uint64_t ByteHigh = UINT64_C(0x8080808080808080);

static inline uint64_t regexp_bytes_from(uint64_t word, unsigned char first) {
  uint64_t reach = ((word & ~ByteHigh) + ByteLow * (0x80 - (first & 0x7F))) & word;
  return reach & ByteHigh;
}

static inline size_t regexp_copy_below(
  const unsigned char *s, unsigned char *d, size_t avail, unsigned char first, bool *hit
) {
#if defined(__aarch64__) && defined(__ARM_NEON)
  if (avail >= 16) {
    uint8x16_t chunk = vld1q_u8(s);
    vst1q_u8(d, chunk);
    uint8x8_t narrowed = vshrn_n_u16(vreinterpretq_u16_u8(vcgeq_u8(chunk, vdupq_n_u8(first))), 4);
    uint64_t found = vget_lane_u64(vreinterpret_u64_u8(narrowed), 0);
    *hit = found != 0;
    return found ? (size_t)__builtin_ctzll(found) >> 2 : 16;
  }
#endif
  if (avail >= 8) {
    uint64_t word;
    memcpy(&word, s, 8);
    memcpy(d, &word, 8);
    uint64_t found = regexp_bytes_from(word, first);
    *hit = found != 0;
    return found ? (size_t)__builtin_ctzll(found) >> 3 : 8;
  }

  *hit = s[0] >= first;
  if (*hit) return 0;
  d[0] = s[0];
  return 1;
}

void Ant_RegExp_SplitPairs(const char *str, size_t len, char *out) {
  const unsigned char *s = (const unsigned char *)str;
  unsigned char *d = (unsigned char *)out;
  size_t r = 0, w = 0;
  while (r < len) {
    bool lead;
    size_t run = regexp_copy_below(s + r, d + w, len - r, 0xF0, &lead);
    r += run;
    w += run;
    if (!lead) continue;
    if (r + 4 > len) {
      d[w++] = s[r++];
      continue;
    }

    uint32_t cp = ((uint32_t)(s[r] & 0x07) << 18) | ((uint32_t)(s[r + 1] & 0x3F) << 12) |
      ((uint32_t)(s[r + 2] & 0x3F) << 6) | (uint32_t)(s[r + 3] & 0x3F);
    uint32_t high = 0xD800 + ((cp - 0x10000) >> 10), low = 0xDC00 + ((cp - 0x10000) & 0x3FF);
    d[w] = 0xED;
    d[w + 1] = (unsigned char)(0x80 | ((high >> 6) & 0x3F));
    d[w + 2] = (unsigned char)(0x80 | (high & 0x3F));
    d[w + 3] = 0xED;
    d[w + 4] = (unsigned char)(0x80 | ((low >> 6) & 0x3F));
    d[w + 5] = (unsigned char)(0x80 | (low & 0x3F));
    r += 4;
    w += 6;
  }
}

size_t Ant_RegExp_JoinPairs(const char *str, size_t len, char *out) {
  const unsigned char *s = (const unsigned char *)str;
  unsigned char *d = (unsigned char *)out;
  size_t r = 0, w = 0;
  while (r < len) {
    bool lead;
    size_t run = regexp_copy_below(s + r, d + w, len - r, 0xED, &lead);
    r += run;
    w += run;
    if (!lead) continue;
    if (
      r + 6 > len || s[r] != 0xED || (s[r + 1] & 0xF0) != 0xA0 ||
      s[r + 3] != 0xED || (s[r + 4] & 0xF0) != 0xB0
    ) {
      d[w++] = s[r++];
      continue;
    }

    uint32_t high = ((uint32_t)(s[r + 1] & 0x0F) << 6) | (s[r + 2] & 0x3F);
    uint32_t low = ((uint32_t)(s[r + 4] & 0x0F) << 6) | (s[r + 5] & 0x3F);
    uint32_t cp = 0x10000 + (high << 10) + low;
    d[w] = (unsigned char)(0xF0 | (cp >> 18));
    d[w + 1] = (unsigned char)(0x80 | ((cp >> 12) & 0x3F));
    d[w + 2] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
    d[w + 3] = (unsigned char)(0x80 | (cp & 0x3F));
    r += 6;
    w += 4;
  }
  return w;
}
