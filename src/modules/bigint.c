#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "ant.h"
#include "cfunc.h"
#include "ascii.h"
#include "internal.h"
#include "errors.h"
#include "gc/roots.h"
#include "numbers.h"
#include "index.h"
#include "modules/intl.h"

static constexpr size_t BIGINT_LIMB_SIZE = 32;
static constexpr size_t BIGINT_DOUBLE_PRECISION = DBL_MANT_DIG;

static constexpr uint64_t BIGINT_BASE = UINT64_C(0x100000000);
static constexpr size_t BIGINT_MAX_BITS = (size_t)1 << 30;
static constexpr size_t BIGINT_MAX_LIMBS = BIGINT_MAX_BITS / BIGINT_LIMB_SIZE;

static const char bigint_digits[] = "0123456789abcdefghijklmnopqrstuvwxyz";

typedef struct {
  uint8_t sign;
  uint8_t pad[3];
  uint32_t limb_count;
  uint32_t limbs[];
} bigint_payload_t;

static uint32_t *limb_alloc(size_t count) {
  if (count == 0) count = 1;
  return (uint32_t *)calloc(count, sizeof(uint32_t));
}

static uint32_t *limb_dup(const uint32_t *limbs, size_t count) {
  if (count == 0) count = 1;
  uint32_t *copy = limb_alloc(count);
  if (!copy) return NULL;
  if (limbs && count > 0) memcpy(copy, limbs, count * sizeof(uint32_t));
  return copy;
}

static void bigint_normalize_limbs(uint32_t *limbs, size_t *count) {
  while (*count > 1 && limbs[*count - 1] == 0) (*count)--;
}

static inline const bigint_payload_t *bigint_payload(ant_value_t v) {
  return (const bigint_payload_t *)vptr(v);
}

static inline bool limbs_is_zero(const uint32_t *limbs, size_t count) {
  return count == 1 && limbs[0] == 0;
}

bool bigint_is_negative(ant_t *js, ant_value_t v) {
  return bigint_payload(v)->sign == 1;
}

const uint32_t *bigint_limbs(ant_t *js, ant_value_t v, size_t *count) {
  const bigint_payload_t *payload = bigint_payload(v);
  size_t limb_count = payload->limb_count;
  
  if (limb_count == 0) limb_count = 1;
  if (count) *count = limb_count;
  
  return payload->limbs;
}

bool bigint_is_zero(ant_t *js, ant_value_t v) {
  size_t count = 0;
  const uint32_t *limbs = bigint_limbs(js, v, &count);
  return limbs_is_zero(limbs, count);
}

static ant_value_t bigint_too_big(ant_t *js) {
  return js_mkerr_typed(js, JS_ERR_RANGE, "Maximum BigInt size exceeded");
}

static ant_value_t bigint_alloc_payload_in(
  ant_t *js, size_t capacity, bigint_payload_t **payload_out, bool permanent
) {
  if (capacity == 0) capacity = 1;
  if (capacity > BIGINT_MAX_LIMBS + 2) return bigint_too_big(js);

  size_t payload_size = offsetof(bigint_payload_t, limbs) + capacity * sizeof(uint32_t);
  bigint_payload_t *payload = permanent
    ? js_permanent_alloc(js, payload_size, _Alignof(bigint_payload_t))
    : js_type_alloc(js, ANT_ALLOC_BIGINT, payload_size, _Alignof(bigint_payload_t));
  
  if (!payload) return js_mkerr(js, "oom");

  payload->sign = 0;
  payload->pad[0] = 0;
  payload->pad[1] = 0;
  payload->pad[2] = 0;
  payload->limb_count = (uint32_t)capacity;
  *payload_out = payload;
  
  return mkref(kTypeBigInt, payload);
}

static ant_value_t bigint_alloc_binary_payload(
  ant_t *js,
  ant_value_t a,
  ant_value_t b,
  size_t capacity,
  bigint_payload_t **payload_out
) {
  GC_ROOT_SCOPE(root_mark, js);
  if (!gc_push_root(js, &a) || !gc_push_root(js, &b)) return js_mkerr(js, "oom");

  ant_value_t out = bigint_alloc_payload_in(js, capacity, payload_out, false);
  
  return out;
}

static ant_value_t bigint_alloc_unary_payload(
  ant_t *js,
  ant_value_t value,
  size_t capacity,
  bigint_payload_t **payload_out
) {
  GC_ROOT_SCOPE(root_mark, js);
  if (!gc_push_root(js, &value)) return js_mkerr(js, "oom");

  ant_value_t out = bigint_alloc_payload_in(js, capacity, payload_out, false);
  
  return out;
}

static ant_value_t bigint_finish_payload(
  ant_value_t value,
  bigint_payload_t *payload,
  size_t count,
  bool negative
) {
  bigint_normalize_limbs(payload->limbs, &count);
  if (count == 1 && payload->limbs[0] == 0) negative = false;
  payload->sign = negative ? 1 : 0;
  payload->limb_count = (uint32_t)count;
  return value;
}

static size_t bigint_abs_bitlen_limbs(const uint32_t *limbs, size_t count) {
  while (count > 1 && limbs[count - 1] == 0) count--;
  if (count == 1 && limbs[0] == 0) return 0;

  uint32_t top = limbs[count - 1];
#if defined(__GNUC__) || defined(__clang__)
  unsigned lead = (unsigned)__builtin_clz(top);
#else
  unsigned lead = 0;
  while ((top & 0x80000000u) == 0) {
    top <<= 1;
    lead++;
  }
#endif
  return (count - 1) * BIGINT_LIMB_SIZE +
    (BIGINT_LIMB_SIZE - (size_t)lead);
}

static uint64_t bigint_extract_u64(const uint32_t *limbs, size_t count, size_t bit_offset) {
  size_t word = bit_offset / BIGINT_LIMB_SIZE;
  unsigned shift = (unsigned)(bit_offset % BIGINT_LIMB_SIZE);
  uint64_t value = (uint64_t)limbs[word] >> shift;

  if (word + 1 < count)
    value |= (uint64_t)limbs[word + 1] << (BIGINT_LIMB_SIZE - shift);
  if (shift != 0 && word + 2 < count)
    value |= (uint64_t)limbs[word + 2] << (64u - shift);
  return value;
}

static bool bigint_test_bit(const uint32_t *limbs, size_t count, size_t bit) {
  size_t word = bit / BIGINT_LIMB_SIZE;
  if (word >= count) return false;
  return ((limbs[word] >> (bit % BIGINT_LIMB_SIZE)) & 1u) != 0;
}

static bool bigint_any_bits_below(const uint32_t *limbs, size_t count, size_t bit_count) {
  size_t full_words = bit_count / BIGINT_LIMB_SIZE;
  for (size_t i = 0; i < full_words && i < count; i++) {
    if (limbs[i] != 0) return true;
  }

  unsigned remaining = (unsigned)(bit_count % BIGINT_LIMB_SIZE);
  if (remaining == 0 || full_words >= count) return false;
  
  uint32_t mask = (UINT32_C(1) << remaining) - 1u;
  return (limbs[full_words] & mask) != 0;
}

static bool bigint_should_round_up(
  const uint32_t *limbs, size_t count,
  size_t discarded_bits, uint64_t significand
) {
  size_t halfway_bit = discarded_bits - 1;
  if (!bigint_test_bit(limbs, count, halfway_bit)) return false;

  bool above_halfway = bigint_any_bits_below(limbs, count, halfway_bit);
  bool odd_significand = (significand & 1u) != 0;
  
  return above_halfway || odd_significand;
}

double bigint_to_double(ant_t *js, ant_value_t v) {
  size_t count;
  const uint32_t *limbs = bigint_limbs(js, v, &count);
  
  size_t bit_length = bigint_abs_bitlen_limbs(limbs, count);
  if (bit_length == 0) return 0.0;

  size_t discarded_bits = 
    bit_length > BIGINT_DOUBLE_PRECISION
    ? bit_length - BIGINT_DOUBLE_PRECISION : 0;
    
  uint64_t significand = bigint_extract_u64(limbs, count, discarded_bits);
  if (discarded_bits != 0 && bigint_should_round_up(limbs, count, discarded_bits, significand)) {
    significand++;
    if (significand == (UINT64_C(1) << BIGINT_DOUBLE_PRECISION)) {
      significand >>= 1;
      bit_length++;
    }
  }

  double result;
  if (bit_length <= BIGINT_DOUBLE_PRECISION) result = (double)significand;
  else if (bit_length > DBL_MAX_EXP) result = HUGE_VAL; else result = ldexp(
    (double)significand,
    (int)(bit_length - BIGINT_DOUBLE_PRECISION)
  );
  
  return bigint_is_negative(js, v) ? -result : result;
}

