#include "regexp.hh"

#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#elif defined(__SSE2__)
#include <emmintrin.h>
#endif

static __attribute__((noinline)) const char *find_bytes_repetitive(
  const char *haystack,
  size_t haystack_len,
  const char *needle,
  size_t needle_len
) {
  size_t prefix_inline[128];
  size_t *prefix = nullptr;
  if (needle_len <= sizeof(prefix_inline) / sizeof(prefix_inline[0]))
    prefix = prefix_inline;
  else if (needle_len <= SIZE_MAX / sizeof(*prefix))
    prefix = static_cast<size_t *>(malloc(needle_len * sizeof(*prefix)));
  if (!prefix) {
    size_t last = haystack_len - needle_len;
    for (size_t i = 0; i <= last; i++) {
      if (
        haystack[i] == needle[0] &&
        memcmp(haystack + i, needle, needle_len) == 0
      ) return haystack + i;
    }
    return nullptr;
  }

  prefix[0] = 0;
  for (size_t i = 1, matched = 0; i < needle_len; i++) {
    while (matched && needle[i] != needle[matched])
      matched = prefix[matched - 1];
    if (needle[i] == needle[matched]) matched++;
    prefix[i] = matched;
  }

  const char *result = nullptr;
  for (size_t i = 0, matched = 0; i < haystack_len; i++) {
    while (matched && haystack[i] != needle[matched])
      matched = prefix[matched - 1];
    if (haystack[i] == needle[matched]) matched++;
    if (matched == needle_len) {
      result = haystack + i + 1 - needle_len;
      break;
    }
  }

  if (prefix != prefix_inline) free(prefix);
  return result;
}

constexpr size_t FindSkipMin = 256;

static inline uint64_t find_load_word(const unsigned char *at) {
  uint64_t word;
  memcpy(&word, at, sizeof(word));
  return word;
}

static inline __attribute__((always_inline)) bool find_bytes_equal(const unsigned char *at, const unsigned char *needle, size_t len) {
  constexpr size_t word = sizeof(uint64_t);
  if (len < word) {
    for (size_t k = 1; k + 1 < len; k++)
      if (at[k] != needle[k]) return false;
    return true;
  }
  for (size_t k = 0; k + word < len; k += word)
    if (find_load_word(at + k) != find_load_word(needle + k)) return false;
  return find_load_word(at + len - word) == find_load_word(needle + len - word);
}

#if defined(__aarch64__) && defined(__ARM_NEON)
#define FIND_VEC 1
typedef uint8x16_t find_vec_t;

static inline find_vec_t find_vec_dup(unsigned char c) {
  return vdupq_n_u8(c);
}

static inline find_vec_t find_vec_pair(const unsigned char *p, size_t span, find_vec_t first, find_vec_t last) {
  return vandq_u8(vceqq_u8(vld1q_u8(p), first), vceqq_u8(vld1q_u8(p + span), last));
}

static inline uint64_t find_vec_mask64(find_vec_t a, find_vec_t b, find_vec_t c, find_vec_t d) {
  static const uint8_t weights[16] = { 1, 2, 4, 8, 16, 32, 64, 128, 1, 2, 4, 8, 16, 32, 64, 128 };
  uint8x16_t bits = vld1q_u8(weights);
  uint8x16_t low = vpaddq_u8(vandq_u8(a, bits), vandq_u8(b, bits));
  uint8x16_t high = vpaddq_u8(vandq_u8(c, bits), vandq_u8(d, bits));
  uint8x16_t sum = vpaddq_u8(low, high);
  return vgetq_lane_u64(vreinterpretq_u64_u8(vpaddq_u8(sum, sum)), 0);
}

typedef uint64_t find_mask_t;
constexpr unsigned FindMaskShift = 2;

static inline find_mask_t find_vec_mask16(find_vec_t a) {
  uint64_t nibbles = vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(a), 4)), 0);
  return nibbles & UINT64_C(0x1111111111111111);
}
#elif defined(__SSE2__)
#define FIND_VEC 1
typedef __m128i find_vec_t;

static inline find_vec_t find_vec_dup(unsigned char c) {
  return _mm_set1_epi8((char)c);
}

static inline find_vec_t find_vec_pair(const unsigned char *p, size_t span, find_vec_t first, find_vec_t last) {
  return _mm_and_si128(
    _mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)(const void *)p), first),
    _mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)(const void *)(p + span)), last)
  );
}

typedef uint32_t find_mask_t;
constexpr unsigned FindMaskShift = 0;

static inline find_mask_t find_vec_mask16(find_vec_t a) {
  return (uint32_t)_mm_movemask_epi8(a);
}

static inline uint64_t find_vec_mask64(find_vec_t a, find_vec_t b, find_vec_t c, find_vec_t d) {
  return (uint64_t)_mm_movemask_epi8(a) | ((uint64_t)_mm_movemask_epi8(b) << 16) |
    ((uint64_t)_mm_movemask_epi8(c) << 32) | ((uint64_t)_mm_movemask_epi8(d) << 48);
}
#endif

