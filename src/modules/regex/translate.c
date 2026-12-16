#include "regex_internal.h"

static inline bool is_pcre2_passthrough_escape(char c) {
switch (c) {
  case 'd': case 'D': case 'w': case 'W': case 's': case 'S':
  case 'b': case 'B': case 'n': case 'r': case 't': case 'f':
  case '1': case '2': case '3': case '4': case '5':
  case '6': case '7': case '8': case '9':
  case '.': case '*': case '+': case '?':
  case '(': case ')': case '[': case ']':
  case '{': case '}': case '|': case '^':
  case '$': case '\\': case '/': case '-': return true;
  default: return false;
}}

static inline bool is_class_shorthand(char c) {
  return c == 'w' || c == 'W' || c == 'd' || c == 'D' || c == 's' || c == 'S';
}

static const char regexp_space_ranges[] =
  "\\x{9}-\\x{d}\\x{20}\\x{a0}\\x{1680}\\x{2000}-\\x{200a}"
  "\\x{2028}\\x{2029}\\x{202f}\\x{205f}\\x{3000}\\x{feff}";

static const char regexp_non_space_ranges[] =
  "\\x{0}-\\x{8}\\x{e}-\\x{1f}\\x{21}-\\x{9f}\\x{a1}-\\x{167f}"
  "\\x{1681}-\\x{1fff}\\x{200b}-\\x{2027}\\x{202a}-\\x{202e}"
  "\\x{2030}-\\x{205e}\\x{2060}-\\x{2fff}\\x{3001}-\\x{fefe}"
  "\\x{ff00}-\\x{10ffff}";

static const char regexp_folded_word_ranges[] = "\\w\\x{17f}\\x{212a}";

static const char regexp_folded_non_word_ranges[] =
  "\\x{0}-\\x{2f}\\x{3a}-\\x{40}\\x{5b}-\\x{5e}\\x{60}"
  "\\x{7b}-\\x{17e}\\x{180}-\\x{2129}\\x{212b}-\\x{10ffff}";

static const char regexp_folded_boundary[] =
  "(?:(?<=[\\w\\x{17f}\\x{212a}])(?![\\w\\x{17f}\\x{212a}])"
  "|(?<![\\w\\x{17f}\\x{212a}])(?=[\\w\\x{17f}\\x{212a}]))";

static const char regexp_folded_non_boundary[] =
  "(?:(?<=[\\w\\x{17f}\\x{212a}])(?=[\\w\\x{17f}\\x{212a}])"
  "|(?<![\\w\\x{17f}\\x{212a}])(?![\\w\\x{17f}\\x{212a}]))";

typedef struct {
  char *data;
  size_t capacity;
  size_t length;
  bool plain_line_anchors;
  bool line_anchors;
  bool legacy_caseless;
  bool unbounded_lookbehind;
  bool lookbehind_callouts;
  bool record_bodies;
  bool failed;
  uint32_t body_count;
  regexp_lookbehind_body_t *bodies;
} regexp_pattern_builder_t;

static const struct {
  uint32_t cp;
  const char *utf8;
  const char *pcre2;
  uint8_t partners;
} regexp_legacy_caseless_fixes[] = {
  { 0xDF, "\xC3\x9F", "(?-i:\xC3\x9F)", 1 << 1 },
  { 0x1E9E, "\xE1\xBA\x9E", "(?-i:\xE1\xBA\x9E)", 1 << 0 },
  { 0x2126, "\xE2\x84\xA6", "(?-i:\xE2\x84\xA6)", 1 << 4 | 1 << 5 },
  { 0x212B, "\xE2\x84\xAB", "(?-i:\xE2\x84\xAB)", 1 << 6 | 1 << 7 },
  { 0x3C9, "\xCF\x89", "(?-i:[\xCF\x89\xCE\xA9])", 1 << 2 },
  { 0x3A9, "\xCE\xA9", "(?-i:[\xCF\x89\xCE\xA9])", 1 << 2 },
  { 0xE5, "\xC3\xA5", "(?-i:[\xC3\xA5\xC3\x85])", 1 << 3 },
  { 0xC5, "\xC3\x85", "(?-i:[\xC3\xA5\xC3\x85])", 1 << 3 },
};

static constexpr size_t REGEXP_LEGACY_CASELESS_FIX_COUNT =
  sizeof(regexp_legacy_caseless_fixes) / sizeof(regexp_legacy_caseless_fixes[0]);

static int regexp_legacy_caseless_index(uint32_t cp) {
  if (cp < 0xC5) return -1;
  for (size_t i = 0; i < REGEXP_LEGACY_CASELESS_FIX_COUNT; i++)
    if (regexp_legacy_caseless_fixes[i].cp == cp) return (int)i;
  return -1;
}

static bool regexp_hex_value(const char *src, size_t src_len, size_t at, size_t digits, uint32_t *out) {
  if (at + digits > src_len) return false;
  uint32_t value = 0;
  for (size_t k = 0; k < digits; k++) {
    char c = src[at + k];
    if (!ant_ascii_is_xdigit(c)) return false;
    value = value * 16 + (uint32_t)(c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10);
  }
  *out = value;
  return true;
}

static bool regexp_legacy_atom(const char *src, size_t src_len, size_t at, bool in_class, uint32_t *cp, size_t *next) {
  unsigned char c = (unsigned char)src[at];
  if (c != '\\') {
    utf8proc_int32_t decoded = c;
    utf8proc_ssize_t n = c < 0x80 ? 1 : utf8_next((const utf8proc_uint8_t *)src + at, (utf8proc_ssize_t)(src_len - at), &decoded);
    *cp = decoded < 0 ? c : (uint32_t)decoded;
    *next = at + (n > 0 ? (size_t)n : 1);
    return true;
  }
  if (at + 1 >= src_len) return false;
  unsigned char n = (unsigned char)src[at + 1];
  if (n >= 0x80) return regexp_legacy_atom(src, src_len, at + 1, in_class, cp, next);
  if (n == 'u' && regexp_hex_value(src, src_len, at + 2, 4, cp)) { *next = at + 6; return true; }
  if (n == 'x' && regexp_hex_value(src, src_len, at + 2, 2, cp)) { *next = at + 4; return true; }
  if (n == 'b' && !in_class) return false;
  const char *controls = strchr("tnvfrb", n);
  if (n && controls) {
    static const uint8_t control_values[] = { '\t', '\n', '\v', '\f', '\r', '\b' };
    *cp = control_values[controls - "tnvfrb"];
  } else if ((n | 0x20) >= 'a' && (n | 0x20) <= 'z') return false;
  else if (n >= '0' && n <= '9') return false;
  else *cp = n;
  *next = at + 2;
  return true;
}

static uint32_t regexp_legacy_canonicalize(uint32_t cp) {
  if (cp > 0xFFFF) return cp;
  utf8proc_int32_t upper[3];
  if (utf8_full_case_map(NULL, 0, 0, 0, (utf8proc_int32_t)cp, true, upper) != 1) return cp;
  if (upper[0] < 0 || upper[0] > 0xFFFF || (cp >= 128 && upper[0] < 128)) return cp;
  return (uint32_t)upper[0];
}