static ant_value_t js_mkbigint_limbs_in(
  ant_t *js, const uint32_t *limbs,
  size_t count, bool negative, bool permanent
) {
  uint32_t zero = 0;

  if (!limbs || count == 0) {
    limbs = &zero;
    count = 1;
  }

  while (count > 1 && limbs[count - 1] == 0) count--;

  bigint_payload_t *payload = NULL;
  ant_value_t out = bigint_alloc_payload_in(js, count, &payload, permanent);
  if (is_err(out)) return out;

  memcpy(payload->limbs, limbs, count * sizeof(uint32_t));
  return bigint_finish_payload(out, payload, count, negative);
}

ant_value_t bigint_from_limbs(
  ant_t *js, const uint32_t *limbs, size_t count, bool negative
) {
  return js_mkbigint_limbs_in(js, limbs, count, negative, false);
}

ant_value_t bigint_from_uint64(ant_t *js, uint64_t value) {
  uint32_t limbs[2] = {
    (uint32_t)(value & 0xffffffffu),
    (uint32_t)(value >> 32)
  };

  size_t count = limbs[1] == 0 ? 1 : 2;
  return bigint_from_limbs(js, limbs, count, false);
}

ant_value_t bigint_from_int64(ant_t *js, int64_t value) {
  uint64_t magnitude = value < 0
    ? (uint64_t)(-(value + 1)) + 1
    : (uint64_t)value;
  
  uint32_t limbs[2] = {
    (uint32_t)(magnitude & 0xffffffffu),
    (uint32_t)(magnitude >> 32)
  };

  size_t count = limbs[1] == 0 ? 1 : 2;
  return bigint_from_limbs(js, limbs, count, value < 0);
}

ant_value_t bigint_from_integral_double(ant_t *js, double value) {
  #define DOUBLE_LIMB_CAP 33
  
  uint64_t bits, mantissa;
  uint32_t limbs[DOUBLE_LIMB_CAP] = {0};
  uint32_t exp_bits;
  
  int exp, shift;
  bool negative;

  if (!isfinite(value) || floor(value) != value)
    return js_mkerr(js, "Cannot convert non-integral double to BigInt");

  negative = signbit(value);
  if (value == 0) return bigint_from_uint64(js, 0);

  memcpy(&bits, &value, sizeof(bits));
  exp_bits = (uint32_t)((bits >> 52) & 0x7ffu);
  if (exp_bits == 0) return bigint_from_uint64(js, 0);

  mantissa = (bits & 0x000fffffffffffffull) | (1ull << 52);
  exp = (int)exp_bits - 1023;

  if (exp < 52) {
    uint64_t magnitude = mantissa >> (52 - exp);
    return bigint_from_limbs(
      js, (uint32_t[]){ (uint32_t)(magnitude & 0xffffffffu), (uint32_t)(magnitude >> 32) },
      magnitude > UINT32_MAX ? 2 : 1, negative
    );
  }

  shift = exp - 52;
  size_t word_shift = (size_t)shift / 32;
  unsigned bit_shift = (unsigned)shift % 32;
  
  uint32_t parts[2] = {
    (uint32_t)(mantissa & 0xffffffffu),
    (uint32_t)(mantissa >> 32)
  };

  for (size_t i = 0; i < 2; i++) {
    if (parts[i] == 0) continue;
    size_t dst = word_shift + i;
    if (dst >= DOUBLE_LIMB_CAP) return js_mkerr(js, "BigInt is too large");
    limbs[dst] |= parts[i] << bit_shift;
    if (bit_shift != 0) {
      if (dst + 1 >= DOUBLE_LIMB_CAP) return js_mkerr(js, "BigInt is too large");
      limbs[dst + 1] |= parts[i] >> (32u - bit_shift);
    }
  }

  size_t count = DOUBLE_LIMB_CAP;
  bigint_normalize_limbs(limbs, &count);
  
  return bigint_from_limbs(js, limbs, count, negative);
}

static uint64_t bigint_low_u64(ant_t *js, ant_value_t value) {
  size_t count = 0;
  const uint32_t *limbs = bigint_limbs(js, value, &count);
  uint64_t out = count > 0 ? (uint64_t)limbs[0] : 0;
  if (count > 1) out |= ((uint64_t)limbs[1] << 32);
  return out;
}

bool bigint_to_uint64_wrapping(ant_t *js, ant_value_t value, uint64_t *out) {
  if (!out || vtype(value) != kTypeBigInt) return false;
  uint64_t low = bigint_low_u64(js, value);
  *out = bigint_is_negative(js, value) ? (uint64_t)(0 - low) : low;
  return true;
}

bool bigint_to_int64_wrapping(ant_t *js, ant_value_t value, int64_t *out) {
  if (!out) return false;
  uint64_t bits = 0;
  if (!bigint_to_uint64_wrapping(js, value, &bits)) return false;
  *out = (int64_t)bits;
  return true;
}

static bool bigint_parse_abs_u64(ant_t *js, ant_value_t value, uint64_t *out) {
  size_t count = 0;
  const uint32_t *limbs = bigint_limbs(js, value, &count);

  if (count > 2) return false;
  uint64_t acc = limbs[0];
  
  if (count == 2) acc |= ((uint64_t)limbs[1] << 32);
  *out = acc;
  
  return true;
}

static bool bigint_parse_u64(ant_t *js, ant_value_t value, uint64_t *out) {
  if (bigint_is_negative(js, value)) return false;
  return bigint_parse_abs_u64(js, value, out);
}

bool bigint_to_uint64_checked(ant_t *js, ant_value_t value, uint64_t *out) {
  return out && vtype(value) == kTypeBigInt && bigint_parse_u64(js, value, out);
}

bool bigint_to_int64_checked(ant_t *js, ant_value_t value, int64_t *out) {
  uint64_t magnitude;
  if (!out || vtype(value) != kTypeBigInt || !bigint_parse_abs_u64(js, value, &magnitude)) return false;
  
  bool negative = bigint_is_negative(js, value);
  if (magnitude > (uint64_t)INT64_MAX + (negative ? 1 : 0)) return false;
  *out = negative && magnitude ? -(int64_t)(magnitude - 1) - 1 : (int64_t)magnitude;
  
  return true;
}

static int bigint_cmp_abs_limbs(const uint32_t *a, size_t alen, const uint32_t *b, size_t blen) {
  while (alen > 1 && a[alen - 1] == 0) alen--;
  while (blen > 1 && b[blen - 1] == 0) blen--;

  if (alen != blen) return alen > blen ? 1 : -1;

  for (size_t i = alen; i-- > 0;) {
    if (a[i] != b[i]) return a[i] > b[i] ? 1 : -1;
  }

  return 0;
}

static size_t bigint_add_abs_limbs(
  const uint32_t *a,
  size_t alen,
  const uint32_t *b,
  size_t blen,
  uint32_t *result
) {
  size_t maxlen = alen > blen ? alen : blen;

  uint64_t carry = 0;
  for (size_t i = 0; i < maxlen; i++) {
    uint64_t da = i < alen ? a[i] : 0;
    uint64_t db = i < blen ? b[i] : 0;
    uint64_t sum = da + db + carry;
    result[i] = (uint32_t)sum;
    carry = sum >> 32;
  }

  result[maxlen] = (uint32_t)carry;
  return maxlen + (carry ? 1 : 0);
}

static size_t bigint_add_u32_inplace(
  uint32_t *result,
  size_t count,
  size_t capacity,
  uint32_t value
) {
  uint64_t carry = value;
  size_t i = 0;

  while (carry != 0 && i < count) {
    uint64_t sum = (uint64_t)result[i] + carry;
    result[i] = (uint32_t)sum;
    carry = sum >> 32;
    i++;
  }

  if (carry != 0 && count < capacity) result[count++] = (uint32_t)carry;
  bigint_normalize_limbs(result, &count);
  return count;
}

