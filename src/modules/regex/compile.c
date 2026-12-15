#include <ctype.h>

#include "regex_internal.h"

#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#endif

static int regexp_group_name_cmp(const void *a, const void *b) {
  const regexp_group_name_t *x = a, *y = b;
  return (x->group > y->group) - (x->group < y->group);
}

static regexp_group_name_t *regexp_collect_group_names(const compiled_regex_cache_entry_t *compiled) {
  uint32_t nameentrysize = 0, namecount = compiled->namecount;
  PCRE2_SPTR nametable = NULL;
  
  pcre2_pattern_info(compiled->code, PCRE2_INFO_NAMEENTRYSIZE, &nameentrysize);
  pcre2_pattern_info(compiled->code, PCRE2_INFO_NAMETABLE, (void *)&nametable);

  regexp_group_name_t *names = malloc(sizeof(*names) * namecount + compiled->pattern_len);
  if (!names) return NULL;
  
  char *chars = (char *)(names + namecount);
  regexp_name_spans_t spans;
  regexp_name_spans_init(&spans, compiled->pattern, compiled->pattern_len, (compiled->flags_mask & REGEXP_FLAG_UNICODE_SET) != 0);
  
  for (uint32_t i = 0; i < namecount; i++) {
    PCRE2_SPTR entry = nametable + (size_t)i * nameentrysize;
    uint32_t ordinal = 0;
    
    for (PCRE2_SPTR digit = entry + 3; *digit >= '0' && *digit <= '9'; digit++) ordinal = ordinal * 10 + (uint32_t)(*digit - '0');
    size_t length = ordinal < spans.count ? regexp_name_span_decode(compiled->pattern, &spans.items[ordinal], chars) : 0;
    
    names[i] = (regexp_group_name_t){
      .name = chars, .length = (uint32_t)length, 
      .group = (uint32_t)((entry[0] << 8) | entry[1]),
    };
    chars += length;
  }
  
  regexp_name_spans_free(&spans);
  qsort(names, namecount, sizeof(*names), regexp_group_name_cmp);
  
  return names;
}

ant_value_t regexp_build_named_groups_meta(ant_t *js, const compiled_regex_cache_entry_t *compiled) {
  if (compiled->namecount == 0 || !compiled->group_names) return Ant_Value_Undefined;

  ant_value_t meta = Ant_Array_Create(js);
  if (is_err(meta)) return meta;

  for (uint32_t i = 0; i < compiled->namecount; i++) {
    const regexp_group_name_t *entry = &compiled->group_names[i];
    ant_value_t name_val = js_mkstr(js, entry->name, entry->length);
    if (is_err(name_val)) return name_val;
    js_arr_push(js, meta, name_val);
    js_arr_push(js, meta, Ant_Value_FromNumber((double)entry->group));
  }

  return meta;
}

static constexpr size_t REGEXP_DEEP_STACK_MAX = (size_t)256 * 1024 * 1024;
static constexpr uint32_t REGEXP_HEAP_LIMIT_KIB = 128 * 1024;
static constexpr size_t REGEXP_SCRATCH_HEAP_KEEP = 1024 * 1024;

static void regexp_match_context_limits(pcre2_match_context *match_ctx) {
  pcre2_set_match_limit(match_ctx, UINT32_MAX);
  pcre2_set_depth_limit(match_ctx, UINT32_MAX);
  pcre2_set_heap_limit(match_ctx, REGEXP_HEAP_LIMIT_KIB);
}

__attribute__((aligned(16)))
pcre2_match_context *regex_get_match_context(ant_t *js) {
  ant_regex_state_t *state = js->regex_state;
  if (!state) return NULL;
  if (state->match_ctx) return state->match_ctx;

  state->match_ctx = pcre2_match_context_create(NULL);
  if (!state->match_ctx) return NULL;

  regexp_match_context_limits(state->match_ctx);
  state->jit_stack = pcre2_jit_stack_create(32 * 1024, 512 * 1024, NULL);
  if (state->jit_stack) {
    pcre2_jit_stack_assign(state->match_ctx, NULL, state->jit_stack);
  }

  return state->match_ctx;
}

void regexp_deep_stack_release(ant_regex_state_t *state) {
  pcre2_jit_stack_free(state->deep_stack);
  pcre2_match_context_free(state->deep_ctx);
  state->deep_stack = NULL;
  state->deep_ctx = NULL;
}