enum {
  REGEXP_LOOKBEHIND_POSITIVE = '=',
  REGEXP_LOOKBEHIND_NEGATIVE = '!',
  REGEXP_LOOKBEHIND_DOTALL   = 's',
  REGEXP_LOOKBEHIND_LINE     = '-',
  REGEXP_LOOKBEHIND_PATTERN  = '#',
  REGEXP_LOOKBEHIND_END      = '$',
  REGEXP_LOOKBEHIND_HEADER   = 2,
};

typedef struct {
  const regexp_lookbehind_t *node;
  PCRE2_SIZE end;
} regexp_lookbehind_frame_t;

static int regexp_lookbehind_body_callout(pcre2_callout_block *block, void *data);

static inline bool regexp_callout_is_lookbehind(const pcre2_callout_block *block) {
  if (!block->callout_string) return false;
  uint8_t kind = block->callout_string[0];
  return kind == REGEXP_LOOKBEHIND_POSITIVE || kind == REGEXP_LOOKBEHIND_NEGATIVE;
}

static inline bool regexp_line_terminator_ends_at(const uint8_t *subject, size_t at) {
  uint8_t ch = subject[at];
  if (ch == '\r' || ch == '\n') return true;
  return (ch == 0xa8 || ch == 0xa9) && at >= 2 && subject[at - 1] == 0x80 && subject[at - 2] == 0xe2;
}

static bool regexp_lookbehind_scan(const pcre2_callout_block *block) {
  const uint8_t *spec = block->callout_string;
  const uint8_t *subject = block->subject;
  const uint8_t *set = spec + REGEXP_LOOKBEHIND_HEADER;
  size_t set_len = block->callout_string_length - REGEXP_LOOKBEHIND_HEADER;

  bool dotall = spec[1] == REGEXP_LOOKBEHIND_DOTALL;
  bool found = false;

  for (size_t at = block->current_position; at > 0 && !found; ) {
    at--;
    if (!dotall && regexp_line_terminator_ends_at(subject, at)) break;
    found = memchr(set, subject[at], set_len) != NULL;
  }

  return found;
}

static int regexp_lookbehind_run(const regexp_lookbehind_t *node, const pcre2_callout_block *block) {
  regexp_lookbehind_frame_t frame = { node, block->current_position };
  PCRE2_SIZE length = node->prefix_only ? block->current_position : block->subject_length;
  pcre2_set_callout(node->match_ctx, regexp_lookbehind_body_callout, &frame);

  uint32_t options = PCRE2_NO_UTF_CHECK;
  int rc = pcre2_match(node->code, block->subject, length, 0, options, node->match_data, node->match_ctx);
  if (rc == PCRE2_ERROR_JIT_STACKLIMIT)
    rc = pcre2_match(node->code, block->subject, length, 0, options | PCRE2_NO_JIT, node->match_data, node->match_ctx);

  return rc;
}

static int regexp_lookbehind_callout(const pcre2_callout_block *block, const regexp_lookbehind_t *nodes, uint32_t count) {
  const uint8_t *spec = block->callout_string;
  bool wanted = spec[0] == REGEXP_LOOKBEHIND_POSITIVE;
  bool found;

  if (spec[1] == REGEXP_LOOKBEHIND_PATTERN) {
    uint32_t index = 0;
    for (size_t i = REGEXP_LOOKBEHIND_HEADER; i < block->callout_string_length; i++) index = index * 10 + (uint32_t)(spec[i] - '0');
    if (index >= count) return PCRE2_ERROR_INTERNAL;

    int rc = regexp_lookbehind_run(&nodes[index], block);
    if (rc < 0 && rc != PCRE2_ERROR_NOMATCH) return rc;
    found = rc >= 0;
  } else found = regexp_lookbehind_scan(block);

  return found == wanted ? 0 : 1;
}

static int regexp_lookbehind_body_callout(pcre2_callout_block *block, void *data) {
  const regexp_lookbehind_frame_t *frame = data;
  if (regexp_callout_is_lookbehind(block)) return regexp_lookbehind_callout(block, frame->node->nested, frame->node->nested_count);
  if (block->callout_string && block->callout_string[0] == REGEXP_LOOKBEHIND_END) return block->current_position == frame->end ? 0 : 1;
  return 0;
}

int regexp_match_callout(pcre2_callout_block *block, void *data) {
  const compiled_regex_cache_entry_t *compiled = data;
  if (regexp_callout_is_lookbehind(block))
    return regexp_lookbehind_callout(block, compiled ? compiled->lookbehinds : NULL, compiled ? compiled->lookbehind_count : 0);
  uint32_t group = block->callout_number;
  if (block->callout_string) {
    group = 0;
    for (uint32_t i = 0; compiled && i < compiled->namecount && !group; i++) {
      const regexp_group_name_t *entry = &compiled->group_names[i];
      if (
        entry->length == block->callout_string_length &&
        memcmp(entry->name, block->callout_string, entry->length) == 0 &&
        entry->group < block->capture_top && block->offset_vector[2 * entry->group] != PCRE2_UNSET
      ) group = entry->group;
    }
  }
  if (!group || group >= block->capture_top) return 0;

  PCRE2_SIZE at = block->offset_vector[2 * group], end = block->offset_vector[2 * group + 1];
  if (at == PCRE2_UNSET) return 0;
  const utf8proc_uint8_t *subject = block->subject;
  PCRE2_SIZE pos = block->current_position, len = block->subject_length;
  while (at < end) {
    if (pos >= len) return 1;
    utf8proc_int32_t a, b;
    utf8proc_ssize_t na = utf8_next(subject + at, (utf8proc_ssize_t)(end - at), &a);
    utf8proc_ssize_t nb = utf8_next(subject + pos, (utf8proc_ssize_t)(len - pos), &b);
    if (na <= 0 || nb <= 0 || a < 0 || b < 0) {
      size_t width = (size_t)utf8_char_len_at((const char *)subject, (size_t)end, (size_t)at);
      if (pos + width > len || memcmp(subject + at, subject + pos, width) != 0) return 1;
      at += width;
      pos += width;
      continue;
    }
    if (a != b && regexp_legacy_canonicalize((uint32_t)a) != regexp_legacy_canonicalize((uint32_t)b)) return 1;
    at += (PCRE2_SIZE)na;
    pos += (PCRE2_SIZE)nb;
  }
  return 0;
}

int regexp_callout_found(pcre2_callout_enumerate_block *block, void *data) {
  (void)block;
  *(bool *)data = true;
  return 1;
}

static uint8_t regexp_legacy_fixes_in_range(uint32_t lo, uint32_t hi) {
  uint8_t present = 0;
  for (size_t i = 0; i < REGEXP_LEGACY_CASELESS_FIX_COUNT; i++) {
    uint32_t cp = regexp_legacy_caseless_fixes[i].cp;
    if (cp >= lo && cp <= hi) present |= (uint8_t)(1u << i);
  }
  return present;
}