static size_t bigint_sub_abs_limbs(
  const uint32_t *a,
  size_t alen,
  const uint32_t *b,
  size_t blen,
  uint32_t *result
) {
  uint64_t borrow = 0;

  for (size_t i = 0; i < alen; i++) {
    uint64_t da = a[i];
    uint64_t db = i < blen ? b[i] : 0;
    uint64_t subtrahend = db + borrow;

    if (da < subtrahend) {
      result[i] = (uint32_t)(BIGINT_BASE + da - subtrahend);
      borrow = 1;
    } else {
      result[i] = (uint32_t)(da - subtrahend);
      borrow = 0;
    }
  }

  return alen;
}

static inline uint64_t limbs_load_pair(const uint32_t *limbs, size_t count, size_t pair) {
  uint64_t low = limbs[pair * 2];
  return pair * 2 + 1 < count ? low | (uint64_t)limbs[pair * 2 + 1] << 32 : low;
}

static inline void limbs_store_pair(uint32_t *limbs, size_t pair, uint64_t value) {
  limbs[pair * 2] = (uint32_t)value;
  limbs[pair * 2 + 1] = (uint32_t)(value >> 32);
}

static inline size_t bigint_mul_capacity(size_t alen, size_t blen) {
  return ((alen + 1) / 2 + (blen + 1) / 2) * 2;
}

static size_t bigint_mul_abs_limbs(
  const uint32_t *a, size_t alen, const uint32_t *b, size_t blen, uint32_t *result
) {
  size_t capacity = bigint_mul_capacity(alen, blen);
  size_t apairs = (alen + 1) / 2, bpairs = (blen + 1) / 2;
  memset(result, 0, capacity * sizeof(uint32_t));

  for (size_t i = 0; i < apairs; i++) {
    uint64_t factor = limbs_load_pair(a, alen, i), carry = 0;

    for (size_t j = 0; j < bpairs; j++) {
      unsigned __int128 sum = (unsigned __int128)factor * limbs_load_pair(b, blen, j);
      sum += limbs_load_pair(result, capacity, i + j);
      sum += carry;
      limbs_store_pair(result, i + j, (uint64_t)sum);
      carry = (uint64_t)(sum >> 64);
    }

    limbs_store_pair(result, i + bpairs, carry);
  }

  return capacity;
}

static size_t bigint_shift_left_abs(
  const uint32_t *limbs,
  size_t count,
  uint64_t shift,
  uint32_t *out
) {
  size_t limb_shift = (size_t)(shift >> 5);
  unsigned bit_shift = (unsigned)(shift & 31u);

  size_t out_count = count + limb_shift + 1;
  memset(out, 0, out_count * sizeof(uint32_t));

  if (bit_shift == 0) {
    memcpy(out + limb_shift, limbs, count * sizeof(uint32_t));
    out_count = count + limb_shift;
    bigint_normalize_limbs(out, &out_count);
    return out_count;
  }

  uint32_t carry = 0;
  for (size_t i = 0; i < count; i++) {
    uint64_t cur = ((uint64_t)limbs[i] << bit_shift) | carry;
    out[i + limb_shift] = (uint32_t)cur;
    carry = (uint32_t)(cur >> 32);
  }

  out[count + limb_shift] = carry;
  bigint_normalize_limbs(out, &out_count);
  return out_count;
}

static size_t bigint_shift_right_abs(
  const uint32_t *limbs,
  size_t count,
  uint64_t shift,
  uint32_t *out,
  bool *truncated
) {
  size_t limb_shift = (size_t)(shift >> 5);
  unsigned bit_shift = (unsigned)(shift & 31u);

  bool lost = false;

  if (limb_shift >= count) {
    for (size_t i = 0; i < count; i++) {
      if (limbs[i] != 0) { lost = true; break; }
    }

    out[0] = 0;
    if (truncated) *truncated = lost;
    return 1;
  }

  for (size_t i = 0; i < limb_shift; i++) {
    if (limbs[i] != 0) { lost = true; break; }
  }

  size_t out_count = count - limb_shift;

  if (bit_shift == 0) {
    memcpy(out, limbs + limb_shift, out_count * sizeof(uint32_t));
  } else {
    uint32_t carry = 0;
    uint32_t mask = (1u << bit_shift) - 1u;

    for (size_t src = count; src-- > limb_shift;) {
      uint32_t cur = limbs[src];
      size_t dst = src - limb_shift;
      out[dst] = (cur >> bit_shift) | (carry << (32u - bit_shift));
      carry = cur & mask;
    }

    if ((limbs[limb_shift] & mask) != 0) lost = true;
  }

  bigint_normalize_limbs(out, &out_count);
  if (truncated) *truncated = lost;
  return out_count;
}

static inline __attribute__((always_inline)) uint32_t bigint_div_small_inplace(uint32_t *limbs, size_t count, uint32_t divisor) {
  uint64_t rem = 0;

  for (size_t i = count; i-- > 0;) {
    uint64_t cur = (rem << 32) | limbs[i];
    limbs[i] = (uint32_t)(cur / divisor);
    rem = cur % divisor;
  }

  return (uint32_t)rem;
}

static uint32_t bigint_twos_complement_limb(
  const uint32_t *limbs,
  size_t count,
  bool negative,
  size_t index,
  uint64_t *carry
) {
  uint32_t limb = index < count ? limbs[index] : 0;
  if (!negative) return limb;
  uint64_t cur = (uint64_t)(~limb) + *carry;
  *carry = cur >> 32;
  return (uint32_t)cur;
}

static size_t bigint_twos_complement_to_magnitude(
  uint32_t *limbs,
  size_t width,
  bool *negative_out
) {
  if (width == 0) width = 1;

  bool negative = (limbs[width - 1] & 0x80000000u) != 0;

  if (negative) {
    uint64_t carry = 1;
    for (size_t i = 0; i < width; i++) {
      uint64_t cur = (uint64_t)(~limbs[i]) + carry;
      limbs[i] = (uint32_t)cur;
      carry = cur >> 32;
    }
  }

  bigint_normalize_limbs(limbs, &width);
  if (width == 1 && limbs[0] == 0) negative = false;

  if (negative_out) *negative_out = negative;
  return width;
}

typedef enum {
  BIGINT_BAND = 0,
  BIGINT_BOR,
  BIGINT_BXOR
} bigint_bitop_t;

static ant_value_t bigint_bitwise_binary(ant_t *js, ant_value_t a, ant_value_t b, bigint_bitop_t op) {
  bool aneg = bigint_is_negative(js, a);
  bool bneg = bigint_is_negative(js, b);

  size_t alen = 0, blen = 0;
  const uint32_t *ad = bigint_limbs(js, a, &alen);
  const uint32_t *bd = bigint_limbs(js, b, &blen);

  size_t abit = bigint_abs_bitlen_limbs(ad, alen);
  size_t bbit = bigint_abs_bitlen_limbs(bd, blen);
  size_t width_bits = (abit > bbit ? abit : bbit) + 1;
  size_t width = (width_bits + 31u) / 32u;
  if (width == 0) width = 1;

  uint32_t stack_limbs[BIGINT_LIMB_SIZE];
  bigint_payload_t *payload = NULL;
  ant_value_t out = Ant_Value_Undefined;
  uint32_t *result = stack_limbs;

  if (width > BIGINT_LIMB_SIZE) {
    out = bigint_alloc_binary_payload(js, a, b, width, &payload);
    if (is_err(out)) return out;
    result = payload->limbs;
    ad = bigint_limbs(js, a, &alen);
    bd = bigint_limbs(js, b, &blen);
  }

  uint64_t acarry = 1;
  uint64_t bcarry = 1;
  
  for (size_t i = 0; i < width; i++) {
    uint32_t at = bigint_twos_complement_limb(ad, alen, aneg, i, &acarry);
    uint32_t bt = bigint_twos_complement_limb(bd, blen, bneg, i, &bcarry);
    switch (op) {
      case BIGINT_BAND: result[i] = at & bt; break;
      case BIGINT_BOR:  result[i] = at | bt; break;
      case BIGINT_BXOR: result[i] = at ^ bt; break;
    }
  }

  bool negative = false;
  size_t count = bigint_twos_complement_to_magnitude(result, width, &negative);
  
  return payload
    ? bigint_finish_payload(out, payload, count, negative)
    : bigint_from_limbs(js, result, count, negative);
}

