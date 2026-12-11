#include <stddefer.h>
#include "regex_internal.h"

#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#elif defined(__SSE2__)
#include <emmintrin.h>
#endif

static __attribute__((noinline)) const char *find_bytes_long(
  const char *haystack,
  size_t haystack_len,
  const char *needle,
  size_t needle_len
) {
  size_t prefix_inline[128];
  size_t *prefix = NULL;
  if (needle_len <= sizeof(prefix_inline) / sizeof(prefix_inline[0]))
    prefix = prefix_inline;
  else if (needle_len <= SIZE_MAX / sizeof(*prefix))
    prefix = malloc(needle_len * sizeof(*prefix));
  if (!prefix) {
    size_t last = haystack_len - needle_len;
    for (size_t i = 0; i <= last; i++) {
      if (
        haystack[i] == needle[0] &&
        memcmp(haystack + i, needle, needle_len) == 0
      ) return haystack + i;
    }
    return NULL;
  }

  prefix[0] = 0;
  for (size_t i = 1, matched = 0; i < needle_len; i++) {
    while (matched && needle[i] != needle[matched])
      matched = prefix[matched - 1];
    if (needle[i] == needle[matched]) matched++;
    prefix[i] = matched;
  }

  const char *result = NULL;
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

static constexpr ant_offset_t REGEXP_FIND_SKIP_MIN = 256;

static inline bool find_bytes_middle(const unsigned char *at, const unsigned char *needle, size_t span) {
  for (size_t k = 1; k < span; k++)
    if (at[k] != needle[k]) return false;
  return true;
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

static inline uint32_t find_vec_mask16(find_vec_t a) {
  uint64_t nibbles = vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(a), 4)), 0);
  nibbles &= UINT64_C(0x1111111111111111);
  nibbles = (nibbles | (nibbles >> 3)) & UINT64_C(0x0303030303030303);
  nibbles = (nibbles | (nibbles >> 6)) & UINT64_C(0x000F000F000F000F);
  nibbles = (nibbles | (nibbles >> 12)) & UINT64_C(0x000000FF000000FF);
  return (uint32_t)((nibbles | (nibbles >> 24)) & 0xFFFF);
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

static inline uint32_t find_vec_mask16(find_vec_t a) {
  return (uint32_t)_mm_movemask_epi8(a);
}

static inline uint64_t find_vec_mask64(find_vec_t a, find_vec_t b, find_vec_t c, find_vec_t d) {
  return (uint64_t)find_vec_mask16(a) | ((uint64_t)find_vec_mask16(b) << 16) |
    ((uint64_t)find_vec_mask16(c) << 32) | ((uint64_t)find_vec_mask16(d) << 48);
}
#endif

static inline const char *find_bytes_pair(
  const unsigned char *s, size_t len, const unsigned char *needle, size_t needle_len
) {
  size_t span = needle_len - 1, i = 0;
  unsigned char first = needle[0], last = needle[span];

#ifdef FIND_VEC
  find_vec_t first_v = find_vec_dup(first), last_v = find_vec_dup(last);
  for (; i + span + 64 <= len; i += 64) {
    uint64_t found = find_vec_mask64(
      find_vec_pair(s + i, span, first_v, last_v), find_vec_pair(s + i + 16, span, first_v, last_v),
      find_vec_pair(s + i + 32, span, first_v, last_v), find_vec_pair(s + i + 48, span, first_v, last_v)
    );
    for (; found; found &= found - 1) {
      const unsigned char *at = s + i + (unsigned)__builtin_ctzll(found);
      if (find_bytes_middle(at, needle, span)) return (const char *)at;
    }
  }
  for (; i + span + 16 <= len; i += 16) {
    uint32_t found = find_vec_mask16(find_vec_pair(s + i, span, first_v, last_v));
    for (; found; found &= found - 1) {
      const unsigned char *at = s + i + (unsigned)__builtin_ctz(found);
      if (find_bytes_middle(at, needle, span)) return (const char *)at;
    }
  }
#endif

  for (; i + span < len; i++)
    if (s[i] == first && s[i + span] == last && find_bytes_middle(s + i, needle, span)) return (const char *)(s + i);
  return NULL;
}

static __attribute__((noinline)) const char *find_bytes_far(
  const char *haystack, size_t haystack_len, const char *needle, size_t needle_len
) {
  size_t span = needle_len - 1;
  const char *last = memchr(haystack + span, (unsigned char)needle[span], haystack_len - span);
  if (!last) return NULL;
  size_t skip = (size_t)(last - haystack) - span;
  return find_bytes_pair(
    (const unsigned char *)haystack + skip, haystack_len - skip, (const unsigned char *)needle, needle_len
  );
}

const char *find_bytes(const char *haystack, ant_offset_t haystack_len, const char *needle, ant_offset_t needle_len) {
  if (needle_len == 0 || needle_len > haystack_len) return NULL;
  if (needle_len == 1) return memchr(haystack, (unsigned char)needle[0], (size_t)haystack_len);
  if (needle_len > REGEXP_PLAIN_LITERAL_MAX) {
    return find_bytes_long(
      haystack, (size_t)haystack_len, needle, (size_t)needle_len
    );
  }
  if (haystack_len >= REGEXP_FIND_SKIP_MIN)
    return find_bytes_far(haystack, (size_t)haystack_len, needle, (size_t)needle_len);
  return find_bytes_pair(
    (const unsigned char *)haystack, (size_t)haystack_len, (const unsigned char *)needle, (size_t)needle_len
  );
}