static uint8_t regexp_legacy_class_extras(const char *src, size_t src_len, size_t open, size_t *close) {
  uint8_t present = 0;
  size_t i = open + 1;
  if (i < src_len && src[i] == '^') i++;
  while (i < src_len && src[i] != ']') {
    uint32_t lo, hi;
    size_t after;
    if (!regexp_legacy_atom(src, src_len, i, true, &lo, &after)) {
      i += i + 1 < src_len ? 2 : 1;
      continue;
    }
    hi = lo;
    if (after + 1 < src_len && src[after] == '-' && src[after + 1] != ']') {
      size_t range_end;
      if (regexp_legacy_atom(src, src_len, after + 1, true, &hi, &range_end) && hi >= lo) after = range_end;
      else hi = lo;
    }
    present |= regexp_legacy_fixes_in_range(lo, hi);
    i = after;
  }
  *close = i;
  if (i >= src_len) return 0;
  uint8_t partners = 0;
  for (size_t fix = 0; fix < REGEXP_LEGACY_CASELESS_FIX_COUNT; fix++)
    if (present & (1u << fix)) partners |= regexp_legacy_caseless_fixes[fix].partners;
  return (uint8_t)(partners & ~present);
}

static size_t regexp_group_name_end(const char *src, size_t src_len, size_t open) {
  size_t end = open;
  while (end < src_len && src[end] != '>') end++;
  return end;
}

static size_t regexp_class_end(const char *src, size_t src_len, size_t open, bool v_flag) {
  int depth = 0;
  for (size_t i = open; i < src_len; i++) {
    if (src[i] == '\\') i++;
    else if (src[i] == '[' && (v_flag || depth == 0)) depth++;
    else if (src[i] == ']' && --depth == 0) return i;
  }
  return src_len;
}

static bool regexp_next_group_name(
  const char *src, size_t src_len, bool v_flag,
  size_t *at, size_t *start, size_t *end
) {
  for (size_t i = *at; i + 3 < src_len; i++) {
    if (src[i] == '\\') { i++; continue; }
    if (src[i] == '[') { i = regexp_class_end(src, src_len, i, v_flag); continue; }
    if (src[i] != '(' || src[i + 1] != '?' || src[i + 2] != '<' || src[i + 3] == '=' || src[i + 3] == '!') continue;
    *start = i + 3;
    *end = regexp_group_name_end(src, src_len, i + 3);
    *at = *end;
    return *end < src_len;
  }
  return false;
}

static uint32_t regexp_name_next_cp(const char *src, size_t end, size_t *at) {
  size_t i = *at;
  uint32_t cp, low;
  if (src[i] == '\\' && i + 2 < end && src[i + 1] == 'u') {
    if (src[i + 2] == '{') {
      for (cp = 0, i += 3; i < end && src[i] != '}'; i++)
        cp = cp * 16 + (uint32_t)(src[i] <= '9' ? src[i] - '0' : (src[i] | 0x20) - 'a' + 10);
      *at = i + 1;
      return cp;
    }
    if (regexp_hex_value(src, end, i + 2, 4, &cp)) {
      i += 6;
      if (
        cp >= 0xD800 && cp <= 0xDBFF && i + 1 < end && src[i] == '\\' && src[i + 1] == 'u' &&
        regexp_hex_value(src, end, i + 2, 4, &low) && low >= 0xDC00 && low <= 0xDFFF
      ) {
        cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
        i += 6;
      }
      *at = i;
      return cp;
    }
  }
  utf8proc_int32_t decoded;
  *at = i + (size_t)utf8_next((const utf8proc_uint8_t *)src + i, (utf8proc_ssize_t)(end - i), &decoded);
  return decoded < 0 ? (unsigned char)src[i] : (uint32_t)decoded;
}

static regexp_name_span_t regexp_name_span(const char *src, size_t start, size_t end) {
  regexp_name_span_t span = { .start = start, .end = end, .hash = 0xcbf29ce484222325ull };
  span.escaped = memchr(src + start, '\\', end - start) != NULL;
  for (size_t at = start; at < end; ) {
    char utf8[4];
    const char *bytes = src + at;
    int width = 1;
    if (span.escaped) {
      width = utf8_encode(regexp_name_next_cp(src, end, &at), utf8);
      bytes = utf8;
    } else at++;
    for (int i = 0; i < width; i++) span.hash = (span.hash ^ (unsigned char)bytes[i]) * 0x100000001b3ull;
  }
  return span;
}

void regexp_name_spans_init(regexp_name_spans_t *spans, const char *src, size_t src_len, bool v_flag) {
  *spans = (regexp_name_spans_t){ .capacity = 16 };
  spans->items = spans->inline_items;
  size_t at = 0, start, end;
  while (regexp_next_group_name(src, src_len, v_flag, &at, &start, &end)) {
    if (spans->count == spans->capacity) {
      uint32_t capacity = spans->capacity * 2;
      regexp_name_span_t *items = spans->items == spans->inline_items
        ? malloc(sizeof(*items) * capacity)
        : realloc(spans->items, sizeof(*items) * capacity);
      if (!items) return;
      if (spans->items == spans->inline_items) memcpy(items, spans->inline_items, sizeof(spans->inline_items));
      spans->items = items;
      spans->capacity = capacity;
    }
    spans->items[spans->count++] = regexp_name_span(src, start, end);
  }
}

void regexp_name_spans_free(regexp_name_spans_t *spans) {
  if (spans->items != spans->inline_items) free(spans->items);
}

static bool regexp_name_spans_equal(const char *src, const regexp_name_span_t *a, const regexp_name_span_t *b) {
  size_t a_at = a->start, b_at = b->start;
  if (a->hash != b->hash) return false;
  if (!a->escaped && !b->escaped)
    return a->end - a_at == b->end - b_at && memcmp(src + a_at, src + b_at, a->end - a_at) == 0;
  while (a_at < a->end && b_at < b->end)
    if (regexp_name_next_cp(src, a->end, &a_at) != regexp_name_next_cp(src, b->end, &b_at)) return false;
  return a_at == a->end && b_at == b->end;
}

static int regexp_name_spans_ordinal(const char *src, const regexp_name_spans_t *spans, size_t start, size_t end) {
  regexp_name_span_t name = regexp_name_span(src, start, end);
  for (uint32_t i = 0; i < spans->count; i++)
    if (regexp_name_spans_equal(src, &spans->items[i], &name)) return (int)i;
  return -1;
}

static size_t regexp_name_ordinal_digits(char *out, uint32_t ordinal) {
  char digits[10];
  size_t count = 0;
  do digits[count++] = (char)('0' + ordinal % 10); while ((ordinal /= 10));
  for (size_t i = 0; i < count; i++) out[i] = digits[count - 1 - i];
  return count;
}

size_t regexp_name_span_decode(const char *src, const regexp_name_span_t *span, char *out) {
  if (!span->escaped) {
    memcpy(out, src + span->start, span->end - span->start);
    return span->end - span->start;
  }
  size_t length = 0;
  for (size_t at = span->start; at < span->end; )
    length += (size_t)utf8_encode(regexp_name_next_cp(src, span->end, &at), out + length);
  return length;
}

typedef struct {
  size_t depth;
  uint8_t flags;
} regexp_modifier_scope_t;

static bool regexp_has_modifier_group(const char *src, size_t src_len) {
  const char *end = src + src_len;
  for (const char *at = src; (at = memchr(at, '?', (size_t)(end - at))); at++) {
    if (at == src || at[-1] != '(' || at + 1 == end) continue;
    if (at[1] == 'i' || at[1] == 'm' || at[1] == 's' || at[1] == '-') return true;
  }
  return false;
}