ant_value_t bigint_bitand(ant_t *js, ant_value_t a, ant_value_t b) {
  return bigint_bitwise_binary(js, a, b, BIGINT_BAND);
}

ant_value_t bigint_bitor(ant_t *js, ant_value_t a, ant_value_t b) {
  return bigint_bitwise_binary(js, a, b, BIGINT_BOR);
}

ant_value_t bigint_bitxor(ant_t *js, ant_value_t a, ant_value_t b) {
  return bigint_bitwise_binary(js, a, b, BIGINT_BXOR);
}

ant_value_t bigint_bitnot(ant_t *js, ant_value_t value) {
  bool neg = bigint_is_negative(js, value);
  size_t count = 0;
  const uint32_t *limbs = bigint_limbs(js, value, &count);

  size_t bits = bigint_abs_bitlen_limbs(limbs, count);
  size_t width_bits = bits + 1;
  size_t width = (width_bits + 31u) / 32u;
  if (width == 0) width = 1;

  uint32_t stack_limbs[BIGINT_LIMB_SIZE];
  bigint_payload_t *payload = NULL;
  ant_value_t out = Ant_Value_Undefined;
  uint32_t *result = stack_limbs;

  if (width > BIGINT_LIMB_SIZE) {
    out = bigint_alloc_unary_payload(js, value, width, &payload);
    if (is_err(out)) return out;
    result = payload->limbs;
    limbs = bigint_limbs(js, value, &count);
  }

  uint64_t carry = 1;
  for (size_t i = 0; i < width; i++)
    result[i] = ~bigint_twos_complement_limb(limbs, count, neg, i, &carry);

  bool out_neg = false;
  size_t out_count = bigint_twos_complement_to_magnitude(result, width, &out_neg);
  
  return payload
    ? bigint_finish_payload(out, payload, out_count, out_neg)
    : bigint_from_limbs(js, result, out_count, out_neg);
}

static inline unsigned clz32_nonzero(uint32_t v) {
#if defined(__GNUC__) || defined(__clang__)
  return (unsigned)__builtin_clz(v);
#else
  unsigned n = 0;
  while ((v & 0x80000000u) == 0) {
    v <<= 1;
    n++;
  }
  return n;
#endif
}

static bool bigint_divmod_abs_limbs(
  const uint32_t *num,
  size_t num_count,
  const uint32_t *den,
  size_t den_count,
  uint32_t **q_out,
  size_t *q_count_out,
  uint32_t **r_out,
  size_t *r_count_out
) {
  if (den_count == 1 && den[0] == 0) return false;

  int cmp = bigint_cmp_abs_limbs(num, num_count, den, den_count);
  if (cmp < 0) {
    if (q_out) {
      uint32_t *q = limb_alloc(1);
      if (!q) return false;
      q[0] = 0;
      *q_out = q;
      if (q_count_out) *q_count_out = 1;
    }

    if (r_out) {
      uint32_t *r = limb_dup(num, num_count);
      if (!r) {
        if (q_out && *q_out) {
          free(*q_out);
          *q_out = NULL;
        }
        return false;
      }
      size_t rcount = num_count;
      bigint_normalize_limbs(r, &rcount);
      *r_out = r;
      if (r_count_out) *r_count_out = rcount;
    }

    return true;
  }

  if (den_count == 1) {
    uint32_t divisor = den[0];
    uint32_t *q = limb_dup(num, num_count);
    if (!q) return false;

    uint64_t rem = 0;
    for (size_t i = num_count; i-- > 0;) {
      uint64_t cur = (rem << 32) | q[i];
      q[i] = (uint32_t)(cur / divisor);
      rem = cur % divisor;
    }

    size_t qcount = num_count;
    bigint_normalize_limbs(q, &qcount);

    if (q_out) {
      *q_out = q;
      if (q_count_out) *q_count_out = qcount;
    } else free(q);

    if (r_out) {
      uint32_t *r = limb_alloc(1);
      if (!r) {
        if (q_out && *q_out) {
          free(*q_out);
          *q_out = NULL;
        }
        return false;
      }
      r[0] = (uint32_t)rem;
      *r_out = r;
      if (r_count_out) *r_count_out = 1;
    }

    return true;
  }

  size_t m = num_count - den_count;
  uint32_t *vn = limb_alloc(den_count);
  uint32_t *un = limb_alloc(num_count + 1);
  uint32_t *q = limb_alloc(m + 1);

  if (!vn || !un || !q) {
    free(vn);
    free(un);
    free(q);
    return false;
  }

  unsigned shift = clz32_nonzero(den[den_count - 1]);

  if (shift == 0) {
    memcpy(vn, den, den_count * sizeof(uint32_t));
    memcpy(un, num, num_count * sizeof(uint32_t));
    un[num_count] = 0;
  } else {
    uint32_t carry = 0;
    for (size_t i = 0; i < den_count; i++) {
      uint64_t cur = ((uint64_t)den[i] << shift) | carry;
      vn[i] = (uint32_t)cur;
      carry = (uint32_t)(cur >> 32);
    }

    carry = 0;
    for (size_t i = 0; i < num_count; i++) {
      uint64_t cur = ((uint64_t)num[i] << shift) | carry;
      un[i] = (uint32_t)cur;
      carry = (uint32_t)(cur >> 32);
    }
    un[num_count] = carry;
  }

  for (size_t j = m + 1; j-- > 0;) {
    uint64_t numerator = ((uint64_t)un[j + den_count] << 32) | un[j + den_count - 1];
    uint64_t qhat = numerator / vn[den_count - 1];
    uint64_t rhat = numerator % vn[den_count - 1];

    if (qhat >= BIGINT_BASE) {
      qhat = BIGINT_BASE - 1;
      rhat = numerator - qhat * vn[den_count - 1];
    }

    if (den_count > 1) while (rhat < BIGINT_BASE && qhat * (uint64_t)vn[den_count - 2] > ((rhat << 32) | un[j + den_count - 2])) {
      qhat--;
      rhat += vn[den_count - 1];
    }

    uint64_t k = 0;
    for (size_t i = 0; i < den_count; i++) {
      uint64_t p = qhat * (uint64_t)vn[i] + k;
      k = p >> 32;
      uint32_t plow = (uint32_t)p;

      if (un[j + i] < plow) {
        un[j + i] = (uint32_t)((uint64_t)un[j + i] + BIGINT_BASE - plow);
        k += 1;
      } else {
        un[j + i] -= plow;
      }
    }

    bool borrow = un[j + den_count] < k;
    un[j + den_count] = (uint32_t)(un[j + den_count] - k);

    if (borrow) {
      qhat--;
      uint64_t carry = 0;
      for (size_t i = 0; i < den_count; i++) {
        uint64_t sum = (uint64_t)un[j + i] + vn[i] + carry;
        un[j + i] = (uint32_t)sum;
        carry = sum >> 32;
      }
      un[j + den_count] = (uint32_t)((uint64_t)un[j + den_count] + carry);
    }

    q[j] = (uint32_t)qhat;
  }

  size_t qcount = m + 1;
  bigint_normalize_limbs(q, &qcount);

  if (q_out) {
    *q_out = q;
    if (q_count_out) *q_count_out = qcount;
  } else free(q);

  if (r_out) {
    uint32_t *r = limb_alloc(den_count);
    if (!r) {
      free(vn);
      free(un);
      if (q_out && *q_out) {
        free(*q_out);
        *q_out = NULL;
      }
      return false;
    }

    if (shift == 0) {
      memcpy(r, un, den_count * sizeof(uint32_t));
    } else {
      uint32_t carry = 0;
      for (size_t i = den_count; i-- > 0;) {
        uint32_t cur = un[i];
        r[i] = (cur >> shift) | (carry << (32u - shift));
        carry = cur & ((1u << shift) - 1u);
      }
    }

    size_t rcount = den_count;
    bigint_normalize_limbs(r, &rcount);
    *r_out = r;
    if (r_count_out) *r_count_out = rcount;
  }

  free(vn);
  free(un);
  return true;
}