typedef struct {
  PCRE2_SIZE *items;
  size_t len;
  size_t cap;
} regexp_ovector_list_t;

static bool regexp_ovector_list_push(regexp_ovector_list_t *list, const PCRE2_SIZE *ovector, size_t count) {
  if (list->len + count > list->cap) {
    size_t cap = list->cap ? list->cap * 2 : 64;
    while (cap < list->len + count) cap *= 2;
    PCRE2_SIZE *items = realloc(list->items, cap * sizeof(*items));
    if (!items) return false;
    list->items = items;
    list->cap = cap;
  }
  memcpy(list->items + list->len, ovector, count * sizeof(*ovector));
  list->len += count;
  return true;
}

typedef struct {
  char *buf;
  size_t len;
  size_t cap;
  bool scratch;
  bool ascii;
  bool pairs;
} regexp_out_t;

static inline bool regexp_bytes_known_ascii(const char *bytes) {
  return str_flat_ascii_state(str_flat_from_bytes(bytes)) == STR_ASCII_YES;
}

static bool regexp_out_begin(ant_t *js, regexp_out_t *out, size_t need) {
  ant_regex_state_t *state = js->regex_state;
  *out = (regexp_out_t){ .cap = need };
  if (state->out_busy) {
    out->buf = malloc(need);
    return out->buf != NULL;
  }
  if (state->out_cap < need) {
    char *buf = realloc(state->out_buf, need);
    if (!buf) return false;
    state->out_buf = buf;
    state->out_cap = need;
  }
  state->out_busy = true;
  *out = (regexp_out_t){ .buf = state->out_buf, .cap = state->out_cap, .scratch = true };
  return true;
}

static void regexp_out_end(ant_t *js, regexp_out_t *out) {
  ant_regex_state_t *state = js->regex_state;
  if (!out->scratch) free(out->buf);
  else if (out->cap > REGEXP_OUT_SCRATCH_MAX) {
    free(out->buf);
    state->out_buf = NULL;
    state->out_cap = 0;
  } else {
    state->out_buf = out->buf;
    state->out_cap = out->cap;
  }
  if (out->scratch) state->out_busy = false;
  *out = (regexp_out_t){0};
}

static ant_value_t regexp_out_joined(ant_t *js, const regexp_out_t *out) {
  char *bytes;
  ant_value_t result = js_mkstr_utf8_reserve(js, out->len, &bytes);
  if (is_err(result)) return result;

  ant_flat_string_t *flat = ant_str_flat_ptr(result);
  flat->len = (ant_offset_t)regexp_join_pairs(out->buf, out->len, bytes);
  flat->bytes[flat->len] = '\0';
  return result;
}

static ant_value_t regexp_out_finish(ant_t *js, regexp_out_t *out, const char *tail, size_t tail_len) {
  ant_value_t result = !str_buf_append(&out->buf, &out->len, &out->cap, tail, tail_len)
    ? js_mkerr(js, "oom")
    : out->ascii ? js_mkstr_ascii(js, out->buf, out->len)
    : out->pairs && out->len ? regexp_out_joined(js, out)
    : js_mkstr(js, out->buf, out->len);
  regexp_out_end(js, out);
  return result;
}

static __attribute__((noinline)) bool regexp_replace_append_template(
  const regexp_fast_t *fast, const regexp_fast_scan_t *scan,
  const char *repl_ptr, size_t repl_len,
  const PCRE2_SIZE *ovector, uint32_t ovcount, regexp_out_t *out
) {
  int capture_count = ovcount > 1 ? (int)(ovcount - 1) : 0;
  repl_capture_t captures_inline[REGEXP_INLINE_CAPTURES];
  repl_capture_t *captures = capture_count <= REGEXP_INLINE_CAPTURES
    ? captures_inline
    : malloc(sizeof(*captures) * (size_t)capture_count);
  if (!captures) return false;

  for (int i = 0; i < capture_count; i++) {
    PCRE2_SIZE capture_start = ovector[2 * (i + 1)];
    captures[i] = capture_start == PCRE2_UNSET
      ? (repl_capture_t){ NULL, 0 }
      : (repl_capture_t){ scan->str_ptr + capture_start, (size_t)(ovector[2 * (i + 1) + 1] - capture_start) };
  }

  PCRE2_SIZE start = ovector[0];
  regexp_named_ctx_t named_ctx = { fast->compiled, scan->str_ptr, ovector, ovcount };
  repl_named_t named = { regexp_named_capture, &named_ctx };
  bool ok = repl_template(&(repl_template_t){
    .repl = repl_ptr, .repl_len = repl_len,
    .matched = scan->str_ptr + start, .matched_len = ovector[1] - start,
    .str = scan->str_ptr, .str_len = (size_t)scan->str_len,
    .position = start, .tail = ovector[1],
    .caps = captures, .ncaptures = capture_count,
    .named = fast->compiled->namecount ? &named : NULL,
    .buf = &out->buf, .buf_len = &out->len, .buf_cap = &out->cap,
  });
  if (captures != captures_inline) free(captures);
  return ok;
}

