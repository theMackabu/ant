#include "utils.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

bool ant_env_bool(const char *value, bool default_value) {
  if (!value || !*value) return default_value;
#define IS(literal) (strcmp(value, literal) == 0)
  bool falsy = IS("0") || IS("false") || IS("FALSE") ||
    IS("off") || IS("OFF") || IS("no") || IS("NO");
#undef IS
  return !falsy;
}

char hex_char(int v) {
  return "0123456789abcdef"[v & 0x0f];
}

void hex_encode(const uint8_t *src, size_t len, char *dst) {
  for (size_t i = 0; i < len; i++) {
    dst[i * 2] = hex_char(src[i] >> 4);
    dst[i * 2 + 1] = hex_char(src[i]);
  }
}

double half_to_double(uint16_t bits16) {
  uint32_t sign = ((uint32_t)bits16 & 0x8000u) << 16;
  uint32_t exp = ((uint32_t)bits16 >> 10) & 0x1fu;
  uint32_t mant = (uint32_t)bits16 & 0x03ffu;
  
  uint32_t bits32 = 0;
  float out = 0.0f;

  if (exp == 0) {
  if (mant == 0) bits32 = sign; else {
    uint32_t exp32 = 113;
    while ((mant & 0x0400u) == 0) {
      mant <<= 1;
      exp32--;
    }
    mant &= 0x03ffu;
    bits32 = sign | (exp32 << 23) | (mant << 13);
  }} 
  
  else if (exp == 0x1fu) bits32 = sign | 0x7f800000u | (mant << 13);
  else bits32 = sign | ((exp + 112u) << 23) | (mant << 13);

  memcpy(&out, &bits32, sizeof(out));
  return (double)out;
}

uint16_t double_to_half(double value) {
  float input = (float)value;
  
  uint32_t bits32 = 0;
  uint32_t sign = 0;
  uint32_t exp = 0;
  uint32_t mant = 0;
  int32_t exp16 = 0;
  uint16_t out = 0;

  memcpy(&bits32, &input, sizeof(bits32));
  sign = (bits32 >> 16) & 0x8000u;
  exp = (bits32 >> 23) & 0xffu;
  mant = bits32 & 0x007fffffu;

  if (exp == 0xffu) {
    if (mant != 0) return (uint16_t)(sign | 0x7e00u);
    return (uint16_t)(sign | 0x7c00u);
  }

  exp16 = (int32_t)exp - 127 + 15;
  if (exp16 >= 0x1f) return (uint16_t)(sign | 0x7c00u);

  if (exp16 <= 0) {
    if (exp16 < -10) return (uint16_t)sign;
    mant |= 0x00800000u;
    uint32_t shift = (uint32_t)(14 - exp16);
    uint16_t sub = (uint16_t)(mant >> shift);
    if ((mant >> (shift - 1)) & 1u) sub++;
    return (uint16_t)(sign | sub);
  }

  out = (uint16_t)(sign | ((uint32_t)exp16 << 10) | (mant >> 13));
  if (mant & 0x00001000u) out++;
  
  return out;
}

static inline bool rt_reserve(const repl_template_t *t, size_t dlen) {
  size_t slack = t->repl_len + 1;
  if (dlen > SIZE_MAX - slack || *t->buf_len > SIZE_MAX - slack - dlen) return false;

  size_t needed = *t->buf_len + dlen + slack;
  if (needed <= *t->buf_cap) return true;
  
  size_t new_cap = needed * 2;
  if (new_cap < needed) new_cap = needed;

  char *next = realloc(*t->buf, new_cap);
  if (!next) return false;
  
  *t->buf = next;
  *t->buf_cap = new_cap;
  
  return true;
}

static inline void rt_literal(const repl_template_t *t, char ch) {
  (*t->buf)[(*t->buf_len)++] = ch;
}

static inline bool rt_append(const repl_template_t *t, const char *data, size_t dlen) {
  if (dlen == 0) return true;
  if (!rt_reserve(t, dlen)) return false;
  
  memcpy(*t->buf + *t->buf_len, data, dlen);
  *t->buf_len += dlen;
  
  return true;
}