static size_t limbs_parse_bits(uint32_t *limbs, const char *digits, size_t len, unsigned digit_bits) {
  uint64_t pending = 0;
  unsigned pending_bits = 0;
  size_t count = 0;

  for (size_t i = len; i-- > 0;) {
    if (digits[i] == '_') continue;
    pending |= (uint64_t)ant_ascii_hex_value((unsigned char)digits[i]) << pending_bits;
    pending_bits += digit_bits;
    
    if (pending_bits < BIGINT_LIMB_SIZE) continue;
    limbs[count++] = (uint32_t)pending;
    pending >>= BIGINT_LIMB_SIZE;
    pending_bits -= BIGINT_LIMB_SIZE;
  }

  limbs[count++] = (uint32_t)pending;
  return count;
}

static size_t limbs_parse_decimal(uint32_t *limbs, const char *digits, size_t len) {
  size_t count = 1;

  for (size_t i = 0; i < len;) {
    uint32_t factor = 1;
    uint64_t carry = 0;
    
    for (; i < len && factor < UINT32_C(1000000000); i++) {
      if (digits[i] == '_') continue;
      carry = carry * 10 + (uint64_t)(digits[i] - '0');
      factor *= 10;
    }

    for (size_t j = 0; j < count; j++) {
      carry += (uint64_t)limbs[j] * factor;
      limbs[j] = (uint32_t)carry;
      carry >>= 32;
    }
    if (carry) limbs[count++] = (uint32_t)carry;
  }

  return count;
}

static ant_value_t bigint_from_valid_digits(
  ant_t *js, const char *digits, size_t len,
  uint32_t base, bool negative, bool permanent
) {
  if (len > BIGINT_MAX_BITS) return bigint_too_big(js);
  unsigned digit_bits = base == 10 ? 0 : (unsigned)__builtin_ctz(base);
  size_t capacity = len / (digit_bits ? BIGINT_LIMB_SIZE / digit_bits : 9) + 2;
  
  uint32_t stack_limbs[BIGINT_LIMB_SIZE];
  uint32_t *limbs = capacity <= BIGINT_LIMB_SIZE ? stack_limbs : limb_alloc(capacity);
  if (!limbs) return js_mkerr(js, "oom");
  limbs[0] = 0;

  size_t count = digit_bits
    ? limbs_parse_bits(limbs, digits, len, digit_bits)
    : limbs_parse_decimal(limbs, digits, len);

  ant_value_t result = js_mkbigint_limbs_in(js, limbs, count, negative, permanent);
  if (limbs != stack_limbs) free(limbs);
  
  return result;
}

static ant_value_t bigint_from_string_digits(
  ant_t *js, const char *digits, size_t len,
  bool negative, bool allow_separators, bool permanent
) {
  if (!digits || len == 0) {
    uint32_t zero = 0;
    return js_mkbigint_limbs_in(js, &zero, 1, false, permanent);
  }

  uint32_t base = 10;
  size_t start = 0;

  if (len >= 2 && digits[0] == '0') {
    char p = (char)(digits[1] | 0x20);
    if (p == 'x') {
      base = 16;
      start = 2;
    } else if (p == 'o') {
      base = 8;
      start = 2;
    } else if (p == 'b') {
      base = 2;
      start = 2;
    }
  }

  if (start >= len) return js_mkerr(js, "Cannot convert string to BigInt");

  for (size_t i = start; i < len; i++) {
    bool separator = digits[i] == '_';
    int digit = separator ? -1 : ant_ascii_hex_value((unsigned char)digits[i]);
    
    bool valid = separator
      ? allow_separators && i > start && digits[i - 1] != '_' && i + 1 < len
      : digit >= 0 && (uint32_t)digit < base;
    if (!valid) return js_mkerr(js, "Cannot convert string to BigInt");
  }

  return bigint_from_valid_digits(js, digits + start, len - start, base, negative, permanent);
}

static size_t limbs_write_bits(const uint32_t *limbs, size_t count, unsigned digit_bits, char *end) {
  uint64_t pending = 0;
  unsigned pending_bits = 0;
  char *p = end;

  for (size_t i = 0; i < count; i++) {
    pending |= (uint64_t)limbs[i] << pending_bits;
    pending_bits += BIGINT_LIMB_SIZE;
    
    for (; pending_bits >= digit_bits; pending_bits -= digit_bits) {
      *--p = bigint_digits[pending & ((1u << digit_bits) - 1)];
      pending >>= digit_bits;
    }
  }

  if (pending) *--p = bigint_digits[pending];
  return (size_t)(end - p);
}

static size_t limbs_write_digits(uint32_t *limbs, size_t count, uint32_t radix, char *end) {
  uint32_t group = radix;
  unsigned group_digits = 1;
  for (; (uint64_t)group * radix <= UINT32_MAX; group_digits++) group *= radix;

  char *p = end;
  while (!limbs_is_zero(limbs, count)) {
    uint32_t rest = radix == 10
      ? bigint_div_small_inplace(limbs, count, UINT32_C(1000000000))
      : bigint_div_small_inplace(limbs, count, group);
    bigint_normalize_limbs(limbs, &count);
    
    for (unsigned i = 0; i < group_digits; i++, rest /= radix) *--p = bigint_digits[rest % radix];
  }

  return (size_t)(end - p);
}

static char *bigint_abs_to_string(const uint32_t *limbs, size_t count, uint32_t radix, size_t *out_len) {
  unsigned digit_bits = 31u - (unsigned)__builtin_clz(radix);
  bool whole_bits = (radix & (radix - 1)) == 0;
  
  size_t capacity = count * BIGINT_LIMB_SIZE / digit_bits + BIGINT_LIMB_SIZE;
  char *out = malloc(capacity + 1);
  uint32_t *rest = whole_bits ? NULL : limb_dup(limbs, count);
  
  if (!out || (!whole_bits && !rest)) {
    free(out);
    free(rest);
    return NULL;
  }

  size_t len = whole_bits
    ? limbs_write_bits(limbs, count, digit_bits, out + capacity)
    : limbs_write_digits(rest, count, radix, out + capacity);
  free(rest);

  const char *start = out + capacity - len;
  while (len > 1 && *start == '0') { start++; len--; }
  if (len == 0) out[len++] = '0';
  else memmove(out, start, len);
  
  out[len] = '\0';
  *out_len = len;
  return out;
}

ant_value_t js_mkbigint(ant_t *js, const char *digits, size_t len, bool negative) {
  return bigint_from_string_digits(js, digits, len, negative, true, false);
}

ant_value_t js_mkbigint_permanent(ant_t *js, const char *digits, size_t len, bool negative) {
  return bigint_from_string_digits(js, digits, len, negative, true, true);
}

ant_value_t bigint_add(ant_t *js, ant_value_t a, ant_value_t b) {
  bool aneg = bigint_is_negative(js, a);
  bool bneg = bigint_is_negative(js, b);

  size_t alen = 0, blen = 0;
  const uint32_t *ad = bigint_limbs(js, a, &alen);
  const uint32_t *bd = bigint_limbs(js, b, &blen);

  size_t capacity = 0;
  size_t rlen = 0;
  bool rneg = false;
  int cmp = 0;

  if (aneg == bneg) {
    capacity = (alen > blen ? alen : blen) + 1;
    rneg = aneg;
  } else {
    cmp = bigint_cmp_abs_limbs(ad, alen, bd, blen);
    if (cmp >= 0) {
      capacity = alen;
      rneg = aneg;
    } else {
      capacity = blen;
      rneg = bneg;
    }
  }

  uint32_t stack_limbs[BIGINT_LIMB_SIZE];
  bigint_payload_t *payload = NULL;
  ant_value_t out = Ant_Value_Undefined;
  uint32_t *result = stack_limbs;

  if (capacity > BIGINT_LIMB_SIZE) {
    out = bigint_alloc_binary_payload(js, a, b, capacity, &payload);
    if (is_err(out)) return out;
    result = payload->limbs;
    ad = bigint_limbs(js, a, &alen);
    bd = bigint_limbs(js, b, &blen);
  }

  if (aneg == bneg)
    rlen = bigint_add_abs_limbs(ad, alen, bd, blen, result);
  else if (cmp >= 0)
    rlen = bigint_sub_abs_limbs(ad, alen, bd, blen, result);
  else
    rlen = bigint_sub_abs_limbs(bd, blen, ad, alen, result);

  return payload
    ? bigint_finish_payload(out, payload, rlen, rneg)
    : bigint_from_limbs(js, result, rlen, rneg);
}