static __attribute__((always_inline)) inline ant_value_t regexp_replace_fast_template(
  ant_t *js, const regexp_fast_t *fast, ant_value_t subject, ant_value_t str,
  const char *repl_ptr, ant_offset_t repl_len
) {
  regexp_fast_scan_t scan;
  regexp_fast_scan_begin(js, &scan, fast, subject);

  regexp_out_t out = {0};
  PCRE2_SIZE next_src_pos = 0;
  ant_value_t error = Ant_Value_Undefined;

  for (;;) {
    PCRE2_SIZE *ovector;
    uint32_t ovcount;
    int rc = regexp_fast_scan_next(js, &scan, &ovector, &ovcount);
    if (rc < 0) { error = regexp_scan_error(js, rc); break; }

    PCRE2_SIZE start = ovector[0];
    if (!out.buf) {
      if (!regexp_out_begin(js, &out, (size_t)scan.str_len + (size_t)repl_len + 256)) {
        error = js_mkerr(js, "oom");
        break;
      }
      out.ascii = regexp_bytes_known_ascii(scan.str_ptr) && regexp_bytes_known_ascii(repl_ptr);
      out.pairs = subject != str;
    }
    if (
      !str_buf_append(&out.buf, &out.len, &out.cap, scan.str_ptr + next_src_pos, start - next_src_pos) ||
      !regexp_replace_append_template(fast, &scan, repl_ptr, (size_t)repl_len, ovector, ovcount, &out)
    ) {
      error = js_mkerr(js, "oom");
      break;
    }
    next_src_pos = ovector[1];
  }

  regexp_fast_scan_end(js, &scan);
  if (is_err(error)) {
    if (out.buf) regexp_out_end(js, &out);
    return error;
  }
  if (scan.count == 0) return str;
  return regexp_out_finish(js, &out, scan.str_ptr + next_src_pos, (size_t)scan.str_len - next_src_pos);
}

static constexpr size_t REGEXP_INLINE_SPANS = 16;
static constexpr size_t REGEXP_COPY_RUN_MAX = 128;

typedef struct {
  PCRE2_SIZE *items;
  size_t len;
  size_t cap;
  regexp_out_t out;
  PCRE2_SIZE inline_items[REGEXP_INLINE_SPANS * 2];
} regexp_spans_t;

static inline void regexp_spans_init(regexp_spans_t *spans) {
  spans->items = spans->inline_items;
  spans->len = 0;
  spans->cap = REGEXP_INLINE_SPANS * 2;
}

static inline void regexp_spans_end(ant_t *js, regexp_spans_t *spans) {
  if (spans->items != spans->inline_items) regexp_out_end(js, &spans->out);
}

static __attribute__((noinline)) bool regexp_spans_grow(ant_t *js, regexp_spans_t *spans) {
  size_t bytes = spans->cap * 2 * sizeof(*spans->items);
  if (spans->items == spans->inline_items) {
    if (!regexp_out_begin(js, &spans->out, bytes)) return false;
    memcpy(spans->out.buf, spans->inline_items, spans->len * sizeof(*spans->items));
  } else {
    char *buf = realloc(spans->out.buf, bytes);
    if (!buf) return false;
    spans->out.buf = buf;
    spans->out.cap = bytes;
  }
  spans->items = (PCRE2_SIZE *)(void *)spans->out.buf;
  spans->cap = spans->out.cap / sizeof(*spans->items) & ~(size_t)1;
  return true;
}

static __attribute__((always_inline)) inline bool regexp_spans_push(
  ant_t *js, regexp_spans_t *spans, PCRE2_SIZE start, PCRE2_SIZE end
) {
  if (__builtin_expect(spans->len == spans->cap, 0) && !regexp_spans_grow(js, spans)) return false;
  spans->items[spans->len] = start;
  spans->items[spans->len + 1] = end;
  spans->len += 2;
  return true;
}

static __attribute__((always_inline)) inline char *regexp_copy_run(
  char *dst, const char *dst_end, const char *src, const char *src_end, size_t n
) {
  if (__builtin_expect(
    n <= REGEXP_COPY_RUN_MAX && n + 16 <= (size_t)(src_end - src) && n + 16 <= (size_t)(dst_end - dst), 1
  )) {
    size_t i = 0;
    do {
      memcpy(dst + i, src + i, 16);
      __asm__ volatile("");
      i += 16;
    } while (i < n);
  } else if (n > REGEXP_COPY_RUN_MAX) memcpy(dst, src, n);
  else if (n >= 16) {
    for (size_t i = 0; i + 16 < n; i += 16) {
      memcpy(dst + i, src + i, 16);
      __asm__ volatile("");
    }
    memcpy(dst + n - 16, src + n - 16, 16);
  } else if (n >= 8) {
    uint64_t head, tail;
    memcpy(&head, src, 8); memcpy(&tail, src + n - 8, 8);
    memcpy(dst, &head, 8); memcpy(dst + n - 8, &tail, 8);
  } else if (n >= 4) {
    uint32_t head, tail;
    memcpy(&head, src, 4); memcpy(&tail, src + n - 4, 4);
    memcpy(dst, &head, 4); memcpy(dst + n - 4, &tail, 4);
  } else if (n >= 2) {
    uint16_t head, tail;
    memcpy(&head, src, 2); memcpy(&tail, src + n - 2, 2);
    memcpy(dst, &head, 2); memcpy(dst + n - 2, &tail, 2);
  } else if (n) *dst = *src;
  return dst + n;
}