template <class Hit>
static inline __attribute__((always_inline)) Hit find_candidates(
  const unsigned char *s, size_t len, const unsigned char *needle, size_t needle_len, size_t i, Hit hit
) {
  size_t span = needle_len - 1;
  unsigned char first = needle[0], last = needle[span];

#ifdef FIND_VEC
  if (len >= span + 16) {
    find_vec_t first_v = find_vec_dup(first), last_v = find_vec_dup(last);
    for (; i + span + 64 <= len; i += 64) {
      uint64_t found = find_vec_mask64(
        find_vec_pair(s + i, span, first_v, last_v), find_vec_pair(s + i + 16, span, first_v, last_v),
        find_vec_pair(s + i + 32, span, first_v, last_v), find_vec_pair(s + i + 48, span, first_v, last_v)
      );
      for (; found; found &= found - 1)
        if (hit(i + (unsigned)__builtin_ctzll(found))) return hit;
    }
    for (; i + span + 16 <= len; i += 16) {
      find_mask_t found = find_vec_mask16(find_vec_pair(s + i, span, first_v, last_v));
      for (; found; found &= found - 1)
        if (hit(i + ((unsigned)__builtin_ctzll(found) >> FindMaskShift))) return hit;
    }
    if (i + span >= len) return hit;
    size_t tail = len - span - 16;
    find_mask_t found = find_vec_mask16(find_vec_pair(s + tail, span, first_v, last_v));
    for (; found; found &= found - 1) {
      size_t at = tail + ((unsigned)__builtin_ctzll(found) >> FindMaskShift);
      if (at >= i && hit(at)) return hit;
    }
    return hit;
  }
#endif

  if (span == 0) {
    for (;; i++) {
      while (i < len && s[i] != first) i++;
      if (i >= len || hit(i)) return hit;
    }
  }
  if (len <= span) return hit;
  for (size_t end = len - span;; i++) {
    while (i < end && (s[i] != first || s[i + span] != last)) i++;
    if (i >= end || hit(i)) return hit;
  }
}

struct FirstHit {
  const unsigned char *s, *needle;
  size_t needle_len;
  const unsigned char *result;

  __attribute__((always_inline)) bool operator()(size_t at) {
    if (!find_bytes_equal(s + at, needle, needle_len)) return false;
    result = s + at;
    return true;
  }
};

struct LongHit {
  static constexpr size_t Prefix = ANT_REGEXP_LITERAL_MAX;
  static constexpr size_t CreditPerByte = 8;

  const unsigned char *s, *needle;
  size_t needle_len, compared, credit;
  const unsigned char *result;
  size_t stopped_at;
  bool stopped;

  __attribute__((always_inline)) bool operator()(size_t at) {
    if (compared > credit + at * CreditPerByte) {
      stopped_at = at;
      stopped = true;
      return true;
    }
    compared += Prefix;
    if (!find_bytes_equal(s + at, needle, Prefix)) return false;
    compared += needle_len - Prefix;
    if (memcmp(s + at + Prefix, needle + Prefix, needle_len - Prefix) != 0) return false;
    result = s + at;
    return true;
  }
};

struct SpanHits {
  const unsigned char *s, *needle;
  size_t needle_len, next, count, capacity;
  size_t *spans;

  __attribute__((always_inline)) bool operator()(size_t at) {
    if (at < next || !find_bytes_equal(s + at, needle, needle_len)) return false;
    next = at + needle_len;
    spans[count * 2] = at;
    spans[count * 2 + 1] = next;
    return ++count == capacity;
  }
};

static inline const char *find_bytes_pair(
  const unsigned char *s, size_t len, const unsigned char *needle, size_t needle_len
) {
  FirstHit hit = find_candidates(s, len, needle, needle_len, 0, FirstHit{ s, needle, needle_len, nullptr });
  return (const char *)hit.result;
}

static __attribute__((noinline)) const char *find_bytes_far(
  const char *haystack, size_t haystack_len, const char *needle, size_t needle_len
) {
  size_t span = needle_len - 1;
  const char *last = static_cast<const char *>(memchr(haystack + span, (unsigned char)needle[span], haystack_len - span));
  if (!last) return nullptr;
  size_t skip = (size_t)(last - haystack) - span;
  return find_bytes_pair(
    (const unsigned char *)haystack + skip, haystack_len - skip, (const unsigned char *)needle, needle_len
  );
}

static __attribute__((noinline)) const char *find_bytes_long(
  const char *haystack, size_t haystack_len, const char *needle, size_t needle_len
) {
  LongHit hit = find_candidates(
    (const unsigned char *)haystack, haystack_len, (const unsigned char *)needle, needle_len, 0,
    LongHit{ (const unsigned char *)haystack, (const unsigned char *)needle, needle_len, 0, 1024 + needle_len * 4, nullptr, 0, false }
  );
  if (hit.stopped)
    return find_bytes_repetitive(haystack + hit.stopped_at, haystack_len - hit.stopped_at, needle, needle_len);
  return (const char *)hit.result;
}

const char *Ant_RegExp_Find(const char *haystack, size_t haystack_len, const char *needle, size_t needle_len) {
  if (needle_len == 0 || needle_len > haystack_len) return nullptr;
  if (needle_len == 1) return static_cast<const char *>(memchr(haystack, (unsigned char)needle[0], haystack_len));
  if (needle_len > ANT_REGEXP_LITERAL_MAX) return find_bytes_long(haystack, haystack_len, needle, needle_len);
  if (haystack_len >= FindSkipMin) return find_bytes_far(haystack, haystack_len, needle, needle_len);
  return find_bytes_pair(
    (const unsigned char *)haystack, haystack_len, (const unsigned char *)needle, needle_len
  );
}

[[gnu::always_inline]] size_t Ant_RegExp_FindSpans(
  const char *haystack, size_t haystack_len, const char *needle, size_t needle_len,
  size_t *cursor, size_t *spans, size_t capacity
) {
  const unsigned char *s = (const unsigned char *)haystack, *n = (const unsigned char *)needle;
  if (needle_len > haystack_len) return 0;
  SpanHits hits = find_candidates(s, haystack_len, n, needle_len, *cursor, SpanHits{ s, n, needle_len, *cursor, 0, capacity, spans });
  *cursor = hits.next;
  return hits.count;
}