ant_value_t bigint_sub(ant_t *js, ant_value_t a, ant_value_t b) {
  bool aneg = bigint_is_negative(js, a);
  bool bneg = bigint_is_negative(js, b);

  size_t alen = 0, blen = 0;
  const uint32_t *ad = bigint_limbs(js, a, &alen);
  const uint32_t *bd = bigint_limbs(js, b, &blen);

  size_t capacity = 0;
  size_t rlen = 0;
  bool rneg = false;
  int cmp = 0;

  if (aneg != bneg) {
    capacity = (alen > blen ? alen : blen) + 1;
    rneg = aneg;
  } else {
    cmp = bigint_cmp_abs_limbs(ad, alen, bd, blen);
    if (cmp >= 0) {
      capacity = alen;
      rneg = aneg;
    } else {
      capacity = blen;
      rneg = !aneg;
    }
  }

  uint32_t stack_limbs[BIGINT_LIMB_SIZE];
  bigint_payload_t *payload = NULL;
  ant_value_t out = Ant_Value_Undefined;
  uint32_t *result = stack_limbs;

  if (capacity > BIGINT_LIMB_SIZE) {
    out = bigint_alloc_binary_payload(js, a, b, capacity, &payload);
    if (is_err(out)) return out;
    result = payload->limbs;
    ad = bigint_limbs(js, a, &alen);
    bd = bigint_limbs(js, b, &blen);
  }

  if (aneg != bneg)
    rlen = bigint_add_abs_limbs(ad, alen, bd, blen, result);
  else if (cmp >= 0)
    rlen = bigint_sub_abs_limbs(ad, alen, bd, blen, result);
  else
    rlen = bigint_sub_abs_limbs(bd, blen, ad, alen, result);

  return payload
    ? bigint_finish_payload(out, payload, rlen, rneg)
    : bigint_from_limbs(js, result, rlen, rneg);
}

ant_value_t bigint_mul(ant_t *js, ant_value_t a, ant_value_t b) {
  bool aneg = bigint_is_negative(js, a);
  bool bneg = bigint_is_negative(js, b);

  size_t alen = 0, blen = 0;
  const uint32_t *ad = bigint_limbs(js, a, &alen);
  const uint32_t *bd = bigint_limbs(js, b, &blen);

  if (alen <= 2 && blen <= 2) {
    unsigned __int128 product = (unsigned __int128)limbs_load_pair(ad, alen, 0) * limbs_load_pair(bd, blen, 0);
    uint32_t limbs[4];
    limbs_store_pair(limbs, 0, (uint64_t)product);
    limbs_store_pair(limbs, 1, (uint64_t)(product >> 64));
    return bigint_from_limbs(js, limbs, alen + blen, aneg != bneg);
  }

  if (
    alen + blen > BIGINT_MAX_LIMBS &&
    bigint_abs_bitlen_limbs(ad, alen) + bigint_abs_bitlen_limbs(bd, blen) > BIGINT_MAX_BITS + 1
  ) return bigint_too_big(js);

  size_t capacity = bigint_mul_capacity(alen, blen);
  uint32_t stack_limbs[BIGINT_LIMB_SIZE];
  bigint_payload_t *payload = NULL;
  ant_value_t out = Ant_Value_Undefined;
  uint32_t *result = stack_limbs;

  if (capacity > BIGINT_LIMB_SIZE) {
    out = bigint_alloc_binary_payload(js, a, b, capacity, &payload);
    if (is_err(out)) return out;
    result = payload->limbs;
    ad = bigint_limbs(js, a, &alen);
    bd = bigint_limbs(js, b, &blen);
  }

  size_t rlen = bigint_mul_abs_limbs(ad, alen, bd, blen, result);
  return payload
    ? bigint_finish_payload(out, payload, rlen, aneg != bneg)
    : bigint_from_limbs(js, result, rlen, aneg != bneg);
}

ant_value_t bigint_div(ant_t *js, ant_value_t a, ant_value_t b) {
  bool aneg = bigint_is_negative(js, a);
  bool bneg = bigint_is_negative(js, b);

  size_t alen = 0, blen = 0;
  const uint32_t *ad = bigint_limbs(js, a, &alen);
  const uint32_t *bd = bigint_limbs(js, b, &blen);

  if (blen == 1 && bd[0] == 0) return js_mkerr_typed(js, JS_ERR_RANGE, "Division by zero");

  uint32_t *quot = NULL;
  size_t qlen = 0;

  if (!bigint_divmod_abs_limbs(ad, alen, bd, blen, &quot, &qlen, NULL, NULL)) {
    return js_mkerr(js, "oom");
  }

  bool qneg = (aneg != bneg) && !(qlen == 1 && quot[0] == 0);
  ant_value_t out = bigint_from_limbs(js, quot, qlen, qneg);
  free(quot);
  
  return out;
}

ant_value_t bigint_mod(ant_t *js, ant_value_t a, ant_value_t b) {
  bool aneg = bigint_is_negative(js, a);

  size_t alen = 0, blen = 0;
  const uint32_t *ad = bigint_limbs(js, a, &alen);
  const uint32_t *bd = bigint_limbs(js, b, &blen);

  if (blen == 1 && bd[0] == 0) return js_mkerr_typed(js, JS_ERR_RANGE, "Division by zero");

  uint32_t *rem = NULL;
  size_t rlen = 0;

  if (!bigint_divmod_abs_limbs(ad, alen, bd, blen, NULL, NULL, &rem, &rlen)) return js_mkerr(js, "oom");

  bool rneg = aneg && !(rlen == 1 && rem[0] == 0);
  ant_value_t out = bigint_from_limbs(js, rem, rlen, rneg);
  free(rem);
  
  return out;
}

ant_value_t bigint_neg(ant_t *js, ant_value_t a) {
  size_t len = 0;
  const uint32_t *limbs = bigint_limbs(js, a, &len);
  bool neg = bigint_is_negative(js, a);

  bigint_payload_t *payload = NULL;
  ant_value_t out = bigint_alloc_unary_payload(js, a, len, &payload);
  if (is_err(out)) return out;

  limbs = bigint_limbs(js, a, &len);
  memcpy(payload->limbs, limbs, len * sizeof(uint32_t));
  return bigint_finish_payload(out, payload, len, !neg);
}

static ant_value_t bigint_shift_left(ant_t *js, ant_value_t value, uint64_t shift) {

  size_t count = 0;
  const uint32_t *limbs = bigint_limbs(js, value, &count);

  if (limbs_is_zero(limbs, count)) return value;

  if (shift > BIGINT_MAX_BITS || bigint_abs_bitlen_limbs(limbs, count) + shift > BIGINT_MAX_BITS) return bigint_too_big(js);
  size_t capacity = count + (size_t)(shift >> 5) + 1u;
  bool negative = bigint_is_negative(js, value);

  uint32_t stack_limbs[BIGINT_LIMB_SIZE];
  bigint_payload_t *payload = NULL;
  ant_value_t out = Ant_Value_Undefined;
  uint32_t *result = stack_limbs;

  if (capacity > BIGINT_LIMB_SIZE) {
    out = bigint_alloc_unary_payload(js, value, capacity, &payload);
    if (is_err(out)) return out;
    result = payload->limbs;
    limbs = bigint_limbs(js, value, &count);
  }

  size_t rlen = bigint_shift_left_abs(limbs, count, shift, result);
  return payload
    ? bigint_finish_payload(out, payload, rlen, negative)
    : bigint_from_limbs(js, result, rlen, negative);
}