typedef struct {
  ant_value_t subject;
  ant_value_t replace_str;
  const char *str_ptr;
  size_t str_len;
  const char *repl_ptr;
  size_t repl_len;
} regexp_replace_parts_t;

static __attribute__((always_inline)) inline regexp_replace_parts_t regexp_replace_parts(
  ant_value_t subject, const char *str_ptr, ant_offset_t str_len,
  ant_value_t replace_str, const char *repl_ptr, ant_offset_t repl_len
) {
  return (regexp_replace_parts_t){
    .subject = subject, .replace_str = replace_str,
    .str_ptr = str_ptr, .str_len = (size_t)str_len,
    .repl_ptr = repl_ptr, .repl_len = (size_t)repl_len,
  };
}

static __attribute__((noinline)) ant_value_t regexp_replace_build(
  ant_t *js, regexp_replace_parts_t parts, const PCRE2_SIZE *spans, size_t count, size_t removed
) {
  size_t out_len = parts.str_len - removed + (count / 2) * parts.repl_len;
  if (out_len == 0) return js_mkstr(js, "", 0);

  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, parts.subject);
  GC_ROOT_PIN(js, parts.replace_str);

  char *bytes;
  ant_value_t result = js_mkstr_utf8_reserve(js, out_len, &bytes);
  if (is_err(result)) return result;

  const char *str_ptr = parts.str_ptr, *str_end = str_ptr + parts.str_len;
  const char *repl_ptr = parts.repl_ptr, *repl_end = repl_ptr + parts.repl_len;
  char *dst = bytes, *dst_end = bytes + out_len;
  size_t pos = 0;
  for (size_t i = 0; i < count; i += 2) {
    dst = regexp_copy_run(dst, dst_end, str_ptr + pos, str_end, spans[i] - pos);
    if (parts.repl_len) dst = regexp_copy_run(dst, dst_end, repl_ptr, repl_end, parts.repl_len);
    pos = spans[i + 1];
  }
  regexp_copy_run(dst, dst_end, str_ptr + pos, str_end, parts.str_len - pos);

  bool ascii = regexp_bytes_known_ascii(str_ptr) && regexp_bytes_known_ascii(repl_ptr);
  str_flat_finish(str_flat_from_bytes(bytes), ascii ? STR_ASCII_YES : str_detect_ascii_bytes(bytes, out_len));
  return result;
}

static __attribute__((always_inline)) inline ant_value_t regexp_replace_fast_literal(
  ant_t *js, const regexp_fast_t *fast, ant_value_t subject, ant_value_t str,
  ant_value_t replace_str, const char *repl_ptr, ant_offset_t repl_len
) {
  regexp_fast_scan_t scan;
  regexp_fast_scan_begin(js, &scan, fast, subject);

  PCRE2_SIZE *ovector;
  uint32_t ovcount;
  int rc = regexp_fast_scan_first(js, &scan, &ovector, &ovcount);
  if (rc < 0) {
    regexp_fast_scan_end(js, &scan);
    ant_value_t error = regexp_scan_error(js, rc);
    return is_err(error) ? error : str;
  }

  regexp_spans_t spans;
  regexp_spans_init(&spans);
  PCRE2_SIZE *items = spans.items;
  size_t len = 0, cap = spans.cap, removed = 0;
  bool empty_repl = repl_len == 0, ok = true;

  do {
    PCRE2_SIZE start = ovector[0], end = ovector[1];
    if (start != end || !empty_repl) {
      if (__builtin_expect(len == cap, 0)) {
        spans.len = len;
        if (!(ok = regexp_spans_grow(js, &spans))) break;
        items = spans.items;
        cap = spans.cap;
      }
      items[len] = start;
      items[len + 1] = end;
      len += 2;
      removed += end - start;
    }
    rc = regexp_fast_scan_resume(js, &scan, &ovector, &ovcount);
  } while (rc >= 0);

  spans.len = len;
  regexp_fast_scan_end(js, &scan);
  ant_value_t error = ok ? regexp_scan_error(js, rc) : js_mkerr(js, "oom");
  ant_value_t result = is_err(error) ? error
    : len == 0 ? str
    : regexp_replace_build(
        js, regexp_replace_parts(subject, scan.str_ptr, scan.str_len, replace_str, repl_ptr, repl_len),
        items, len, removed
      );
  regexp_spans_end(js, &spans);
  return result;
}

static __attribute__((always_inline)) inline int regexp_plain_hit(
  ant_t *js, regexp_spans_t *spans, const unsigned char *s,
  const unsigned char *needle, size_t span, size_t at, size_t *next
) {
  if (at < *next || !find_bytes_middle(s + at, needle, span)) return 0;
  if (!regexp_spans_push(js, spans, at, at + span + 1)) return -1;
  *next = at + span + 1;
  return 1;
}