static uint8_t regexp_group_flags(const char *src, size_t src_len, size_t open, uint8_t flags) {
  if (open + 1 >= src_len || src[open + 1] != '?') return flags;
  uint8_t scoped = flags;
  bool removing = false;
  for (size_t i = open + 2; i < src_len; i++) {
    uint8_t bit;
    switch (src[i]) {
      case 'i': bit = REGEXP_FLAG_IGNORE_CASE; break;
      case 'm': bit = REGEXP_FLAG_MULTILINE; break;
      case 's': bit = REGEXP_FLAG_DOTALL; break;
      case '-': removing = true; continue;
      case ':': return scoped;
      default: return flags;
    }
    scoped = removing ? (uint8_t)(scoped & ~bit) : (uint8_t)(scoped | bit);
  }
  return flags;
}

typedef struct {
  size_t start;
  size_t length;
  size_t close;
} regexp_lookbehind_atom_t;

static bool regexp_lookbehind_atom(const char *src, size_t len, size_t at, uint8_t flags, regexp_lookbehind_atom_t *atom) {
  if (at >= len || (flags & (REGEXP_FLAG_IGNORE_CASE | REGEXP_FLAG_UNICODE_SET))) return false;

  bool cls = src[at] == '[';
  if (!cls && (at + 4 > len || memcmp(src + at + 1, ".*)", 3) != 0)) return false;

  const char *special = cls ? "\\\"-^[" : "\\\"^$.*+?()[]{}|";
  size_t start = at + cls, end = start;

  while (end < len && (!cls || src[end] != ']')) {
    unsigned char ch = (unsigned char)src[end];
    if (ch < 32 || ch >= 127 || strchr(special, ch)) return false;
    end++;
    if (!cls) break;
  }

  size_t tail = end + cls;
  if (end == start || tail + 3 > len || memcmp(src + tail, ".*)", 3) != 0) return false;

  *atom = (regexp_lookbehind_atom_t){ start, end - start, tail + 2 };
  return true;
}

typedef struct {
  size_t at;
  size_t end;
  bool optional;
} regexp_assertion_repeat_t;

static size_t regexp_group_close(const char *src, size_t len, size_t open, bool v_flag) {
  size_t depth = 0;
  for (size_t i = open + 1; i < len; i++) {
    if (src[i] == '\\') i++;
    else if (src[i] == '[') i = regexp_class_end(src, len, i, v_flag);
    else if (src[i] == '(') depth++;
    else if (src[i] == ')' && depth-- == 0) return i;
  }
  return len;
}

static bool regexp_assertion_repeat(const char *src, size_t len, size_t at, regexp_assertion_repeat_t *repeat) {
  if (at >= len) return false;
  size_t end = at + 1;
  bool optional = src[at] == '*' || src[at] == '?';

  if (src[at] == '{') {
    size_t digits = at + 1;
    while (digits < len && src[digits] >= '0' && src[digits] <= '9') digits++;
    if (digits == at + 1) return false;

    optional = true;
    for (size_t i = at + 1; i < digits; i++) optional &= src[i] == '0';

    end = digits;
    if (end < len && src[end] == ',') end++;
    while (end < len && src[end] >= '0' && src[end] <= '9') end++;
    if (end >= len || src[end] != '}') return false;
    end++;
  } else if (!optional && src[at] != '+') return false;

  if (end < len && src[end] == '?') end++;
  *repeat = (regexp_assertion_repeat_t){ at, end, optional };
  return true;
}

typedef struct {
  size_t close;
  bool prefix_only;
  bool variable;
} regexp_lookbehind_span_t;

static bool regexp_repeat_is_variable(const char *src, size_t len, size_t at) {
  if (src[at] != '{') return src[at] == '*' || src[at] == '+' || src[at] == '?';

  size_t comma = at + 1;
  while (comma < len && src[comma] >= '0' && src[comma] <= '9') comma++;
  if (comma == at + 1 || comma >= len || src[comma] != ',') return false;

  size_t close = comma + 1;
  while (close < len && src[close] >= '0' && src[close] <= '9') close++;
  if (close >= len || src[close] != '}') return false;

  size_t min_len = comma - at - 1, max_len = close - comma - 1;
  return min_len != max_len || memcmp(src + at + 1, src + comma + 1, min_len) != 0;
}

static bool regexp_lookbehind_body_end(const char *src, size_t len, size_t open, bool v_flag, regexp_lookbehind_span_t *span) {
  size_t depth = 0;
  *span = (regexp_lookbehind_span_t){ .prefix_only = true };

  for (size_t i = open + 4; i < len; i++) {
    char ch = src[i];
    if (ch == '\\') {
      if (++i >= len) return false;
      char escaped = src[i];
      if ((escaped >= '1' && escaped <= '9') || escaped == 'k') return false;
      if (escaped == 'b' || escaped == 'B') span->prefix_only = false;
      continue;
    }

    if (ch == '[') { i = regexp_class_end(src, len, i, v_flag); continue; }
    if (ch == '$') span->prefix_only = false;
    if (ch == ')') {
      if (depth-- == 0) { span->close = i; return true; }
      continue;
    }

    if (ch != '(') {
      span->variable |= ch == '|' || regexp_repeat_is_variable(src, len, i);
      continue;
    }

    if (i + 2 >= len || src[i + 1] != '?') return false;
    char kind = src[i + 2];
    if (kind == '<' && (i + 3 >= len || (src[i + 3] != '=' && src[i + 3] != '!'))) return false;
    if (kind == '=' || kind == '!') span->prefix_only = false;
    i += kind == '<' ? 3 : 2;
    depth++;
  }

  return false;
}

static bool regexp_builder_add_body(regexp_pattern_builder_t *builder, size_t start, size_t length, uint8_t flags, bool prefix_only) {
  uint32_t index = builder->body_count++;
  if (!builder->record_bodies) return true;
  if (start > UINT32_MAX || length > UINT32_MAX) return false;

  regexp_lookbehind_body_t *grown = realloc(builder->bodies, ((size_t)index + 1) * sizeof(*grown));
  if (!grown) return false;

  grown[index] = (regexp_lookbehind_body_t){ (uint32_t)start, (uint32_t)length, flags, prefix_only };
  builder->bodies = grown;
  return true;
}

static void js_to_pcre2_pattern_append(
  const char *src,
  size_t src_len,
  regexp_pattern_builder_t *builder,
  bool v_flag,
  uint8_t flags
) {
  bool unicode_mode = flags & (REGEXP_FLAG_UNICODE | REGEXP_FLAG_UNICODE_SET);
  bool unicode_ignore_case = (flags & REGEXP_FLAG_IGNORE_CASE) && unicode_mode;
  bool legacy_ignore_case = (flags & REGEXP_FLAG_IGNORE_CASE) && !unicode_mode;
  builder->legacy_caseless = legacy_ignore_case;
  size_t legacy_class_close = 0;
  int charclass_depth = 0;
  char *output = builder->data;
  size_t output_capacity = builder->capacity;
  size_t output_length = builder->length;
  regexp_name_spans_t names;
  bool names_ready = false;

#define REGEXP_OUT(ch) do { \
  size_t output_offset = output_length++; \
  if (output_offset < output_capacity) output[output_offset] = (ch); \
} while (0)