static ant_value_t bigint_shift_right(ant_t *js, ant_value_t value, uint64_t shift) {

  size_t count = 0;
  const uint32_t *limbs = bigint_limbs(js, value, &count);

  if (limbs_is_zero(limbs, count)) return value;

  bool neg = bigint_is_negative(js, value);
  bool truncated = false;

  uint64_t limb_shift_u64 = shift >> 5;
  size_t capacity = limb_shift_u64 >= count
    ? 1u
    : count - (size_t)limb_shift_u64 + (neg ? 1u : 0u);

  uint32_t stack_limbs[BIGINT_LIMB_SIZE];
  bigint_payload_t *payload = NULL;
  ant_value_t out = Ant_Value_Undefined;
  uint32_t *result = stack_limbs;

  if (capacity > BIGINT_LIMB_SIZE) {
    out = bigint_alloc_unary_payload(js, value, capacity, &payload);
    if (is_err(out)) return out;
    result = payload->limbs;
    limbs = bigint_limbs(js, value, &count);
  }

  size_t qlen = bigint_shift_right_abs(limbs, count, shift, result, &truncated);
  if (neg && truncated)
    qlen = bigint_add_u32_inplace(result, qlen, capacity, 1);

  bool negative = neg && !limbs_is_zero(result, qlen);
  return payload
    ? bigint_finish_payload(out, payload, qlen, negative)
    : bigint_from_limbs(js, result, qlen, negative);
}

ant_value_t bigint_shift(ant_t *js, ant_value_t value, ant_value_t shift, bool left) {
  if (bigint_is_zero(js, shift)) return value;
  
  uint64_t bits;
  if (!bigint_parse_abs_u64(js, shift, &bits)) bits = UINT64_MAX;
  if (bigint_is_negative(js, shift)) left = !left;
  
  return left ? bigint_shift_left(js, value, bits) : bigint_shift_right(js, value, bits);
}

int bigint_compare(ant_t *js, ant_value_t a, ant_value_t b) {
  bool aneg = bigint_is_negative(js, a);
  bool bneg = bigint_is_negative(js, b);

  if (aneg && !bneg) return -1;
  if (!aneg && bneg) return 1;

  size_t alen = 0, blen = 0;
  const uint32_t *ad = bigint_limbs(js, a, &alen);
  const uint32_t *bd = bigint_limbs(js, b, &blen);

  int cmp = bigint_cmp_abs_limbs(ad, alen, bd, blen);
  return aneg ? -cmp : cmp;
}

size_t bigint_digits_len(ant_t *js, ant_value_t v) {
  size_t count = 0;
  const uint32_t *limbs = bigint_limbs(js, v, &count);

  size_t len = 0;
  char *digits = bigint_abs_to_string(limbs, count, 10, &len);
  if (!digits) return 0;

  free(digits);
  return len;
}

ant_value_t bigint_exp(ant_t *js, ant_value_t base, ant_value_t exp) {
  if (bigint_is_negative(js, exp)) return js_mkerr_typed(js, JS_ERR_RANGE, "Exponent must be non-negative");
  if (bigint_is_zero(js, exp)) return bigint_from_uint64(js, 1);

  size_t count = 0, exp_count = 0;
  const uint32_t *limbs = bigint_limbs(js, base, &count);
  size_t bits = bigint_abs_bitlen_limbs(limbs, count);
  bool odd = (bigint_limbs(js, exp, &exp_count)[0] & 1u) != 0;
  
  if (bits <= 1) return odd || bits == 0 ? base : bigint_from_uint64(js, 1);

  uint64_t rest;
  if (!bigint_parse_abs_u64(js, exp, &rest) || rest > BIGINT_MAX_BITS / (bits - 1)) return bigint_too_big(js);

  if (!bigint_any_bits_below(limbs, count, bits - 1)) {
    ant_value_t one = bigint_from_int64(js, odd && bigint_is_negative(js, base) ? -1 : 1);
    return is_err(one) ? one : bigint_shift_left(js, one, (bits - 1) * rest);
  }

  GC_ROOT_SCOPE(mark, js);
  ant_value_t result = Ant_Value_Undefined, power = base;
  GC_ROOT_PIN(js, result);
  GC_ROOT_PIN(js, power);

  for (;;) {
    if (rest & 1) result = vtype(result) == kTypeUndefined ? power : bigint_mul(js, result, power);
    if (is_err(result) || !(rest >>= 1)) return result;
    
    power = bigint_mul(js, power, power);
    if (is_err(power)) return power;
  }
}

size_t strbigint(ant_t *js, ant_value_t value, char *buf, size_t len) {
  bool neg = bigint_is_negative(js, value);

  size_t count = 0;
  const uint32_t *limbs = bigint_limbs(js, value, &count);

  size_t dlen = 0;
  char *digits = bigint_abs_to_string(limbs, count, 10, &dlen);
  if (!digits) return 0;

  size_t total = dlen + (neg ? 1 : 0);
  if (len == 0) {
    free(digits);
    return total;
  }

  size_t n = 0;

  if (neg && n < len - 1) buf[n] = '-';
  if (neg) n++;

  size_t avail = n < len ? len - n - 1 : 0;
  size_t copy_len = dlen < avail ? dlen : avail;
  if (copy_len > 0) memcpy(buf + n, digits, copy_len);

  size_t term = n + copy_len;
  if (term >= len) term = len - 1;
  buf[term] = '\0';

  free(digits);
  return total;
}

ant_value_t bigint_from_string_literal(ant_t *js, ant_value_t value) {
  ant_offset_t slen;
  const char *str = (const char *)(uintptr_t)vstr(js, value, &slen);
  size_t start = 0, end = (size_t)slen, n;

  while (start < end && (n = ant_js_trim_prefix_len(str + start, end - start))) start += n;
  while (end > start && (n = ant_js_trim_suffix_len(str + start, end - start))) end -= n;
  if (start == end) return bigint_from_uint64(js, 0);

  bool neg = false, sign = str[start] == '-' || str[start] == '+';
  if (sign) neg = str[start++] == '-';

  uint32_t base = 10;
  size_t digits = start;
  if (!sign && end - start > 2 && str[start] == '0') {
    char p = (char)(str[start + 1] | 0x20);
    base = p == 'x' ? 16 : p == 'o' ? 8 : p == 'b' ? 2 : 10;
    if (base != 10) digits += 2;
  }

  if (digits == end) return Ant_Value_Undefined;
  for (size_t i = digits; i < end; i++) {
    int digit = ant_ascii_hex_value((unsigned char)str[i]);
    if (digit < 0 || (uint32_t)digit >= base) return Ant_Value_Undefined;
  }

  return bigint_from_valid_digits(js, str + digits, end - digits, base, neg, false);
}

static ant_value_t bigint_string_syntax_error(ant_t *js, ant_value_t value) {
  ant_offset_t len;
  const char *str = (const char *)(uintptr_t)vstr(js, value, &len);
  return js_mkerr_typed(js, JS_ERR_SYNTAX, "Cannot convert %.*s to a BigInt", (int)len, str);
}

static ant_value_t bigint_from_primitive(ant_t *js, ant_value_t value) {
  switch (vtype(value)) {
    case kTypeBigInt: return value;
    case kTypeBool: return bigint_from_uint64(js, vdata(value) ? 1 : 0);
    case kTypeString: {
      ant_value_t parsed = bigint_from_string_literal(js, value);
      return vtype(parsed) == kTypeUndefined ? bigint_string_syntax_error(js, value) : parsed;
    }
    case kTypeNumber: return js_mkerr_typed(js, JS_ERR_TYPE, "Cannot convert a Number to a BigInt");
    case kTypeSymbol: return js_mkerr_typed(js, JS_ERR_TYPE, "Cannot convert a Symbol value to a BigInt");
    default: return js_mkerr_typed(js, JS_ERR_TYPE, "Cannot convert %s to a BigInt", typestr(vtype(value)));
  }
}

static ant_value_t bigint_to_primitive(ant_t *js, ant_value_t value) {
  if (!is_object_type(value) && vtype(value) != kTypeBuiltin) return value;
  return js_to_primitive(js, value, 2);
}

ant_value_t bigint_to_bigint(ant_t *js, ant_value_t value) {
  if (vtype(value) == kTypeBigInt) return value;
  ant_value_t prim = bigint_to_primitive(js, value);
  if (is_err(prim)) return prim;
  return bigint_from_primitive(js, prim);
}