__attribute__((noinline)) int regexp_match_deep(
  ant_t *js, compiled_regex_cache_entry_t *compiled, pcre2_code *code,
  const char *str_ptr, ant_offset_t str_len, PCRE2_SIZE start_offset,
  uint32_t match_options, pcre2_match_data *match_data
) {
  ant_regex_state_t *state = js->regex_state;
  if (!state->deep_stack) {
    state->deep_ctx = pcre2_match_context_create(NULL);
    state->deep_stack = state->deep_ctx ? pcre2_jit_stack_create(1024 * 1024, REGEXP_DEEP_STACK_MAX, NULL) : NULL;
    if (!state->deep_stack) {
      regexp_deep_stack_release(state);
      return PCRE2_ERROR_NOMEMORY;
    }
    regexp_match_context_limits(state->deep_ctx);
    pcre2_jit_stack_assign(state->deep_ctx, NULL, state->deep_stack);
  }

  state->deep_used = true;
  pcre2_set_callout(state->deep_ctx, compiled->has_callouts ? regexp_match_callout : NULL, compiled);
  return pcre2_jit_match(
    code, (PCRE2_SPTR)str_ptr, str_len, start_offset, match_options, match_data, state->deep_ctx
  );
}

__attribute__((noinline, cold)) ant_value_t regexp_match_error(ant_t *js, int rc) {
  switch (rc) {
    case PCRE2_ERROR_NOMEMORY:
      return js_mkerr(js, "oom");
    case PCRE2_ERROR_JIT_STACKLIMIT:
    case PCRE2_ERROR_MATCHLIMIT:
    case PCRE2_ERROR_DEPTHLIMIT:
    case PCRE2_ERROR_HEAPLIMIT:
      return js_mkerr_typed(js, JS_ERR_RANGE, "Maximum call stack size exceeded");
    default:
      return Ant_Value_Undefined;
  }
}

ant_value_t regexp_subject_input(ant_t *js, ant_value_t subject) {
  ant_flat_string_t *flat = ant_str_flat_ptr(subject);
  if (!flat || !(flat->meta & STR_META_CODE_UNIT_VIEW)) return subject;
  if (subject == js->mutable_roots.regexp_view) return js->mutable_roots.regexp_view_source;
  return js_mkstr(js, flat->bytes, (size_t)flat->len);
}

static constexpr uint64_t REGEXP_BYTE_LOW = UINT64_C(0x0101010101010101);
static constexpr uint64_t REGEXP_BYTE_HIGH = UINT64_C(0x8080808080808080);