static bool regexp_plain_spans(
  ant_t *js, regexp_spans_t *spans, const unsigned char *s, size_t len,
  const unsigned char *needle, size_t needle_len, bool global
) {
  if (needle_len > len) return true;
  size_t span = needle_len - 1, i = 0, next = 0;
  unsigned char first = needle[0], last = needle[span];
  int hit;

#ifdef FIND_VEC
  find_vec_t first_v = find_vec_dup(first), last_v = find_vec_dup(last);
  for (; i + span + 64 <= len; i += 64) {
    uint64_t found = find_vec_mask64(
      find_vec_pair(s + i, span, first_v, last_v), find_vec_pair(s + i + 16, span, first_v, last_v),
      find_vec_pair(s + i + 32, span, first_v, last_v), find_vec_pair(s + i + 48, span, first_v, last_v)
    );
    for (; found; found &= found - 1) {
      hit = regexp_plain_hit(js, spans, s, needle, span, i + (unsigned)__builtin_ctzll(found), &next);
      if (hit < 0) return false;
      if (hit && !global) return true;
    }
  }
  for (; i + span + 16 <= len; i += 16) {
    uint32_t found = find_vec_mask16(find_vec_pair(s + i, span, first_v, last_v));
    for (; found; found &= found - 1) {
      hit = regexp_plain_hit(js, spans, s, needle, span, i + (unsigned)__builtin_ctz(found), &next);
      if (hit < 0) return false;
      if (hit && !global) return true;
    }
  }
#endif

  for (; i + span < len; i++) {
    if (s[i] != first || s[i + span] != last) continue;
    hit = regexp_plain_hit(js, spans, s, needle, span, i, &next);
    if (hit < 0) return false;
    if (hit && !global) return true;
  }
  return true;
}

static ant_value_t regexp_replace_fast_plain(
  ant_t *js, const regexp_fast_t *fast, ant_value_t subject, ant_value_t str,
  ant_value_t replace_str, const char *repl_ptr, ant_offset_t repl_len
) {
  const compiled_regex_cache_entry_t *compiled = fast->compiled;
  bool global = (fast->flags & REGEXP_FLAG_GLOBAL) != 0;
  ant_offset_t str_len, str_off = regexp_vstr(js, subject, &str_len);
  regexp_replace_parts_t parts = regexp_replace_parts(
    subject, (const char *)(uintptr_t)str_off, str_len, replace_str, repl_ptr, repl_len
  );

  regexp_spans_t spans;
  regexp_spans_init(&spans);
  bool ok = regexp_plain_spans(
    js, &spans, (const unsigned char *)parts.str_ptr, parts.str_len,
    (const unsigned char *)compiled->literal, compiled->literal_len, global
  );

  if (global) regexp_fast_set_last_index(js, Ant_Value_Undefined, fast, 0);
  ant_value_t result = str;
  if (!ok) result = js_mkerr(js, "oom");
  else if (spans.len) {
    update_regexp_statics(js, parts.subject, spans.items + spans.len - 2, 1);
    result = regexp_replace_build(js, parts, spans.items, spans.len, (spans.len / 2) * (size_t)compiled->literal_len);
  }
  regexp_spans_end(js, &spans);
  return result;
}

ant_value_t regexp_replace_fast_string(
  ant_t *js, const regexp_fast_t *fast, ant_value_t str, ant_value_t replace_str
) {
  ant_offset_t repl_len, repl_off = regexp_vstr(js, replace_str, &repl_len);
  const char *repl_ptr = (const char *)(uintptr_t)repl_off;
  bool literal = repl_len == 0 || !memchr(repl_ptr, '$', (size_t)repl_len);
  ant_value_t subject;
  if (!regexp_subject_select(js, fast->compiled, str, &subject)) return subject;
  if (!literal) return regexp_replace_fast_template(js, fast, subject, str, repl_ptr, repl_len);
  return fast->compiled->plain_literal
    ? regexp_replace_fast_plain(js, fast, subject, str, replace_str, repl_ptr, repl_len)
    : regexp_replace_fast_literal(js, fast, subject, str, replace_str, repl_ptr, repl_len);
}