ant_value_t bigint_from_value(ant_t *js, ant_value_t arg) {
  if (vtype(arg) == kTypeBigInt) return arg;
  ant_value_t prim = bigint_to_primitive(js, arg);
  if (is_err(prim)) return prim;
  if (vtype(prim) != kTypeNumber) return bigint_from_primitive(js, prim);

  double d = Ant_Value_AsNumberUnchecked(prim);
  if (!isfinite(d) || d != trunc(d))
    return js_mkerr_typed(js, JS_ERR_RANGE, "Cannot convert a non-integer Number to a BigInt");
  return bigint_from_integral_double(js, d);
}

static ant_value_t builtin_BigInt(ant_params_t) {
  if (vtype(call_new_target) != kTypeUndefined) return js_mkerr_typed(js, JS_ERR_TYPE, "BigInt is not a constructor");
  return bigint_from_value(js, nargs > 0 ? args[0] : Ant_Value_Undefined);
}

static ant_value_t bigint_wrap(ant_t *js, ant_value_t *args, int nargs, bool is_signed) {
  size_t bits = 0;
  ant_value_t status = js_to_index_fast(js, nargs > 0 ? args[0] : Ant_Value_Undefined, &bits);
  if (is_err(status)) return status;

  ant_value_t value = bigint_to_bigint(js, nargs > 1 ? args[1] : Ant_Value_Undefined);
  if (is_err(value)) return value;
  if (bits == 0) return bigint_from_uint64(js, 0);

  size_t count = 0;
  const uint32_t *limbs = bigint_limbs(js, value, &count);
  bool negative = bigint_is_negative(js, value);
  size_t used = bigint_abs_bitlen_limbs(limbs, count);
  
  if (is_signed ? used < bits : !negative && used <= bits) return value;
  if (bits > BIGINT_MAX_BITS) return bigint_too_big(js);

  size_t width = (bits + BIGINT_LIMB_SIZE - 1) / BIGINT_LIMB_SIZE;
  uint32_t stack_limbs[BIGINT_LIMB_SIZE];
  uint32_t *out = width <= BIGINT_LIMB_SIZE ? stack_limbs : limb_alloc(width);
  if (!out) return js_mkerr(js, "oom");

  uint64_t carry = 1;
  for (size_t i = 0; i < width; i++) out[i] = bigint_twos_complement_limb(limbs, count, negative, i, &carry);

  unsigned top_bits = (unsigned)(bits % BIGINT_LIMB_SIZE);
  if (top_bits) {
    uint32_t mask = (UINT32_C(1) << top_bits) - 1u;
    bool extend = is_signed && (out[width - 1] >> (top_bits - 1) & 1u);
    out[width - 1] = extend ? out[width - 1] | ~mask : out[width - 1] & mask;
  }

  negative = false;
  if (is_signed) width = bigint_twos_complement_to_magnitude(out, width, &negative);
  
  ant_value_t result = bigint_from_limbs(js, out, width, negative);
  if (out != stack_limbs) free(out);
  return result;
}

static ant_value_t builtin_BigInt_asIntN(ant_params_t) {
  return bigint_wrap(js, args, nargs, true);
}

static ant_value_t builtin_BigInt_asUintN(ant_params_t) {
  return bigint_wrap(js, args, nargs, false);
}

static ant_value_t bigint_this_value(ant_t *js, ant_value_t call_this, const char *method) {
  ant_value_t val = call_this;
  if (vtype(val) != kTypeBigInt) val = unwrap_primitive(js, val);
  if (vtype(val) == kTypeBigInt) return val;
  return js_mkerr_typed(js, JS_ERR_TYPE, "BigInt.prototype.%s requires that 'this' be a BigInt", method);
}

static ant_value_t bigint_radix_arg(ant_t *js, ant_value_t value, uint32_t *out) {
  if (vtype(value) == kTypeUndefined) {
    *out = 10;
    return Ant_Value_Undefined;
  }

  if (is_object_type(value) || vtype(value) == kTypeBuiltin) {
    value = js_to_primitive(js, value, 2);
    if (is_err(value)) return value;
  }

  if (vtype(value) == kTypeSymbol || vtype(value) == kTypeBigInt)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Cannot convert value to a number");

  double radix = js_to_number(js, value);
  radix = isnan(radix) ? 0 : trunc(radix);
  if (radix < 2 || radix > 36)
    return js_mkerr_typed(js, JS_ERR_RANGE, "toString() radix must be between 2 and 36");

  *out = (uint32_t)radix;
  return Ant_Value_Undefined;
}

static ant_value_t bigint_to_radix_string(ant_t *js, ant_value_t val, uint32_t radix, bool grouped) {
  bool neg = bigint_is_negative(js, val);
  size_t count = 0;
  const uint32_t *limbs = bigint_limbs(js, val, &count);

  size_t dlen = 0;
  char *digits = bigint_abs_to_string(limbs, count, radix, &dlen);
  if (!digits) return js_mkerr(js, "oom");

  size_t separators = grouped && dlen > 3 ? (dlen - 1) / 3 : 0;
  size_t out_len = (neg ? 1 : 0) + dlen + separators;
  char *full = (char *)malloc(out_len + 1);
  if (!full) {
    free(digits);
    return js_mkerr(js, "oom");
  }

  size_t pos = 0;
  if (neg) full[pos++] = '-';
  for (size_t i = 0; i < dlen; i++) {
    if (separators && i > 0 && (dlen - i) % 3 == 0) full[pos++] = ',';
    full[pos++] = digits[i];
  }
  full[pos] = '\0';

  ant_value_t out = js_mkstr(js, full, out_len);
  free(digits);
  free(full);
  return out;
}

static ant_value_t builtin_bigint_toString(ant_params_t) {
  ant_value_t val = bigint_this_value(js, call_this, "toString");
  if (is_err(val)) return val;

  uint32_t radix = 10;
  ant_value_t status = bigint_radix_arg(js, nargs > 0 ? args[0] : Ant_Value_Undefined, &radix);
  if (is_err(status)) return status;

  return bigint_to_radix_string(js, val, radix, false);
}

static ant_value_t builtin_bigint_toLocaleString(ant_params_t) {
  ant_value_t val = bigint_this_value(js, call_this, "toLocaleString");
  if (is_err(val)) return val;
#ifdef ANT_HAVE_INTL
  ant_value_t locales = nargs > 0 ? args[0] : Ant_Value_Undefined;
  ant_value_t options = nargs > 1 ? args[1] : Ant_Value_Undefined;
  if (!Ant_Intl_NumberFormatIsDefault(js, locales, options)) return Ant_Intl_NumberToLocaleString(js, val, locales, options);
#endif
  return bigint_to_radix_string(js, val, 10, true);
}

static ant_value_t builtin_bigint_valueOf(ant_params_t) {
  return bigint_this_value(js, call_this, "valueOf");
}

void init_bigint_module(ant_t *js) {
  ant_value_t object_proto = js->sym.object_proto;

  ant_value_t bigint_proto = Ant_Object_CreateBare(js);
  js->sym.bigint_proto = bigint_proto;
  js_set_proto_init(bigint_proto, object_proto);
  
  defmethod(js, bigint_proto, "toLocaleString", 14, Ant_Function_Create(builtin_bigint_toLocaleString));
  defmethod(js, bigint_proto, "toString", 8, Ant_Function_Create(builtin_bigint_toString));
  defmethod(js, bigint_proto, "valueOf", 7, Ant_Function_Create(builtin_bigint_valueOf));
  js_set_tostringtag(js, bigint_proto, Ant_String_FromLiteral(js, "BigInt"));

  ant_value_t bigint_ctor = Ant_Function_CreateIntrinsicConstructor(js, builtin_BigInt, bigint_proto, "BigInt", 1);
  defmethod(js, bigint_ctor, "asIntN", 6, Ant_Function_CreateWithArity(builtin_BigInt_asIntN, 2));
  defmethod(js, bigint_ctor, "asUintN", 7, Ant_Function_CreateWithArity(builtin_BigInt_asUintN, 2));
  js_set_global_builtin(js, "BigInt", bigint_ctor);
}