static inline uint64_t regexp_bytes_from(uint64_t word, unsigned char first) {
  uint64_t reach = ((word & ~REGEXP_BYTE_HIGH) + REGEXP_BYTE_LOW * (0x80 - (first & 0x7F))) & word;
  return reach & REGEXP_BYTE_HIGH;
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

static void regexp_split_pairs(const char *str, size_t len, char *out) {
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

size_t regexp_join_pairs(const char *str, size_t len, char *out) {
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

__attribute__((noinline)) ant_value_t regexp_subject_view(ant_t *js, ant_value_t str) {
  ant_offset_t len, off = regexp_vstr(js, str, &len);
  const char *bytes = (const char *)(uintptr_t)off;
  ant_flat_string_t *source = str_flat_from_bytes(bytes);
  if (source->meta & STR_META_NO_SUPPLEMENTARY) return str;

  size_t supplementary = wtf8_count_supplementary(bytes, (size_t)len);
  source->meta &= ~(STR_META_NO_SUPPLEMENTARY | STR_META_SUPPLEMENTARY);
  source->meta |= supplementary ? STR_META_SUPPLEMENTARY : STR_META_NO_SUPPLEMENTARY;
  if (!supplementary) return str;

  char *out;
  ant_value_t view = js_mkstr_utf8_reserve(js, (size_t)len + supplementary * 2, &out);
  if (is_err(view)) return view;

  regexp_split_pairs(bytes, (size_t)len, out);
  ant_flat_string_t *flat = ant_str_flat_ptr(view);
  str_flat_set_ascii_state(flat, STR_ASCII_NO);
  flat->meta |= STR_META_WTF8_CHECKED | STR_META_WTF8_VALID | STR_META_CODE_UNIT_VIEW;

  js->mutable_roots.regexp_view_source = str;
  js->mutable_roots.regexp_view = view;
  return view;
}

static uint64_t compiled_regex_key_hash(const char *pattern, size_t pattern_len, uint8_t flags_mask) {
  return ant_hash_mix(hash_key(pattern, pattern_len) ^ ant_hash_secret[0], ((uint64_t)flags_mask << 32) ^ ant_hash_secret[4]);
}

static bool compiled_regex_key_matches(
  const compiled_regex_cache_entry_t *entry,
  uint64_t key_hash,
  const char *pattern,
  size_t pattern_len,
  uint8_t flags_mask
) {
  return entry && entry->key_hash == key_hash &&
    entry->flags_mask == flags_mask &&
    entry->pattern_len == pattern_len &&
    memcmp(entry->pattern, pattern, pattern_len) == 0;
}

static void regexp_lookbehinds_free(regexp_lookbehind_t *nodes, uint32_t count) {
  for (uint32_t i = 0; i < count; i++) {
    regexp_lookbehinds_free(nodes[i].nested, nodes[i].nested_count);
    pcre2_match_context_free(nodes[i].match_ctx);
    pcre2_match_data_free(nodes[i].match_data);
    pcre2_code_free(nodes[i].code);
  }
  free(nodes);
}

static void compiled_regex_entry_free(compiled_regex_cache_entry_t *entry) {
  if (!entry) return;
  regexp_lookbehinds_free(entry->lookbehinds, entry->lookbehind_count);
  ant_shape_release(entry->lastindex_shape);
  pcre2_match_data_free(entry->scratch_match_data);
  free(entry->group_names);
  pcre2_code_free(entry->line_code);
  pcre2_code_free(entry->code);
  free(entry->pattern);
  free(entry);
}

static void compiled_regex_entry_maybe_free(
  compiled_regex_cache_entry_t *entry
) {
  if (
    entry && entry->object_refs == 0 &&
    entry->active_refs == 0 && entry->cache_refs == 0
  ) compiled_regex_entry_free(entry);
}

static bool compiled_regex_table_resize(
  compiled_regex_cache_table_t *table, size_t need
) {
  if (!table || need > REGEX_COMPILED_CACHE_MAX) return false;
  size_t cap = 64;
  while (cap < need * 2) cap <<= 1;
  if (table->cap >= cap) return true;

  compiled_regex_cache_entry_t **slots = calloc(cap, sizeof(*slots));
  if (!slots) return false;

  for (size_t i = 0; i < table->cap; i++) {
    compiled_regex_cache_entry_t *entry = table->slots[i];
    if (!entry) continue;
    size_t slot = (size_t)entry->key_hash & (cap - 1);
    while (slots[slot]) slot = (slot + 1) & (cap - 1);
    slots[slot] = entry;
  }

  free(table->slots);
  table->slots = slots;
  table->cap = cap;
  return true;
}

static compiled_regex_cache_entry_t *compiled_regex_table_lookup(
  const compiled_regex_cache_table_t *table,
  uint64_t key_hash,
  const char *pattern,
  size_t pattern_len,
  uint8_t flags_mask
) {
  if (!table || !table->slots || table->cap == 0) return NULL;
  size_t mask = table->cap - 1;
  size_t slot = (size_t)key_hash & mask;
  for (size_t probe = 0; probe < table->cap; probe++) {
    compiled_regex_cache_entry_t *entry = table->slots[slot];
    if (!entry) return NULL;
    if (compiled_regex_key_matches(
      entry, key_hash, pattern, pattern_len, flags_mask
    )) return entry;
    slot = (slot + 1) & mask;
  }
  return NULL;
}

static bool compiled_regex_table_insert(
  compiled_regex_cache_table_t *table,
  compiled_regex_cache_entry_t *entry
) {
  if (!table || !entry || table->count >= REGEX_COMPILED_CACHE_MAX)
    return false;
  if (
    !table->slots ||
    (table->count + 1) * REGEX_COMPILED_TABLE_LOAD_DEN >=
      table->cap * REGEX_COMPILED_TABLE_LOAD_NUM
  ) {
    if (!compiled_regex_table_resize(table, table->count + 1))
      return false;
  }

  size_t mask = table->cap - 1;
  size_t slot = (size_t)entry->key_hash & mask;
  for (size_t probe = 0; probe < table->cap; probe++) {
    compiled_regex_cache_entry_t *existing = table->slots[slot];
    if (!existing) {
      table->slots[slot] = entry;
      table->count++;
      return true;
    }
    if (existing == entry) return false;
    slot = (slot + 1) & mask;
  }
  return false;
}

void compiled_regex_table_clear(
  compiled_regex_cache_table_t *table
) {
  if (!table) return;
  for (size_t i = 0; i < table->cap; i++) {
    compiled_regex_cache_entry_t *entry = table->slots[i];
    if (!entry) continue;
    if (entry->cache_refs > 0) entry->cache_refs--;
    compiled_regex_entry_maybe_free(entry);
  }
  free(table->slots);
  memset(table, 0, sizeof(*table));
}

void compiled_regex_cache_rotate(ant_regex_state_t *state) {
  compiled_regex_table_clear(&state->compiled[1]);
  state->compiled[1] = state->compiled[0];
  memset(&state->compiled[0], 0, sizeof(state->compiled[0]));
}

static void compiled_regex_cache_admit_new(
  ant_regex_state_t *state,
  compiled_regex_cache_entry_t *entry
) {
  bool admitted = compiled_regex_table_insert(&state->compiled[0], entry);
  if (!admitted && state->compiled[0].count >= REGEX_COMPILED_CACHE_MAX) {
    compiled_regex_cache_rotate(state);
    admitted = compiled_regex_table_insert(&state->compiled[0], entry);
  }
  if (admitted) entry->cache_refs++;
}

static compiled_regex_cache_entry_t *compiled_regex_cache_lookup(
  ant_regex_state_t *state,
  const char *pattern,
  size_t pattern_len,
  uint8_t flags_mask,
  uint64_t key_hash
) {
  compiled_regex_cache_entry_t *entry = compiled_regex_table_lookup(
    &state->compiled[0], key_hash, pattern, pattern_len, flags_mask
  );
  if (entry) {
    return entry;
  }

  entry = compiled_regex_table_lookup(
    &state->compiled[1], key_hash, pattern, pattern_len, flags_mask
  );
  if (!entry) {
    return NULL;
  }

  if (compiled_regex_table_insert(&state->compiled[0], entry)) {
    entry->cache_refs++;
  }
  return entry;
}

static void regexp_keep_required_literal(
  compiled_regex_cache_entry_t *entry, const char *run, size_t length
) {
  if (length > REGEXP_REQUIRED_LITERAL_MAX) length = REGEXP_REQUIRED_LITERAL_MAX;
  if (length < 4 || length <= entry->required_literal_len) return;
  memcpy(entry->required_literal, run, length);
  entry->required_literal_len = (uint8_t)length;
}

static bool regex_source_literal(const char *source, size_t len, char *out, uint8_t *out_len) {
  size_t n = 0;
  
  for (size_t i = 0; i < len; i++) {
    unsigned char c = (unsigned char)source[i];
    switch (c) {
      case '^': case '$': case '.': case '*': case '+': case '?':
      case '(': case ')': case '[': case ']': case '{': case '}': case '|':
        return false;
      case '\\':
        if (++i == len) return false;
        c = (unsigned char)source[i];
        switch (c) {
          case 't': c = '\t'; break;
          case 'n': c = '\n'; break;
          case 'r': c = '\r'; break;
          case 'v': c = '\v'; break;
          case 'f': c = '\f'; break;
          default:
            if (c >= 0x80 || !ispunct(c)) return false;
        }
        break;
      default:
        break;
    }
    
    if (n == REGEXP_PLAIN_LITERAL_MAX) return false;
    out[n++] = (char)c;
  }
  
  if (n == 0) return false;
  *out_len = (uint8_t)n;
  
  return true;
}

static void regexp_find_required_literal(compiled_regex_cache_entry_t *entry) {
  if (entry->flags_mask & (REGEXP_FLAG_IGNORE_CASE | REGEXP_FLAG_UNICODE_SET)) return;
  uint32_t first_type = 0;
  pcre2_pattern_info(entry->code, PCRE2_INFO_FIRSTCODETYPE, &first_type);
  if (first_type != 0) return;

  const char *pattern = entry->pattern;
  size_t length = entry->pattern_len, run_len = 0;
  char run[REGEXP_REQUIRED_LITERAL_MAX];
  unsigned depth = 0;
  bool in_class = false;
  for (size_t i = 0; i < length; i++) {
    unsigned char c = (unsigned char)pattern[i];
    bool literal = false;
    if (c == '\\') {
      if (++i == length) goto unsupported;
      c = (unsigned char)pattern[i];
      if (c == 0 || c >= 0x80) goto unsupported;
      if (strchr("\\^$.*+?()[]{}|/-\"'", c)) literal = true;
      else if (!strchr("dDsSwWbBfnrtv", c)) goto unsupported;
    } else if (in_class) {
      if (c == '[') goto unsupported;
      if (c == ']') in_class = false;
      continue;
    } else if (c == '[') {
      size_t first = i + 1;
      if (first < length && pattern[first] == '^') first++;
      if (first == length || pattern[first] == ']') goto unsupported;
      in_class = true;
    } else if (c == '(') {
      if (i + 1 < length && pattern[i + 1] == '*') goto unsupported;
      if (i + 1 < length && pattern[i + 1] == '?') {
        if (i + 2 == length || pattern[i + 2] != ':') goto unsupported;
        i += 2;
      }
      depth++;
    } else if (c == ')') {
      if (depth == 0) goto unsupported;
      depth--;
    } else if (c == '|') {
      if (depth == 0) goto unsupported;
    } else if (c == '*' || c == '+' || c == '?' || c == '{') {
      // The preceding atom may be optional. Even a required repetition can
      // safely lose its last literal byte from this conservative candidate.
      if (run_len) run_len--;
      if (c == '{') {
        while (++i < length && pattern[i] != '}') {
          if ((pattern[i] < '0' || pattern[i] > '9') && pattern[i] != ',') goto unsupported;
        }
        if (i == length) goto unsupported;
      }
    } else if (c == ']' || c == '}') {
      goto unsupported;
    } else {
      literal = c < 0x80 && c != '.' && c != '^' && c != '$';
    }

    if (literal && depth == 0 && !in_class) {
      if (run_len < sizeof(run)) run[run_len] = (char)c;
      run_len++;
    } else {
      regexp_keep_required_literal(entry, run, run_len);
      run_len = 0;
    }
  }
  if (depth || in_class) goto unsupported;
  regexp_keep_required_literal(entry, run, run_len);
  return;

unsupported:
  entry->required_literal_len = 0;
}

static bool regexp_pattern_sees_code_units(const compiled_regex_cache_entry_t *entry) {
  if (entry->flags_mask & (REGEXP_FLAG_UNICODE | REGEXP_FLAG_UNICODE_SET)) return false;

  const unsigned char *pattern = (const unsigned char *)entry->pattern;
  size_t length = entry->pattern_len;
  bool in_class = false;
  
  for (size_t i = 0; i < length; i++) {
    unsigned char c = pattern[i];
    if (c >= 0xED) return true;
    if (c == '\\') {
      if (++i == length) break;
      c = pattern[i];
      if (c == 'S' || c == 'W' || c == 'D' || c >= 0xED) return true;
      if (c == 'u' && (i + 1 == length || !strchr("0123456789abcABC", pattern[i + 1]))) return true;
    } else if (in_class) {
      if (c == ']') in_class = false;
    } else if (c == '.') return true;
    else if (c == '[') {
      if (i + 1 < length && pattern[i + 1] == '^') return true;
      in_class = true;
    }
  }
  
  uint32_t match_empty = 0;
  pcre2_pattern_info(entry->code, PCRE2_INFO_MATCHEMPTY, &match_empty);
  
  return match_empty != 0;
}

static pcre2_code *regexp_compile_code(
  const char *pattern, size_t pattern_len, uint8_t flags_mask,
  uint8_t mode, regexp_pattern_traits_t *traits
) {
  char pcre2_pattern_stack[4096];
  regexp_pattern_traits_t found = {0};
  
  js_cstr_t pcre2_pattern = regexp_translate_cstr(
    pattern, pattern_len, pcre2_pattern_stack, sizeof(pcre2_pattern_stack),
    flags_mask, mode, &found
  );
  
  if (traits) *traits = found;
  else free(found.bodies);
  if (!pcre2_pattern.ptr) return NULL;

  uint32_t options = PCRE2_UTF | PCRE2_MATCH_UNSET_BACKREF | PCRE2_DUPNAMES | PCRE2_DOLLAR_ENDONLY;
  if (mode & REGEXP_COMPILE_LOOKBEHIND_PREFIX) options |= PCRE2_ENDANCHORED;
  bool callouts = found.unbounded_lookbehind || found.body_count || (mode & REGEXP_COMPILE_LOOKBEHIND_SPAN);
  
  if (callouts) options |= PCRE2_NO_AUTO_POSSESS;
  if (flags_mask & REGEXP_FLAG_IGNORE_CASE) options |= PCRE2_CASELESS;
  if (flags_mask & REGEXP_FLAG_MULTILINE) options |= PCRE2_MULTILINE | PCRE2_ALT_CIRCUMFLEX;
  if (flags_mask & REGEXP_FLAG_DOTALL) options |= PCRE2_DOTALL;
  if (flags_mask & REGEXP_FLAG_UNICODE_SET) options |= PCRE2_ALT_EXTENDED_CLASS;

  int errcode;
  PCRE2_SIZE erroffset;
  pcre2_compile_context *compile_ctx = pcre2_compile_context_create(NULL);
  if (!compile_ctx) {
    if (pcre2_pattern.needs_free) free((void *)pcre2_pattern.ptr);
    return NULL;
  }
  pcre2_set_newline(compile_ctx, PCRE2_NEWLINE_LF);
  pcre2_set_compile_extra_options(
    compile_ctx,
    PCRE2_EXTRA_ALLOW_SURROGATE_ESCAPES | (found.legacy_caseless ? PCRE2_EXTRA_CASELESS_RESTRICT : 0)
  );
  pcre2_code *re = pcre2_compile(
    (PCRE2_SPTR)pcre2_pattern.ptr, pcre2_pattern.len,
    options, &errcode, &erroffset, compile_ctx
  );
  pcre2_compile_context_free(compile_ctx);
  if (pcre2_pattern.needs_free) free((void *)pcre2_pattern.ptr);
  return re;
}

static pcre2_code *regexp_compile_program(
  const char *pattern, size_t pattern_len, uint8_t flags_mask, uint8_t mode,
  regexp_pattern_traits_t *traits, regexp_lookbehind_t **lookbehinds, uint32_t *lookbehind_count
);

static bool regexp_lookbehind_compile(regexp_lookbehind_t *node, const char *pattern, const regexp_lookbehind_body_t *body) {
  regexp_pattern_traits_t traits;
  uint8_t mode = body->prefix_only ? REGEXP_COMPILE_LOOKBEHIND_PREFIX : REGEXP_COMPILE_LOOKBEHIND_SPAN;

  node->prefix_only = body->prefix_only;
  node->code = regexp_compile_program(
    pattern + body->start, body->length, body->flags, mode,
    &traits, &node->nested, &node->nested_count
  );
  if (!node->code) return false;

  node->match_data = pcre2_match_data_create(1, NULL);
  node->match_ctx = pcre2_match_context_create(NULL);
  if (!node->match_data || !node->match_ctx) return false;

  pcre2_jit_compile(node->code, PCRE2_JIT_COMPLETE);
  return true;
}

static bool regexp_has_lookbehind(const char *pattern, size_t pattern_len) {
  for (size_t i = 0; i + 3 < pattern_len; i++) {
    if (pattern[i] != '(' || pattern[i + 1] != '?' || pattern[i + 2] != '<') continue;
    if (pattern[i + 3] == '=' || pattern[i + 3] == '!') return true;
  }
  return false;
}

static pcre2_code *regexp_compile_program(
  const char *pattern, size_t pattern_len, uint8_t flags_mask, uint8_t mode,
  regexp_pattern_traits_t *traits, regexp_lookbehind_t **lookbehinds, uint32_t *lookbehind_count
) {
  *lookbehinds = NULL;
  *lookbehind_count = 0;

  pcre2_code *code = regexp_compile_code(pattern, pattern_len, flags_mask, mode, traits);
  if (!code && regexp_has_lookbehind(pattern, pattern_len)) {
    free(traits->bodies);
    code = regexp_compile_code(pattern, pattern_len, flags_mask, mode | REGEXP_COMPILE_LOOKBEHIND_CALLOUTS, traits);
  }

  regexp_lookbehind_body_t *bodies = traits->bodies;
  uint32_t count = traits->body_count;
  traits->bodies = NULL;
  if (code && !count) return code;

  regexp_lookbehind_t *nodes = code ? calloc(count, sizeof(*nodes)) : NULL;
  bool ok = nodes != NULL;
  for (uint32_t i = 0; ok && i < count; i++) ok = regexp_lookbehind_compile(&nodes[i], pattern, &bodies[i]);
  free(bodies);

  if (!ok) {
    regexp_lookbehinds_free(nodes, nodes ? count : 0);
    pcre2_code_free(code);
    return NULL;
  }

  *lookbehinds = nodes;
  *lookbehind_count = count;
  return code;
}

__attribute__((noinline, cold)) bool regexp_jit_tier_up(compiled_regex_cache_entry_t *entry, size_t subject_len) {
  if (entry->interpreted_matches == 0 && subject_len < REGEXP_JIT_EAGER_SUBJECT) return false;
  entry->jit_pending = false;
  entry->jit_ready = pcre2_jit_compile(entry->code, PCRE2_JIT_COMPLETE) == 0;
  return entry->jit_ready;
}

__attribute__((noinline)) bool regexp_line_code_prepare(compiled_regex_cache_entry_t *entry) {
  if (entry->line_state == REGEXP_LINE_READY) return true;
  if (entry->line_state != REGEXP_LINE_PENDING) return false;
  
  uint32_t captures = 0, line_captures = 0;
  uint8_t mode = REGEXP_COMPILE_PLAIN_LINE_ANCHORS | (entry->lookbehind_callouts ? REGEXP_COMPILE_LOOKBEHIND_CALLOUTS : 0);
  pcre2_code *code = regexp_compile_code(entry->pattern, entry->pattern_len, entry->flags_mask, mode, NULL);
  pcre2_pattern_info(entry->code, PCRE2_INFO_CAPTURECOUNT, &captures);
  
  if (code) pcre2_pattern_info(code, PCRE2_INFO_CAPTURECOUNT, &line_captures);
  if (!code || captures != line_captures) {
    pcre2_code_free(code);
    entry->line_state = REGEXP_LINE_FAILED;
    return false;
  }
  
  entry->line_code = code;
  entry->line_jit_ready = pcre2_jit_compile(code, PCRE2_JIT_COMPLETE) == 0;
  entry->line_state = REGEXP_LINE_READY;
  
  return true;
}

static compiled_regex_cache_entry_t *compiled_regex_cache_get_or_compile(
  ant_regex_state_t *state,
  const char *pattern,
  size_t pattern_len,
  uint8_t flags_mask,
  const char **syntax_error
) {
  uint64_t key_hash = compiled_regex_key_hash(
    pattern, pattern_len, flags_mask
  );
  compiled_regex_cache_entry_t *cached = compiled_regex_cache_lookup(
    state, pattern, pattern_len, flags_mask, key_hash
  );
  if (cached) return cached;

  const char *error = regexp_pattern_syntax_error(pattern, pattern_len, flags_mask);
  if (error) {
    if (syntax_error) *syntax_error = error;
    return NULL;
  }

  regexp_pattern_traits_t traits = {0};
  regexp_lookbehind_t *lookbehinds;
  uint32_t lookbehind_count;
  pcre2_code *re = regexp_compile_program(pattern, pattern_len, flags_mask, 0, &traits, &lookbehinds, &lookbehind_count);
  if (re == NULL) return NULL;

  compiled_regex_cache_entry_t *entry = calloc(1, sizeof(compiled_regex_cache_entry_t));
  char *pattern_copy = entry ? malloc(pattern_len ? pattern_len : 1) : NULL;
  if (!pattern_copy) {
    regexp_lookbehinds_free(lookbehinds, lookbehind_count);
    pcre2_code_free(re);
    free(entry);
    return NULL;
  }
  if (pattern_len) memcpy(pattern_copy, pattern, pattern_len);

  entry->pattern = pattern_copy;
  entry->pattern_len = pattern_len;
  entry->key_hash = key_hash;
  entry->flags_mask = flags_mask;
  
  if (!(flags_mask & REGEXP_PLAIN_LITERAL_EXCLUDED_FLAGS)) {
    if (pattern_len > 1 && pattern[0] == '^')
      entry->anchored_literal = !(flags_mask & REGEXP_FLAG_MULTILINE) &&
        regex_source_literal(pattern + 1, pattern_len - 1, entry->literal, &entry->literal_len);
    else entry->plain_literal = regex_source_literal(pattern, pattern_len, entry->literal, &entry->literal_len);
    if (
      !(flags_mask & REGEXP_FLAG_UNICODE) &&
      wtf8_has_supplementary(entry->literal, entry->literal_len)
    ) entry->plain_literal = entry->anchored_literal = false;
  }
  
  entry->code = re;
  entry->code_units = regexp_pattern_sees_code_units(entry);
  entry->line_state = traits.line_anchors ? REGEXP_LINE_PENDING : REGEXP_LINE_NONE;
  
  pcre2_pattern_info(re, PCRE2_INFO_NAMECOUNT, &entry->namecount);
  if (entry->namecount) entry->group_names = regexp_collect_group_names(entry);
  
  entry->lookbehinds = lookbehinds;
  entry->lookbehind_count = lookbehind_count;
  entry->lookbehind_callouts = traits.lookbehind_callouts;
  entry->has_callouts = traits.unbounded_lookbehind || lookbehind_count;
  if (traits.legacy_caseless) pcre2_callout_enumerate(re, regexp_callout_found, &entry->has_callouts);
  
  entry->jit_pending = true;
  regexp_find_required_literal(entry);
  compiled_regex_cache_admit_new(state, entry);
  
  return entry;
}

compiled_regex_cache_entry_t *compiled_regex_cache_acquire(
  ant_t *js,
  const char *pattern,
  size_t pattern_len,
  uint8_t flags_mask,
  const char **syntax_error
) {
  ant_regex_state_t *state = js->regex_state;
  if (!state) return NULL;
  compiled_regex_cache_entry_t *entry = compiled_regex_cache_get_or_compile(
    state, pattern, pattern_len, flags_mask, syntax_error
  );
  if (entry) entry->active_refs++;
  return entry;
}

void compiled_regex_cache_release(
  compiled_regex_cache_entry_t *entry
) {
  if (!entry) return;
  Ant_Assert(entry->active_refs > 0, "active compiled regexp reference underflow");
  entry->active_refs--;
  compiled_regex_entry_maybe_free(entry);
}

__attribute__((noinline)) bool regex_match_scope_begin_slow(
  compiled_regex_cache_entry_t *entry, regex_match_scope_t *scope
) {
  if (entry->scratch_in_use) {
    scope->match_data = pcre2_match_data_create_from_pattern(entry->code, NULL);
    return scope->match_data != NULL;
  }
  entry->scratch_match_data = pcre2_match_data_create_from_pattern(entry->code, NULL);
  if (!entry->scratch_match_data) return false;
  entry->scratch_in_use = true;
  scope->match_data = entry->scratch_match_data;
  scope->borrowed = true;
  return true;
}

void regex_match_scope_end(regex_match_scope_t *scope) {
  if (!scope || !scope->match_data) return;
  
  if (scope->borrowed) {
    compiled_regex_cache_entry_t *entry = scope->compiled;
    entry->scratch_in_use = false;
    if (scope->interpreted && (
      entry->interpreted_matches == 1 ||
      pcre2_get_match_data_heapframes_size(entry->scratch_match_data) > REGEXP_SCRATCH_HEAP_KEEP
    )) {
      pcre2_match_data_free(entry->scratch_match_data);
      entry->scratch_match_data = NULL;
    }
  } else pcre2_match_data_free(scope->match_data);
  
  scope->match_data = NULL;
}

static void regexp_object_compiled_unref(ant_t *js, compiled_regex_cache_entry_t *compiled) {
  ant_regex_state_t *state = js->regex_state;
  if (state && state->live_object_data > 0) state->live_object_data--;
  if (compiled->object_refs > 0) compiled->object_refs--;
  compiled_regex_entry_maybe_free(compiled);
}

static void regexp_object_compiled_release(
  ant_t *js, ant_value_t regexp, compiled_regex_cache_entry_t *compiled
) {
  if (!compiled) return;
  js_clear_native(regexp, REGEXP_NATIVE_TAG);
  regexp_object_compiled_unref(js, compiled);
}

void regexp_object_finalize(ant_t *js, ant_object_t *obj) {
  if (obj->native_tag == REGEXP_NATIVE_TAG && obj->native_ptr && !ant_object_sidecar(obj)) {
    compiled_regex_cache_entry_t *compiled = obj->native_ptr;
    obj->native_ptr = NULL;
    obj->native_tag = 0;
    regexp_object_compiled_unref(js, compiled);
    return;
  }
  ant_value_t regexp = js_obj_from_ptr(obj);
  compiled_regex_cache_entry_t *compiled =
    js_get_native(regexp, REGEXP_NATIVE_TAG);
  regexp_object_compiled_release(js, regexp, compiled);
}

void regexp_object_compiled_detach(ant_t *js, ant_value_t regexp) {
  compiled_regex_cache_entry_t *compiled =
    js_get_native(regexp, REGEXP_NATIVE_TAG);
  regexp_object_compiled_release(js, regexp, compiled);
}

static void regexp_site_release(regexp_site_entry_t *site) {
  compiled_regex_cache_entry_t *entry = site->entry;
  *site = (regexp_site_entry_t){0};
  if (!entry) return;
  if (entry->cache_refs > 0) entry->cache_refs--;
  compiled_regex_entry_maybe_free(entry);
}

void regexp_sites_clear(ant_regex_state_t *state) {
  for (size_t i = 0; i < REGEXP_SITE_CACHE_SIZE; i++) regexp_site_release(&state->sites[i]);
}

compiled_regex_cache_entry_t *regexp_site_lookup(ant_t *js, ant_value_t source, ant_value_t flags, uint8_t flags_mask) {
  ant_regex_state_t *state = js->regex_state;
  if (!state || vtype(source) != kTypeString) return NULL;

  uint64_t epoch = gc_strings_sweep_epoch();
  regexp_site_entry_t *site = regexp_site_for(state, source);
  if (site->pattern == source && site->epoch == epoch && site->entry->flags_mask == flags_mask) return site->entry;

  ant_offset_t plen;
  const char *pattern_ptr = (const char *)(uintptr_t)vstr(js, source, &plen);
  
  compiled_regex_cache_entry_t *compiled = compiled_regex_cache_get_or_compile(state, pattern_ptr, plen, flags_mask, NULL);
  if (!compiled) return NULL;
  
  compiled->cache_refs++;
  regexp_site_release(site);
  *site = (regexp_site_entry_t){ .pattern = source, .flags = flags, .epoch = epoch, .entry = compiled };
  
  return compiled;
}

static bool regexp_compile_shared_from_object(
  ant_t *js, ant_value_t regexp_obj, int8_t flags_mask, compiled_regex_cache_entry_t **out
) {
  compiled_regex_cache_entry_t *compiled = regexp_site_lookup(js, js_get_slot(regexp_obj, SLOT_DATA), 0, flags_mask);
  if (!compiled) return false;
  *out = compiled;
  return true;
}

compiled_regex_cache_entry_t *regexp_attach_compiled(
  ant_t *js, ant_value_t regexp_obj, compiled_regex_cache_entry_t *compiled
) {
  ant_object_t *obj_ptr = js_obj_ptr(regexp_obj);
  compiled->object_refs++;
  
  ant_value_t groups_meta = regexp_build_named_groups_meta(js, compiled);
  if (is_err(groups_meta)) {
    compiled->object_refs--;
    compiled_regex_entry_maybe_free(compiled);
    return NULL;
  }

  if (obj_ptr->finalizer && obj_ptr->finalizer != regexp_object_finalize) {
    compiled->object_refs--;
    compiled_regex_entry_maybe_free(compiled);
    return NULL;
  }

  js_set_native(regexp_obj, compiled, REGEXP_NATIVE_TAG);
  if (js_get_native(regexp_obj, REGEXP_NATIVE_TAG) != compiled) {
    compiled->object_refs--;
    compiled_regex_entry_maybe_free(compiled);
    return NULL;
  }
  
  js_set_finalizer(regexp_obj, regexp_object_finalize);
  js->regex_state->live_object_data++;
  
  if (groups_meta != js_get_slot(regexp_obj, SLOT_REGEXP_NAMED_GROUPS))
    js_set_slot_wb(js, regexp_obj, SLOT_REGEXP_NAMED_GROUPS, groups_meta);
  
  return compiled;
}

compiled_regex_cache_entry_t *regex_get_or_compile(
  ant_t *js, ant_value_t regexp_obj, uint8_t flags_mask,
  compiled_regex_cache_entry_t *compiled
) {
  ant_regex_state_t *state = js->regex_state;
  if (!state) return NULL;

  if (!compiled) compiled = js_get_native(regexp_obj, REGEXP_NATIVE_TAG);
  if (compiled && compiled->flags_mask == flags_mask) return compiled;
  if (compiled) regexp_object_compiled_release(js, regexp_obj, compiled);
  if (!regexp_compile_shared_from_object(js, regexp_obj, flags_mask, &compiled)) return NULL;

  return regexp_attach_compiled(js, regexp_obj, compiled);
}