#define OUTS(str) do { \
  for (const char *output_str = (str); *output_str; output_str++) REGEXP_OUT(*output_str); \
} while (0)

  regexp_modifier_scope_t *scopes = NULL;
  regexp_assertion_repeat_t *repeats = NULL;
  size_t repeat_count = 0, repeat_cap = 0;
  size_t scope_count = 0, scope_cap = 0, group_depth = 0;
  bool scoped = regexp_has_modifier_group(src, src_len);

  for (size_t si = 0; si < src_len; si++) {
    if (__builtin_expect(repeat_count != 0, 0) && repeats[repeat_count - 1].at == si) {
      regexp_assertion_repeat_t repeat = repeats[--repeat_count];
      if (repeat.optional) OUTS("{0}");
      si = repeat.end - 1;
      continue;
    }

    bool lookahead = charclass_depth == 0 && src[si] == '(' && si + 2 < src_len && src[si + 1] == '?' && (src[si + 2] == '=' || src[si + 2] == '!');
    regexp_assertion_repeat_t repeat;
    if (lookahead && regexp_assertion_repeat(src, src_len, regexp_group_close(src, src_len, si, v_flag) + 1, &repeat)) {
      if (repeat_count == repeat_cap) {
        size_t grown = repeat_cap ? repeat_cap * 2 : 4;
        regexp_assertion_repeat_t *moved = realloc(repeats, grown * sizeof(*repeats));
        if (!moved) { builder->failed = true; break; }
        repeats = moved;
        repeat_cap = grown;
      }
      repeats[repeat_count++] = repeat;
    }

    if (__builtin_expect(scoped, 0) && (src[si] | 1) == ')' && charclass_depth == 0) {
      uint8_t entered = flags;
      if (src[si] == '(') {
        group_depth++;
        entered = regexp_group_flags(src, src_len, si, flags);
        if (entered != flags && scope_count == scope_cap) {
          size_t grown = scope_cap ? scope_cap * 2 : 8;
          regexp_modifier_scope_t *moved = realloc(scopes, grown * sizeof(*scopes));
          if (!moved) { builder->failed = true; break; }
          scopes = moved;
          scope_cap = grown;
        }
        if (entered != flags) scopes[scope_count++] = (regexp_modifier_scope_t){ group_depth, flags };
      } else if (group_depth > 0) {
        if (scope_count && scopes[scope_count - 1].depth == group_depth) entered = scopes[--scope_count].flags;
        group_depth--;
      }
      if (entered != flags) {
        flags = entered;
        unicode_ignore_case = (flags & REGEXP_FLAG_IGNORE_CASE) && unicode_mode;
        legacy_ignore_case = (flags & REGEXP_FLAG_IGNORE_CASE) && !unicode_mode;
        builder->legacy_caseless |= legacy_ignore_case;
      }
    }

    bool angle_group = charclass_depth == 0 && src[si] == '(' && si + 3 < src_len && src[si + 1] == '?' && src[si + 2] == '<';
    bool lookbehind = angle_group && (src[si + 3] == '=' || src[si + 3] == '!');
    regexp_lookbehind_atom_t atom;

    if (lookbehind && regexp_lookbehind_atom(src, src_len, si + 4, flags, &atom)) {
      builder->unbounded_lookbehind = true;
      OUTS("(?:(?C\"");
      REGEXP_OUT(src[si + 3] == '=' ? REGEXP_LOOKBEHIND_POSITIVE : REGEXP_LOOKBEHIND_NEGATIVE);
      REGEXP_OUT(flags & REGEXP_FLAG_DOTALL ? REGEXP_LOOKBEHIND_DOTALL : REGEXP_LOOKBEHIND_LINE);
      for (size_t k = 0; k < atom.length; k++) REGEXP_OUT(src[atom.start + k]);
      OUTS("\")");
      si = atom.close - 1;
      continue;
    }

    regexp_lookbehind_span_t body;
    if (
      lookbehind && regexp_lookbehind_body_end(src, src_len, si, v_flag, &body) &&
      (builder->lookbehind_callouts || (body.variable && !body.prefix_only))
    ) {
      char index[16];
      int digits = snprintf(index, sizeof(index), "%u", builder->body_count);
      if (!regexp_builder_add_body(builder, si + 4, body.close - si - 4, flags, body.prefix_only)) { builder->failed = true; break; }

      OUTS("(?:(?C\"");
      REGEXP_OUT(src[si + 3] == '=' ? REGEXP_LOOKBEHIND_POSITIVE : REGEXP_LOOKBEHIND_NEGATIVE);
      REGEXP_OUT(REGEXP_LOOKBEHIND_PATTERN);
      for (int k = 0; k < digits; k++) REGEXP_OUT(index[k]);
      OUTS("\")");
      si = body.close - 1;
      continue;
    }

    if (angle_group && !lookbehind) {
      size_t name_end = regexp_group_name_end(src, src_len, si + 3);
      if (!names_ready) { regexp_name_spans_init(&names, src, src_len, v_flag); names_ready = true; }
      int ordinal = name_end < src_len ? regexp_name_spans_ordinal(src, &names, si + 3, name_end) : -1;
      if (ordinal >= 0) {
        char name[16];
        size_t name_len = regexp_name_ordinal_digits(name, (uint32_t)ordinal);
        OUTS("(?<_");
        for (size_t k = 0; k < name_len; k++) REGEXP_OUT(name[k]);
        REGEXP_OUT('>');
        si = name_end;
        continue;
      }
    }

    if (src[si] == '[') {
      if (charclass_depth > 0 && !v_flag) {
        REGEXP_OUT('\\'); REGEXP_OUT('[');
        continue;
      }

      if (si + 2 < src_len && src[si + 1] == '^' && src[si + 2] == ']') {
        OUTS("[\\s\\S]");
        si += 2;
        continue;
      }

      if (si + 1 < src_len && src[si + 1] == ']') {
        OUTS("[^\\s\\S]");
        si++;
        continue;
      }

      if (legacy_ignore_case && charclass_depth == 0) {
        size_t close;
        uint8_t extras = regexp_legacy_class_extras(src, src_len, si, &close);
        if (extras) {
          bool negated = si + 1 < src_len && src[si + 1] == '^';
          OUTS(negated ? "(?:(?-i:[" : "(?:(?!(?-i:[");
          for (size_t i = 0; i < REGEXP_LEGACY_CASELESS_FIX_COUNT; i++)
            if (extras & (1u << i)) OUTS(regexp_legacy_caseless_fixes[i].utf8);
          OUTS(negated ? "])|" : "]))");
          legacy_class_close = close + 1;
        }
      }
      charclass_depth++;
      REGEXP_OUT('[');
      if (si + 1 < src_len && (src[si + 1] == ':' || src[si + 1] == '.' || src[si + 1] == '=')) {
        REGEXP_OUT('\\'); REGEXP_OUT(src[++si]);
      }
      continue;
    }
    if (src[si] == ']' && charclass_depth > 0) {
      charclass_depth--;
      REGEXP_OUT(']');
      if (legacy_class_close == si + 1) {
        REGEXP_OUT(')');
        legacy_class_close = 0;
      }
      continue;
    }

    if (!v_flag && charclass_depth > 0 && src[si] == '-' && si > 0 && src[si - 1] != '[' &&
        si + 1 < src_len && src[si + 1] != ']') {
      bool prev_is_shorthand = (si >= 2 && src[si - 2] == '\\' && is_class_shorthand(src[si - 1]));
      bool next_is_shorthand = (si + 2 < src_len && src[si + 1] == '\\' && is_class_shorthand(src[si + 2]));
      if (prev_is_shorthand || next_is_shorthand) {
        REGEXP_OUT('\\'); REGEXP_OUT('-');
        continue;
      }
      REGEXP_OUT('-');
      continue;
    }

    if (legacy_ignore_case && charclass_depth == 0 && ((unsigned char)src[si] >= 0xC3 || src[si] == '\\')) {
      uint32_t cp;
      size_t after;
      int fix = regexp_legacy_atom(src, src_len, si, false, &cp, &after) ? regexp_legacy_caseless_index(cp) : -1;
      if (fix >= 0) {
        OUTS(regexp_legacy_caseless_fixes[fix].pcre2);
        si = after - 1;
        continue;
      }
    }

    if (charclass_depth == 0 && src[si] == '.' && !(flags & REGEXP_FLAG_DOTALL)) {
      OUTS("[^\\n\\r\\x{2028}\\x{2029}]");
      continue;
    }

    if (charclass_depth == 0 && (src[si] == '^' || src[si] == '$') && (flags & REGEXP_FLAG_MULTILINE)) {
      if (src[si] == '^') builder->line_anchors = true;
      if (builder->plain_line_anchors) REGEXP_OUT(src[si]);
      else OUTS(src[si] == '^' ? "(?:^|(?<=[\\r\\x{2028}\\x{2029}]))" : "(?:$|(?=[\\r\\x{2028}\\x{2029}]))");
      continue;
    }

    if (src[si] != '\\' || si + 1 >= src_len) {
      unsigned char lead = (unsigned char)src[si];
      bool surrogate = lead == 0xED && si + 2 < src_len && (unsigned char)src[si + 1] >= 0xA0;
      bool split = lead >= 0xF0 && !unicode_mode && si + 3 < src_len;
      if (__builtin_expect(!surrogate && !split, 1)) {
        REGEXP_OUT(src[si]);
        continue;
      }

      char units[6];
      size_t unit_bytes = 3;
      if (split) unit_bytes = wtf8_split_pairs_into(src + si, 4, units);
      else memcpy(units, src + si, 3);
      for (size_t k = 0; k < unit_bytes; k += 3) {
        unsigned unit = 0xD000u | (((unsigned)units[k + 1] & 0x3F) << 6) | ((unsigned)units[k + 2] & 0x3F);
        char escape[12];
        int escape_len = snprintf(escape, sizeof(escape), "\\x{%x}", unit);
        for (int e = 0; e < escape_len; e++) REGEXP_OUT(escape[e]);
      }
      si += split ? 3 : 2;
      continue;
    }

    char next = src[si + 1];

    if (next == 'v') {
      REGEXP_OUT('\\'); REGEXP_OUT('x'); REGEXP_OUT('{'); REGEXP_OUT('0'); REGEXP_OUT('b'); REGEXP_OUT('}');
      si++;
      continue;
    }

    if (next == 'u' && unicode_mode && si + 2 < src_len && src[si + 2] == '{') {
      size_t brace_start = si + 3;
      size_t brace_end = brace_start;
      while (brace_end < src_len && src[brace_end] != '}' && ant_ascii_is_xdigit(src[brace_end])) brace_end++;
      if (brace_end < src_len && src[brace_end] == '}' && brace_end > brace_start) {
        REGEXP_OUT('\\'); REGEXP_OUT('x'); REGEXP_OUT('{');
        for (size_t k = brace_start; k < brace_end; k++) REGEXP_OUT(src[k]);
        REGEXP_OUT('}');
        si = brace_end;
        continue;
      }
    }

    if (next == 'u' && si + 5 < src_len &&
        ant_ascii_is_xdigit(src[si+2]) && ant_ascii_is_xdigit(src[si+3]) &&
        ant_ascii_is_xdigit(src[si+4]) && ant_ascii_is_xdigit(src[si+5])) {
      uint32_t high = 0, low = 0;
      if (
        unicode_mode && regexp_hex_value(src, src_len, si + 2, 4, &high) && high >= 0xD800 && high <= 0xDBFF &&
        si + 11 < src_len && src[si + 6] == '\\' && src[si + 7] == 'u' &&
        regexp_hex_value(src, src_len, si + 8, 4, &low) && low >= 0xDC00 && low <= 0xDFFF
      ) {
        char escape[16];
        int escape_len = snprintf(
          escape, sizeof(escape), "\\x{%x}", 0x10000u + ((high - 0xD800) << 10) + (low - 0xDC00)
        );
        for (int e = 0; e < escape_len; e++) REGEXP_OUT(escape[e]);
        si += 11;
        continue;
      }
      REGEXP_OUT('\\'); REGEXP_OUT('x'); REGEXP_OUT('{');
      REGEXP_OUT(src[si+2]); REGEXP_OUT(src[si+3]); REGEXP_OUT(src[si+4]); REGEXP_OUT(src[si+5]);
      REGEXP_OUT('}');
      si += 5;
      continue;
    }

    if (next == 'u') {
      si++;
      REGEXP_OUT('u');
      continue;
    }

    if (next == 'x' && si + 3 < src_len &&
        ant_ascii_is_xdigit(src[si+2]) && ant_ascii_is_xdigit(src[si+3])) {
      REGEXP_OUT('\\'); REGEXP_OUT('x'); REGEXP_OUT(src[si+2]); REGEXP_OUT(src[si+3]);
      si += 3;
      continue;
    }

    if (next == 'x') {
      si++;
      REGEXP_OUT('x');
      continue;
    }

    if (next == '0' && (si + 2 >= src_len || src[si+2] < '0' || src[si+2] > '9')) {
      REGEXP_OUT('\\'); REGEXP_OUT('x'); REGEXP_OUT('{'); REGEXP_OUT('0'); REGEXP_OUT('}');
      si++;
      continue;
    }

    if (next >= '0' && next <= '7') {
      unsigned int octal = next - '0';
      size_t advance = 1;
      if (si + 2 < src_len && src[si+2] >= '0' && src[si+2] <= '7') {
        octal = octal * 8 + (src[si+2] - '0');
        advance = 2;
        if (si + 3 < src_len && src[si+3] >= '0' && src[si+3] <= '7' && octal * 8 + (src[si+3] - '0') <= 255) {
          octal = octal * 8 + (src[si+3] - '0');
          advance = 3;
        }
      }
      
      if (advance > 1 || next == '0') {
        char hex[8];
        int hlen = snprintf(hex, sizeof(hex), "\\x{%02x}", octal);
        for (int k = 0; k < hlen; k++) REGEXP_OUT(hex[k]);
        si += advance;
        continue;
      }
    }

    if (next == 'c' && si + 2 < src_len &&
        ((src[si+2] >= 'A' && src[si+2] <= 'Z') || (src[si+2] >= 'a' && src[si+2] <= 'z'))) {
      REGEXP_OUT('\\'); REGEXP_OUT('c'); REGEXP_OUT(src[si+2]);
      si += 2;
      continue;
    }

    if (next == 'c') {
      REGEXP_OUT('\\'); REGEXP_OUT('\\'); REGEXP_OUT('c');
      si++;
      continue;
    }

    if ((next == 'p' || next == 'P') && !unicode_mode) {
      si++;
      REGEXP_OUT(next);
      continue;
    }

    if ((next == 'p' || next == 'P') && si + 2 < src_len && src[si + 2] == '{') {
      size_t brace_start = si + 3;
      size_t brace_end = brace_start;
      while (brace_end < src_len && src[brace_end] != '}') brace_end++;
      if (brace_end < src_len && src[brace_end] == '}') {
        const char *prop = &src[brace_start];
        size_t prop_len = brace_end - brace_start;
        static const struct { const char *name; const char *code; } gc_map[] = {
          {"Letter","L"},{"Cased_Letter","LC"},{"Uppercase_Letter","Lu"},
          {"Lowercase_Letter","Ll"},{"Titlecase_Letter","Lt"},
          {"Modifier_Letter","Lm"},{"Other_Letter","Lo"},
          {"Mark","M"},{"Nonspacing_Mark","Mn"},{"Spacing_Mark","Mc"},
          {"Enclosing_Mark","Me"},
          {"Number","N"},{"Decimal_Number","Nd"},{"Letter_Number","Nl"},
          {"Other_Number","No"},
          {"Punctuation","P"},{"Connector_Punctuation","Pc"},
          {"Dash_Punctuation","Pd"},{"Open_Punctuation","Ps"},
          {"Close_Punctuation","Pe"},{"Initial_Punctuation","Pi"},
          {"Final_Punctuation","Pf"},{"Other_Punctuation","Po"},
          {"Symbol","S"},{"Math_Symbol","Sm"},{"Currency_Symbol","Sc"},
          {"Modifier_Symbol","Sk"},{"Other_Symbol","So"},
          {"Separator","Z"},{"Space_Separator","Zs"},
          {"Line_Separator","Zl"},{"Paragraph_Separator","Zp"},
          {"Other","C"},{"Control","Cc"},{"Format","Cf"},
          {"Surrogate","Cs"},{"Private_Use","Co"},{"Unassigned","Cn"},
        };
        static const struct { const char *script; const char *range; } u17_scripts[] = {
          {"Sidetic",       "\\x{10940}-\\x{1095F}"},
          {"Garay",         "\\x{10D40}-\\x{10D8F}"},
          {"Gurung_Khema",  "\\x{16100}-\\x{1613F}"},
          {"Kirat_Rai",     "\\x{16D40}-\\x{16D7F}"},
          {"Ol_Onal",       "\\x{1E5D0}-\\x{1E5FF}"},
          {"Sunuwar",       "\\x{11BC0}-\\x{11BFF}"},
          {"Tulu_Tigalari", "\\x{11380}-\\x{113FF}"},
        };
        bool has_eq = (memchr(prop, '=', prop_len) != NULL);
        bool has_colon = (memchr(prop, ':', prop_len) != NULL);
        if (!has_eq && !has_colon && next == 'p' && charclass_depth == 0) {
          static const struct { const char *name; const char *exp; } sprops[] = {
            {"Emoji_Keycap_Sequence",
             "(?:\\x{23}\\x{fe0f}\\x{20e3}|\\x{2a}\\x{fe0f}\\x{20e3}|[\\x{30}-\\x{39}]\\x{fe0f}\\x{20e3})"},
            {"RGI_Emoji",
             "(?:"
             "[\\x{1f1e6}-\\x{1f1ff}]{2}"
             "|(?:(?:\\p{Emoji_Modifier_Base}\\p{Emoji_Modifier}|(?!\\p{Emoji_Modifier})\\p{Emoji_Presentation}|(?![#*0-9]|\\p{Emoji_Presentation})\\p{Emoji}\\x{fe0f})\\x{200d})+"
             "(?:\\p{Emoji_Modifier_Base}\\p{Emoji_Modifier}|(?!\\p{Emoji_Modifier})\\p{Emoji_Presentation}|(?![#*0-9]|\\p{Emoji_Presentation})\\p{Emoji}\\x{fe0f})"
             "|\\p{Emoji_Modifier_Base}\\p{Emoji_Modifier}"
             "|[#*0-9]\\x{fe0f}\\x{20e3}"
             "|\\x{1f3f4}\\x{e0067}\\x{e0062}(?:\\x{e0065}\\x{e006e}\\x{e0067}|\\x{e0073}\\x{e0063}\\x{e0074}|\\x{e0077}\\x{e006c}\\x{e0073})\\x{e007f}"
             "|\\p{Emoji_Presentation}"
             "|(?![#*0-9]|\\p{Emoji_Presentation})\\p{Emoji}\\x{fe0f}"
             ")"},
          };
          for (size_t m = 0; m < sizeof(sprops)/sizeof(sprops[0]); m++) {
            if (strlen(sprops[m].name) == prop_len && memcmp(sprops[m].name, prop, prop_len) == 0) {
              for (const char *r = sprops[m].exp; *r; r++) REGEXP_OUT(*r);
              si = brace_end;
              goto next_char;
            }
          }
        }
        if (has_eq || has_colon) {
          char sep = has_eq ? '=' : ':';
          const char *val = memchr(prop, sep, prop_len);
          if (val) {
            val++;
            size_t val_len = prop_len - (size_t)(val - prop);
            for (size_t m = 0; m < sizeof(u17_scripts)/sizeof(u17_scripts[0]); m++) {
              if (strlen(u17_scripts[m].script) == val_len &&
                  memcmp(u17_scripts[m].script, val, val_len) == 0) {
                const char *r = u17_scripts[m].range;
                REGEXP_OUT('[');
                if (next == 'P') REGEXP_OUT('^');
                for (; *r; r++) REGEXP_OUT(*r);
                REGEXP_OUT(']');
                si = brace_end;
                goto next_char;
              }
            }
          }
        }
        if (!has_eq && !has_colon) {
          static const struct { const char *name; const char *range; } rangeprops[] = {
            {"ASCII", "\\x{0}-\\x{7f}"},
            {"Any",   "\\x{0}-\\x{10ffff}"},
          };
          for (size_t m = 0; m < sizeof(rangeprops)/sizeof(rangeprops[0]); m++) {
            if (strlen(rangeprops[m].name) == prop_len && memcmp(rangeprops[m].name, prop, prop_len) == 0) {
              if (charclass_depth > 0) {
                for (const char *r = rangeprops[m].range; *r; r++) REGEXP_OUT(*r);
              } else {
                REGEXP_OUT('['); if (next == 'P') REGEXP_OUT('^');
                for (const char *r = rangeprops[m].range; *r; r++) REGEXP_OUT(*r);
                REGEXP_OUT(']');
              }
              si = brace_end;
              goto next_char;
            }
          }
        }
        const char *replacement = NULL;
        if (!has_eq && !has_colon) {
          for (size_t m = 0; m < sizeof(gc_map)/sizeof(gc_map[0]); m++) {
            if (strlen(gc_map[m].name) == prop_len &&
                memcmp(gc_map[m].name, prop, prop_len) == 0) {
              replacement = gc_map[m].code;
              break;
            }
          }
        }
        static const struct { const char *prop; const char *extra; } u17_props[] = {
          {"Emoji", "\\x{1FACD}-\\x{1FACE}\\x{1FAE9}\\x{1FAF9}"},
        };
        const char *extra_range = NULL;
        if (!has_eq && !has_colon && !replacement) {
          for (size_t m = 0; m < sizeof(u17_props)/sizeof(u17_props[0]); m++) {
            if (strlen(u17_props[m].prop) == prop_len &&
                memcmp(u17_props[m].prop, prop, prop_len) == 0) {
              extra_range = u17_props[m].extra;
              break;
            }
          }
        }
        if (extra_range && charclass_depth == 0) {
          const char *pfx = (next == 'p') ? "(?:\\p{" : "(?:\\P{";
          for (const char *r = pfx; *r; r++) REGEXP_OUT(*r);
          for (size_t k = brace_start; k < brace_end; k++) REGEXP_OUT(src[k]);
          REGEXP_OUT('}'); REGEXP_OUT('|'); REGEXP_OUT('[');
          if (next == 'P') REGEXP_OUT('^');
          for (const char *r = extra_range; *r; r++) REGEXP_OUT(*r);
          REGEXP_OUT(']'); REGEXP_OUT(')');
        } else {
          REGEXP_OUT('\\'); REGEXP_OUT(next); REGEXP_OUT('{');
          if (replacement) {
            for (const char *r = replacement; *r; r++) REGEXP_OUT(*r);
          } else {
            for (size_t k = brace_start; k < brace_end; k++) REGEXP_OUT(src[k]);
          }
          REGEXP_OUT('}');
        }
        si = brace_end;
        continue;
      }
      REGEXP_OUT('\\'); REGEXP_OUT(next);
      si++;
      continue;
    }

    if (next == 's' || next == 'S') {
      if (charclass_depth > 0) OUTS(next == 's' ? regexp_space_ranges : regexp_non_space_ranges);
      else {
        REGEXP_OUT('['); if (next == 'S') REGEXP_OUT('^');
        OUTS(regexp_space_ranges);
        REGEXP_OUT(']');
      }
      si++;
      continue;
    }

    if (unicode_ignore_case && (next == 'w' || next == 'W')) {
      if (charclass_depth > 0) OUTS(next == 'w' ? regexp_folded_word_ranges : regexp_folded_non_word_ranges);
      else {
        REGEXP_OUT('['); if (next == 'W') REGEXP_OUT('^');
        OUTS(regexp_folded_word_ranges);
        REGEXP_OUT(']');
      }
      si++;
      continue;
    }

    if (unicode_ignore_case && charclass_depth == 0 && (next == 'b' || next == 'B')) {
      OUTS(next == 'b' ? regexp_folded_boundary : regexp_folded_non_boundary);
      si++;
      continue;
    }

    if (next == 'k' && charclass_depth == 0 && si + 2 < src_len && src[si + 2] == '<') {
      size_t name_end = regexp_group_name_end(src, src_len, si + 3);
      if (!names_ready) { regexp_name_spans_init(&names, src, src_len, v_flag); names_ready = true; }
      int ordinal = name_end < src_len ? regexp_name_spans_ordinal(src, &names, si + 3, name_end) : -1;
      if (ordinal >= 0) {
        if (legacy_ignore_case) {
          OUTS("(?C\"");
          for (size_t k = si + 3; k < name_end; ) {
            char utf8[4];
            int width = utf8_encode(regexp_name_next_cp(src, name_end, &k), utf8);
            for (int w = 0; w < width; w++) REGEXP_OUT(utf8[w]);
          }
          OUTS("\")");
        }
        char name[16];
        size_t name_len = regexp_name_ordinal_digits(name, (uint32_t)ordinal);
        OUTS("\\k<_");
        for (size_t k = 0; k < name_len; k++) REGEXP_OUT(name[k]);
        REGEXP_OUT('>');
        si = name_end;
        continue;
      }
    }

    if (legacy_ignore_case && charclass_depth == 0 && next >= '1' && next <= '9') {
      unsigned group = 0;
      for (size_t k = si + 1; k < src_len && src[k] >= '0' && src[k] <= '9' && group <= 255; k++)
        group = group * 10 + (unsigned)(src[k] - '0');
      if (group <= 255) {
        char callout[12];
        int callout_len = snprintf(callout, sizeof(callout), "(?C%u)", group);
        for (int k = 0; k < callout_len; k++) REGEXP_OUT(callout[k]);
      }
    }

    if (is_pcre2_passthrough_escape(next) || (v_flag && charclass_depth > 0 && next > 0x20 && next < 0x7f && !ant_ascii_is_alnum(next))) {
      REGEXP_OUT('\\'); REGEXP_OUT(next);
      si++;
      continue;
    }

    si++;
    REGEXP_OUT(next);
    next_char:;
  }