static bool rt_dollar(const repl_template_t *t, size_t *ri) {
  *ri += 2;
  rt_literal(t, '$');
  return true;
}

static bool rt_match(const repl_template_t *t, size_t *ri) {
  *ri += 2;
  return rt_append(t, t->matched, t->matched_len);
}

static bool rt_prefix(const repl_template_t *t, size_t *ri) {
  *ri += 2;
  return rt_append(t, t->str, t->position);
}

static bool rt_suffix(const repl_template_t *t, size_t *ri) {
  *ri += 2;
  if (t->tail >= t->str_len) return true;
  return rt_append(t, t->str + t->tail, t->str_len - t->tail);
}

static bool rt_capture(const repl_template_t *t, size_t *ri) {
  size_t start = *ri;
  int gn = t->repl[start + 1] - '0';
  *ri += 2;
  
  if (*ri < t->repl_len && t->repl[*ri] >= '0' && t->repl[*ri] <= '9') {
    int two = gn * 10 + (t->repl[*ri] - '0');
    if (two <= t->ncaptures) { gn = two; (*ri)++; }
  }
  
  if (gn == 0 || gn > t->ncaptures) return rt_append(t, t->repl + start, *ri - start);
  if (!t->caps[gn - 1].ptr) return true;
  return rt_append(t, t->caps[gn - 1].ptr, t->caps[gn - 1].len);
}

static bool rt_named(const repl_template_t *t, size_t *ri) {
  size_t start = *ri + 2;
  const char *close = t->named
    ? memchr(t->repl + start, '>', t->repl_len - start)
    : NULL;
  if (!close) {
    *ri += 2;
    return rt_append(t, "$<", 2);
  }

  size_t name_len = (size_t)(close - (t->repl + start));
  repl_capture_t cap = { NULL, 0 };
  
  if (!t->named->lookup(t->named->ctx, t->repl + start, name_len, &cap)) return false;
  *ri = start + name_len + 1;
  
  return rt_append(t, cap.ptr, cap.len);
}

typedef bool (*rt_handler_t)(const repl_template_t *, size_t *);
static const rt_handler_t rt_dispatch[128] = {
  ['$'] = rt_dollar,
  ['&'] = rt_match,
  ['`'] = rt_prefix,
  ['\''] = rt_suffix,
  ['0' ... '9'] = rt_capture,
  ['<'] = rt_named,
};

bool repl_template(const repl_template_t *tmpl) {
  const char *repl = tmpl->repl;
  size_t repl_len = tmpl->repl_len;
  if (!rt_reserve(tmpl, 0)) return false;

  for (size_t ri = 0; ri < repl_len; ) {
    if (repl[ri] != '$') {
      char *out = *tmpl->buf + *tmpl->buf_len;
      size_t start = ri;
      do out[ri - start] = repl[ri];
      while (++ri < repl_len && repl[ri] != '$');
      *tmpl->buf_len += ri - start;
      continue;
    }

    unsigned char nc = ri + 1 < repl_len ? (unsigned char)repl[ri + 1] : 0;
    rt_handler_t h = nc < 128 ? rt_dispatch[nc] : NULL;
    if (h) { if (!h(tmpl, &ri)) return false; continue; }
    rt_literal(tmpl, '$');
    ri++;
  }

  return true;
}

void cstr_free(cstr_buf_t *buf) {
  if (buf->heap) free(buf->heap);
}

char *cstr_init(cstr_buf_t *buf, char *stack, size_t stack_size, const char *src, size_t len) {
  if (len < stack_size) {
    buf->ptr = stack;
    buf->heap = NULL;
  } else {
    buf->heap = malloc(len + 1);
    if (!buf->heap) return NULL;
    buf->ptr = buf->heap;
  }
  memcpy(buf->ptr, src, len);
  buf->ptr[len] = '\0';
  return buf->ptr;
}