static ant_value_t regexp_replace_fast_function_on(
  ant_t *js, const regexp_fast_t *fast, ant_value_t subject, ant_value_t str, ant_value_t replace_fn
) {
  regexp_fast_scan_t scan;
  regexp_fast_scan_begin(js, &scan, fast, subject);

  utf16_pos_t pos;
  utf16_pos_init(&pos, scan.str_ptr, scan.str_len);
  regexp_ovector_list_t matches = {0};
  defer free(matches.items);
  uint32_t stride = 0;
  ant_value_t error = Ant_Value_Undefined;
  for (;;) {
    PCRE2_SIZE *ovector;
    uint32_t ovcount;
    int rc = regexp_fast_scan_next(js, &scan, &ovector, &ovcount);
    if (rc < 0) { error = regexp_scan_error(js, rc); break; }
    stride = ovcount * 2 + 1;
    PCRE2_SIZE index = utf16_pos_units(&pos, ovector[0]);
    if (
      !regexp_ovector_list_push(&matches, ovector, stride - 1) ||
      !regexp_ovector_list_push(&matches, &index, 1)
    ) { error = js_mkerr(js, "oom"); break; }
  }
  regexp_fast_scan_end(js, &scan);

  if (is_err(error) || scan.count == 0) return is_err(error) ? error : str;

  compiled_regex_cache_entry_t *compiled = fast->compiled;
  bool has_groups = compiled->namecount != 0 && compiled->group_names;
  uint32_t ovcount = stride / 2;
  
  int argc = (int)ovcount + 2 + (has_groups ? 1 : 0);
  ant_value_t call_args_inline[REGEXP_INLINE_CAPTURES + 3];
  
  ant_value_t *call_args = argc <= REGEXP_INLINE_CAPTURES + 3
    ? call_args_inline
    : malloc(sizeof(*call_args) * (size_t)argc);
  
  if (!call_args) return js_mkerr(js, "oom");
  compiled->active_refs++;

  regexp_out_t out = {0};
  PCRE2_SIZE next_src_pos = 0;
  defer {
    if (out.buf) regexp_out_end(js, &out);
    if (call_args != call_args_inline) free(call_args);
    compiled_regex_cache_release(compiled);
  }

  for (size_t m = 0; m < scan.count; m++) {
    const PCRE2_SIZE *ovector = matches.items + m * stride;
    ant_offset_t str_len, str_off = regexp_vstr(js, subject, &str_len);
    const char *str_ptr = (const char *)(uintptr_t)str_off;
    int ca = 0;
    for (uint32_t i = 0; i < ovcount; i++) {
      PCRE2_SIZE start = ovector[2 * i];
      ant_value_t capture = Ant_Value_Undefined;
      if (start != PCRE2_UNSET) {
        capture = js_mkstr_byte_range(js, str_ptr, start, ovector[2 * i + 1] - start);
        if (is_err(capture)) return capture;
      }
      call_args[ca++] = capture;
    }
    call_args[ca++] = Ant_Value_FromNumber((double)ovector[2 * ovcount]);
    call_args[ca++] = str;
    if (has_groups) {
      ant_value_t groups = regexp_build_groups_object(js, compiled, str_ptr, ovector, ovcount);
      if (is_err(groups)) return groups;
      call_args[ca++] = groups;
    }

    ant_value_t replacement = sv_vm_call(js->vm, js, replace_fn, Ant_Value_Undefined, call_args, ca, NULL, Ant_Value_Undefined);
    if (is_err(replacement)) return replacement;
    ant_value_t rep_str = js_template_to_string(js, replacement);
    if (is_err(rep_str)) return rep_str;

    str_off = regexp_vstr(js, subject, &str_len);
    str_ptr = (const char *)(uintptr_t)str_off;
    ant_offset_t rep_len, rep_off = vstr(js, rep_str, &rep_len);
    if (!out.buf) {
      if (!regexp_out_begin(js, &out, (size_t)str_len + (size_t)rep_len + 256)) return js_mkerr(js, "oom");
      out.ascii = regexp_bytes_known_ascii(str_ptr);
      out.pairs = subject != str;
    }
    out.ascii = out.ascii && regexp_bytes_known_ascii((const char *)(uintptr_t)rep_off);
    if (
      !str_buf_append(&out.buf, &out.len, &out.cap, str_ptr + next_src_pos, ovector[0] - next_src_pos) ||
      !str_buf_append(&out.buf, &out.len, &out.cap, (const char *)(uintptr_t)rep_off, (size_t)rep_len)
    ) return js_mkerr(js, "oom");
    next_src_pos = ovector[1];
  }

  ant_offset_t str_len, str_off = regexp_vstr(js, subject, &str_len);
  return regexp_out_finish(js, &out, (const char *)(uintptr_t)str_off + next_src_pos, (size_t)str_len - next_src_pos);
}

ant_value_t regexp_replace_fast_function(
  ant_t *js, const regexp_fast_t *fast, ant_value_t str, ant_value_t replace_fn
) {
  ant_value_t subject;
  if (!regexp_subject_select(js, fast->compiled, str, &subject)) return subject;
  if (__builtin_expect(subject == str, 1)) return regexp_replace_fast_function_on(js, fast, str, str, replace_fn);

  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, subject);
  ant_value_t result = regexp_replace_fast_function_on(js, fast, subject, str, replace_fn);
  return result;
}

typedef struct {
  ant_t *js;
  ant_value_t groups;
  ant_value_t error;
} regexp_named_object_ctx_t;

static bool regexp_named_object_capture(void *ctx, const char *name, size_t len, repl_capture_t *out) {
  regexp_named_object_ctx_t *named = ctx;
  ant_value_t value = js_getprop_fallback_len(named->js, named->groups, name, len);
  if (!is_err(value) && vtype(value) == kTypeUndefined) return true;
  if (!is_err(value)) value = js_template_to_string(named->js, value);
  if (is_err(value)) {
    named->error = value;
    return false;
  }
  ant_offset_t value_len, value_off = vstr(named->js, value, &value_len);
  *out = (repl_capture_t){ (const char *)(uintptr_t)value_off, (size_t)value_len };
  return true;
}