#undef OUTS
#undef REGEXP_OUT
  free(scopes);
  free(repeats);
  if (names_ready) regexp_name_spans_free(&names);
  builder->length = output_length;
}

static void regexp_builder_put(regexp_pattern_builder_t *builder, const char *text) {
  for (; *text; text++) {
    size_t offset = builder->length++;
    if (offset < builder->capacity) builder->data[offset] = *text;
  }
}

static size_t regexp_translate(
  const char *src, size_t src_len,
  char *dst, size_t dst_size,
  uint8_t flags, uint8_t mode, regexp_pattern_traits_t *traits
) {
  bool span = mode & REGEXP_COMPILE_LOOKBEHIND_SPAN;
  regexp_pattern_builder_t builder = {
    .data = dst,
    .capacity = dst_size ? dst_size - 1 : 0,
    .plain_line_anchors = mode & REGEXP_COMPILE_PLAIN_LINE_ANCHORS,
    .lookbehind_callouts = mode & REGEXP_COMPILE_LOOKBEHIND_CALLOUTS,
    .record_bodies = traits != NULL,
  };

  if (span) regexp_builder_put(&builder, "(?:");
  js_to_pcre2_pattern_append(src, src_len, &builder, (flags & REGEXP_FLAG_UNICODE_SET) != 0, flags);
  if (span && !builder.failed) regexp_builder_put(&builder, ")(?C\"$\")");

  if (builder.failed) {
    free(builder.bodies);
    return SIZE_MAX;
  }
  if (dst_size) {
    size_t terminator = builder.length < dst_size
      ? builder.length
      : dst_size - 1;
    dst[terminator] = '\0';
  }
  if (traits) *traits = (regexp_pattern_traits_t){
    builder.line_anchors, builder.legacy_caseless, builder.unbounded_lookbehind,
    builder.lookbehind_callouts, builder.body_count, builder.bodies,
  };
  return builder.length;
}

js_cstr_t regexp_translate_cstr(
  const char *src, size_t src_len,
  char *stack_buf, size_t stack_size,
  uint8_t flags, uint8_t mode, regexp_pattern_traits_t *traits
) {
  js_cstr_t result = {0};
  size_t required = regexp_translate(
    src, src_len, stack_buf, stack_size, flags, mode, traits
  );
  if (required == SIZE_MAX) return result;
  if (required < stack_size) {
    result.ptr = stack_buf;
    result.len = required;
    return result;
  }

  char *allocated = malloc(required + 1);
  if (!allocated) return result;
  size_t translated = regexp_translate(
    src, src_len, allocated, required + 1, flags, mode, NULL
  );
  if (translated != required) {
    free(allocated);
    return result;
  }

  result.ptr = allocated;
  result.len = translated;
  result.needs_free = true;
  return result;
}