ant_value_t regexp_symbol_replace_impl(
  ant_t *js, ant_value_t rx, ant_value_t str, ant_value_t replace_value, const regexp_fast_t *known
) {
  bool func_replace = (vtype(replace_value) == kTypeFunction || vtype(replace_value) == kTypeBuiltin);
  ant_value_t replace_str = Ant_Value_Undefined;
  if (!func_replace) {
    if (vtype(replace_value) != kTypeString) known = NULL;
    replace_str = js_template_to_string(js, replace_value);
    if (is_err(replace_str)) return replace_str;
  }

  regexp_fast_t fast;
  if (known) fast = *known;
  if (known || regexp_fast_get(js, rx, REGEXP_FAST_PRISTINE, &fast))
    return regexp_replace_fast(js, &fast, str, func_replace ? replace_value : replace_str, func_replace);

  bool global = false;
  bool full_unicode = false;
  ant_value_t flags_status = regexp_read_flags(js, rx, &global, &full_unicode);
  if (is_err(flags_status)) return flags_status;

  if (global) {
    ant_value_t stored = regexp_set_lastindex(
      js, js_get_native(rx, REGEXP_NATIVE_TAG), rx, Ant_Value_FromNumber(0)
    );
    if (is_err(stored)) return stored;
  }

  if (
    regexp_fast_get(js, rx, REGEXP_FAST_BUILTIN_EXEC, &fast) &&
    ((fast.flags & REGEXP_FLAG_GLOBAL) != 0) == global
  ) return regexp_replace_fast(js, &fast, str, func_replace ? replace_value : replace_str, func_replace);

  ant_value_t results = Ant_Array_Create(js);
  if (is_err(results)) return results;
  ant_offset_t nresults = 0;

  for (;;) {
    ant_value_t result = regexp_exec_abstract(js, rx, str);
    if (is_err(result)) return result;
    if (vtype(result) == kTypeNull) break;
    js_arr_push(js, results, result);
    nresults++;
    if (!global) break;

    ant_value_t match_str = js_template_to_string(js, js_arr_get(js, result, 0));
    if (is_err(match_str)) return match_str;
    ant_offset_t mlen; vstr(js, match_str, &mlen);
    if (mlen == 0) {
      ant_value_t advanced = regexp_advance_last_index(js, rx, str, full_unicode);
      if (is_err(advanced)) return advanced;
    }
  }

  ant_offset_t str_len, str_off = regexp_units_vstr(js, str, &str_len);
  ant_offset_t str_units_len = str_utf16_len(js, str);
  size_t buf_cap = str_len + 256;
  char *buf = malloc(buf_cap);
  if (!buf) return js_mkerr(js, "oom");
  size_t buf_len = 0;
  ant_offset_t next_src_pos = 0;

#define SB_APPEND(data, dlen) do { \
  if (buf_len + (dlen) >= buf_cap) { \
    buf_cap = (buf_len + (dlen) + 1) * 2; \
    char *nb = realloc(buf, buf_cap); \
    if (!nb) { free(buf); return js_mkerr(js, "oom"); } \
    buf = nb; \
  } \
  memcpy(buf + buf_len, data, dlen); buf_len += (dlen); \
} while(0)

  for (ant_offset_t i = 0; i < nresults; i++) {
    ant_value_t result = js_arr_get(js, results, i);
    ant_value_t matched = js_template_to_string(js, js_arr_get(js, result, 0));
    if (is_err(matched)) { free(buf); return matched; }

    ant_value_t pos_val = js_getprop_fallback(js, result, "index");
    if (is_err(pos_val)) { free(buf); return pos_val; }
    if (is_object_type(pos_val) || vtype(pos_val) == kTypeBuiltin) {
      pos_val = js_to_primitive(js, pos_val, 2);
      if (is_err(pos_val)) { free(buf); return pos_val; }
    }
    if (vtype(pos_val) == kTypeBigInt || vtype(pos_val) == kTypeSymbol) {
      free(buf);
      return js_mkerr_typed(
        js, JS_ERR_TYPE, "Cannot convert a %s value to a number",
        vtype(pos_val) == kTypeSymbol ? "Symbol" : "BigInt");
    }

    double position_units = js_to_number(js, pos_val);
    position_units = isnan(position_units) ? 0 : trunc(position_units);
    if (position_units < 0) position_units = 0;
    if (position_units > (double)str_units_len)
      position_units = (double)str_units_len;

    str_off = regexp_units_vstr(js, str, &str_len);
    int position_bytes = utf16_index_to_byte_offset(
      (const char *)(uintptr_t)str_off, (size_t)str_len,
      (size_t)position_units, NULL
    );
    ant_offset_t position = position_bytes < 0
      ? str_len
      : (ant_offset_t)position_bytes;

    ant_value_t named_captures = js_getprop_fallback(js, result, "groups");
    if (is_err(named_captures)) { free(buf); return named_captures; }
    bool has_named = vtype(named_captures) != kTypeUndefined;

    ant_value_t replacement;
    if (func_replace) {
      ant_offset_t ncaptures = js_arr_len(js, result);
      if (ncaptures > INT_MAX - 3) {
        free(buf);
        return js_mkerr(js, "too many regexp captures");
      }
      int call_capacity = (int)ncaptures + 3;
      ant_value_t call_args_inline[REGEXP_INLINE_CAPTURES];
      ant_value_t *call_args = call_capacity <= REGEXP_INLINE_CAPTURES
        ? call_args_inline
        : malloc(sizeof(*call_args) * (size_t)call_capacity);
      if (!call_args) {
        free(buf);
        return js_mkerr(js, "oom");
      }
      int ca = 0;
      for (ant_offset_t c = 0; c < ncaptures; c++)
        call_args[ca++] = js_arr_get(js, result, c);
      call_args[ca++] = Ant_Value_FromNumber(position_units);
      call_args[ca++] = str;
      if (has_named) call_args[ca++] = named_captures;
      replacement = sv_vm_call(js->vm, js, replace_value, Ant_Value_Undefined, call_args, ca, NULL, Ant_Value_Undefined);
      if (call_args != call_args_inline) free(call_args);
    } else {
      replacement = replace_str;
    }
    if (is_err(replacement)) { free(buf); return replacement; }
    ant_value_t rep_str = js_template_to_string(js, replacement);
    if (is_err(rep_str)) { free(buf); return rep_str; }

    if (position >= next_src_pos) {
      double match_end_units = position_units + (double)str_utf16_len(js, matched);
      if (match_end_units > (double)str_units_len)
        match_end_units = (double)str_units_len;
      str_off = regexp_units_vstr(js, str, &str_len);
      int match_end_bytes = utf16_index_to_byte_offset(
        (const char *)(uintptr_t)str_off, (size_t)str_len,
        (size_t)match_end_units, NULL
      );
      ant_offset_t match_end = match_end_bytes < 0 ? str_len : (ant_offset_t)match_end_bytes;
      if (position > next_src_pos)
        SB_APPEND((const char *)(uintptr_t)(str_off + next_src_pos), position - next_src_pos);
      ant_offset_t rep_len, rep_off = vstr(js, rep_str, &rep_len);
      if (func_replace) {
        SB_APPEND((const char *)(uintptr_t)(rep_off), rep_len);
      } else {
        ant_offset_t ncap = js_arr_len(js, result);
        int num_caps = ncap > 1 ? (int)(ncap - 1) : 0;
        repl_capture_t caps_buf[16], *caps = num_caps <= 16 ? caps_buf : malloc(sizeof(repl_capture_t) * (size_t)num_caps);
        if (num_caps > 16 && !caps) {
          free(buf);
          return js_mkerr(js, "oom");
        }
        for (int ci = 0; ci < num_caps; ci++) {
          ant_value_t cap = js_arr_get(js, result, (ant_offset_t)(ci + 1));
          if (vtype(cap) == kTypeString) { ant_offset_t cl, co = vstr(js, cap, &cl); caps[ci] = (repl_capture_t){ (const char *)(uintptr_t)(co), cl }; }
          else caps[ci] = (repl_capture_t){ NULL, 0 };
        }
        ant_offset_t mlen, moff = vstr(js, matched, &mlen);
        str_off = regexp_units_vstr(js, str, &str_len);
        if (has_named && vtype(named_captures) == kTypeNull) {
          if (caps != caps_buf) free(caps);
          free(buf);
          return js_mkerr_typed(js, JS_ERR_TYPE, "RegExp result groups is not an object");
        }
        regexp_named_object_ctx_t named_ctx = { js, named_captures, Ant_Value_Undefined };
        repl_named_t named = { regexp_named_object_capture, &named_ctx };
        bool ok = repl_template(&(repl_template_t){
          .repl = (const char *)(uintptr_t)rep_off, .repl_len = (size_t)rep_len,
          .matched = (const char *)(uintptr_t)moff, .matched_len = (size_t)mlen,
          .str = (const char *)(uintptr_t)str_off, .str_len = (size_t)str_len,
          .position = (size_t)position, .tail = (size_t)match_end,
          .caps = caps, .ncaptures = num_caps,
          .named = has_named ? &named : NULL,
          .buf = &buf, .buf_len = &buf_len, .buf_cap = &buf_cap,
        });
        if (caps != caps_buf) free(caps);
        if (!ok) {
          free(buf);
          return is_err(named_ctx.error) ? named_ctx.error : js_mkerr(js, "oom");
        }
      }
      next_src_pos = match_end;
    }
  }

  str_off = regexp_units_vstr(js, str, &str_len);
  if (next_src_pos < str_len)
    SB_APPEND((const char *)(uintptr_t)(str_off + next_src_pos), str_len - next_src_pos);

#undef SB_APPEND

  ant_value_t ret = js_mkstr(js, buf, buf_len);
  free(buf);
  return ret;
}

ant_value_t builtin_regexp_symbol_replace(ant_params_t) {
  if (!is_object_type(call_this))
    return js_mkerr_typed(js, JS_ERR_TYPE, "RegExp.prototype[@@replace] called on non-object");

  ant_value_t str = nargs > 0 ? js_template_to_string(js, args[0]) : js_mkstr(js, "undefined", 9);
  if (is_err(str)) return str;
  return regexp_symbol_replace_impl(js, call_this, str, nargs > 1 ? args[1] : Ant_Value_Undefined, NULL);
}
