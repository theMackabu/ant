#pragma once

#include <stdlib.h>
#include <stddef.h>
#ifndef __cplusplus
#include <stddefer.h>
#endif
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <limits.h>
#include <yyjson.h>

// IWYU pragma: begin_exports
#include "cfunc.h"
#include "utf8.h"
#include "hash.h"
#include "errors.h"
#include "internal.h"
#include "keys.h"
#include "arrays.h"
#include "gc/roots.h"
#include "silver/call.h"
#include "modules/json.h"
// IWYU pragma: end_exports

static constexpr uint8_t JSON_PLAN_SLOTS = 16;
static constexpr uint32_t JSON_FIXED_DIGITS = 6;
static constexpr uint64_t JSON_FIXED_UNITS = 1000000;

static constexpr double JSON_FIXED_SCALE = 1e6;
static constexpr double JSON_FIXED_LIMIT = 1e15;

static constexpr int JSON_CYCLE_STRIDE = 32;
static constexpr int JSON_CYCLE_EAGER = INT_MAX;
static constexpr int JSON_CYCLE_PAIRS = 4096;
static constexpr int JSON_CYCLE_SCAN = 32;


static constexpr size_t JSON_NUMERIC_ARRAY_MIN = 4;
static constexpr size_t JSON_CYCLE_BYTES = 64 * 1024;
static constexpr size_t JSON_CURSOR_ROOM = 160;
static constexpr size_t JSON_CURSOR_KEY_MAX = 32;
static constexpr size_t JSON_OUT_MAX_UNITS = (size_t)ANT_STRING_MAX_LENGTH;
static constexpr size_t JSON_OUT_MAX_BYTES = JSON_OUT_MAX_UNITS * 3;

static constexpr uint32_t JSON_RAW_NATIVE_TAG = Ant_NativeTag("RAWJ");

typedef struct {
  const char *key;
  uint32_t slot;
} json_slot_key_t;

typedef struct {
  const ant_shape_t *shape;
  json_slot_key_t *keys;
  uint32_t key_count;
  uint32_t next;
  uint32_t count;
  bool wrote_any;
  bool keyed;
} json_frame_t;

typedef struct {
  ant_t *js;
  
  ant_value_t *stack;
  ant_value_t replacer_func;
  ant_value_t property_list;
  ant_value_t error;
  ant_value_t holder;
  ant_value_t cycle_start;
  
  gc_temp_root_scope_t temp_roots;
  gc_temp_root_handle_t error_handle;
  gc_temp_root_handle_t holder_handle;
  
  int stack_size;
  int stack_cap;
  int has_cycle;
  bool has_error;
  size_t indent_len;
  const char *tojson_key;
  
  struct { 
    ant_value_t proto; 
    ant_prop_loc_t loc; 
  } tojson_cache[4];
  
  uint32_t tojson_epoch;
  uint8_t tojson_count;
  uint8_t tojson_next;

  const void *plan_seen[16];
  struct json_plan_slot *plans;
  struct json_plan *plans_retired;

  json_frame_t *frames;
  ant_value_t *seen;
  size_t seen_mask;

  bool has_replacer;
  bool quick;
  bool eager;
  uint32_t clean_epoch;
  ant_value_t clean_proto[2];

  char cycle_key[128];
  char indent[64];
  ant_value_t stack_inline[32];
  json_frame_t frames_inline[32];
} json_cycle_ctx;

typedef struct {
  char *buf;
  size_t len;
  size_t cap;
  bool oom;
  bool too_long;
  uint8_t high;
  char inline_buf[512];
} json_out_t;

typedef struct {
  char *p;
  char *limit;
} json_cursor_t;

typedef enum {
  JSON_W_FALLBACK = -1,
  JSON_W_OK,
  JSON_W_SKIP,
  JSON_W_ABORT
} json_write_t;

void json_set_error(json_cycle_ctx *ctx, ant_value_t value);
void json_capture_error(json_cycle_ctx *ctx, ant_value_t value);

__attribute__((noinline)) bool json_out_grow(json_out_t *o, size_t extra);
__attribute__((noinline)) bool json_text_escapes(const char *text, size_t len);
__attribute__((noinline)) bool json_out_key_slow(json_out_t *o, const char *key, size_t key_len);

__attribute__((noinline)) char *json_write_double(char *p, double num);
__attribute__((noinline)) int json_cycle_found(json_cycle_ctx *ctx, ant_value_t val, const char *key, size_t key_len);

__attribute__((noinline)) bool json_cycle_grow(json_cycle_ctx *ctx);
__attribute__((noinline)) bool json_seen_build(json_cycle_ctx *ctx);
__attribute__((noinline)) void json_seen_add(json_cycle_ctx *ctx, ant_value_t val);
__attribute__((noinline)) bool json_cursor_indent(json_cycle_ctx *ctx, json_cursor_t *c, json_out_t *out, int depth);

bool json_write_indent(json_cycle_ctx *ctx, json_out_t *out, int depth);

typedef struct {
  const char *key;
  uint32_t key_len;
  uint32_t slot;
  uint32_t quoted_off;
  uint32_t quoted_len;
} json_plan_key_t;

typedef struct json_plan {
  ant_shape_t *shape;
  struct json_plan *next_retired;
  uint32_t count;
  uint32_t epoch;
  uint32_t key_count;
  uint32_t in_use;
  bool usable;
  uint8_t high;
  char *quoted;
  json_plan_key_t keys[];
} json_plan_t;

typedef struct json_plan_slot {
  ant_shape_t *shape;
  json_plan_t *plan;
} json_plan_slot_t;

ant_value_t js_json_raw_json(ant_params_t);
ant_value_t js_json_is_raw_json(ant_params_t);

json_plan_t *json_plan_for(json_cycle_ctx *ctx, ant_value_t val);
ant_value_t json_apply_tojson(ant_t *js, const char *key, size_t key_len, ant_value_t val, json_cycle_ctx *ctx);

ant_value_t json_apply_replacer(
  ant_t *js, const char *key, size_t key_len, 
  ant_value_t val, json_cycle_ctx *ctx
);

bool json_collect_own_keys(
  ant_t *js, ant_value_t val, uint32_t first_slot, 
  json_slot_key_t **out_keys, size_t *out_count,
  json_slot_key_t *inline_keys, size_t inline_cap
);

json_write_t json_write_with_key(
  json_cycle_ctx *ctx, json_out_t *out, const char *key, size_t key_len,
  ant_value_t val, int in_array, int depth
);

static inline bool json_value_needs_temp_root(ant_value_t value) {
  if (!is_tagged(value)) return false;
  
  static const uint32_t mask =
    (1u << kTypeString) | (1u << kTypeObject) | (1u << kTypeArray) | (1u << kTypeFunction) |
    (1u << kTypePromise) | (1u << kTypeGenerator) | (1u << kTypeSymbol) | (1u << kTypeBigInt);
    
  uint8_t t = vtype(value);
  return t < 32 && (mask >> t) & 1;
}

static inline bool json_temp_pin(gc_temp_root_scope_t *roots, ant_value_t value) {
  if (!json_value_needs_temp_root(value)) return true;
  return gc_temp_root_handle_valid(gc_temp_root_add(roots, value));
}

static inline ant_value_t json_parse_oom(ant_t *js) {
  return js_mkerr(js, "JSON.parse() failed: out of memory");
}

static inline ant_value_t json_stringify_oom(ant_t *js) {
  return js_mkerr(js, "JSON.stringify() failed: out of memory");
}

static inline bool json_has_abort(json_cycle_ctx *ctx) {
  return ctx->has_cycle || ctx->has_error;
}

static inline bool json_ctx_pin_value(json_cycle_ctx *ctx, ant_value_t value) {
  if (json_temp_pin(&ctx->temp_roots, value)) return true;
  json_set_error(ctx, json_stringify_oom(ctx->js));
  return false;
}

static inline void json_set_holder(json_cycle_ctx *ctx, ant_value_t value) {
  ctx->holder = value;
  gc_temp_root_set(ctx->holder_handle, value);
}

static inline bool json_out_reserve(json_out_t *o, size_t extra) {
  return o->len + extra <= o->cap || json_out_grow(o, extra);
}

static inline __attribute__((always_inline)) void json_cursor_load(json_cursor_t *c, const json_out_t *o) {
  c->p = o->buf + o->len;
  c->limit = o->buf + o->cap;
}

static inline __attribute__((always_inline)) void json_cursor_save(const json_cursor_t *c, json_out_t *o) {
  o->len = (size_t)(c->p - o->buf);
}

static inline __attribute__((always_inline)) bool json_cursor_room(json_cursor_t *c, json_out_t *o) {
  if (__builtin_expect((size_t)(c->limit - c->p) >= JSON_CURSOR_ROOM, 1)) return true;
  json_cursor_save(c, o);
  if (!json_out_grow(o, JSON_CURSOR_ROOM)) return false;
  json_cursor_load(c, o);
  return true;
}

static inline bool json_out_write(json_out_t *o, const char *src, size_t n) {
  if (!json_out_reserve(o, n)) return false;
  memcpy(o->buf + o->len, src, n);
  o->len += n;
  return true;
}

static inline bool json_out_char(json_out_t *o, char c) {
  if (!json_out_reserve(o, 1)) return false;
  o->buf[o->len++] = c;
  return true;
}

static inline bool json_out_quoted_raw(json_out_t *o, const char *str, size_t byte_len) {
  if (byte_len > SIZE_MAX / 8) { o->oom = true; return false; }
  if (!json_out_reserve(o, utf8_json_quote_bound(byte_len))) return false;
  o->len += utf8_json_quote_into(o->buf + o->len, str, byte_len, &o->high);
  return true;
}

static inline uint64_t json_word_special(uint64_t word) {
  const uint64_t ones = 0x0101010101010101ull;
  return (
    (word - ones * 0x20) | ((word ^ (ones * '"')) - ones) |
    ((word ^ (ones * '\\')) - ones) | word
  ) & (ones * 0x80);
}

static const uint8_t json_escape_class[256] = {
  [0x00 ... 0x1f] = 1, ['"'] = 1, ['\\'] = 1, [0xED] = 1,
};

static inline uint64_t json_word_escapes(uint64_t word) {
  const uint64_t ones = 0x0101010101010101ull;
  uint64_t quote = word ^ (ones * '"');
  uint64_t slash = word ^ (ones * '\\');
  uint64_t lead = word ^ (ones * 0xED);
  return (
    ((word - ones * 0x20) & ~word) | ((quote - ones) & ~quote) |
    ((slash - ones) & ~slash) | ((lead - ones) & ~lead)
  ) & (ones * 0x80);
}

static inline __attribute__((always_inline)) char *json_cursor_text(json_cursor_t *c, const char *text, size_t len, uint8_t *high) {
  char *p = c->p;
  char *dst = p + 1;
  uint64_t special = 0;
  p[0] = '"';

  if (len >= 8) {
    uint64_t word;
    for (size_t i = 0; i + 8 <= len; i += 8) {
      memcpy(&word, text + i, 8);
      memcpy(dst + i, &word, 8);
      special |= json_word_special(word);
    }
    memcpy(&word, text + len - 8, 8);
    memcpy(dst + len - 8, &word, 8);
    special |= json_word_special(word);
  } else if (len >= 4) {
    uint32_t head, tail;
    memcpy(&head, text, 4);
    memcpy(&tail, text + len - 4, 4);
    memcpy(dst, &head, 4);
    memcpy(dst + len - 4, &tail, 4);
    uint64_t word = head | (uint64_t)tail << 32;
    if (__builtin_expect(json_word_special(word) != 0, 0)) {
      if (json_word_escapes(word)) return NULL;
      *high = 0x80;
    }
  } else if (len) {
    uint8_t first = (uint8_t)text[0], middle = (uint8_t)text[len >> 1], last = (uint8_t)text[len - 1];
    dst[0] = (char)first;
    dst[len >> 1] = (char)middle;
    dst[len - 1] = (char)last;
    if (json_escape_class[first] | json_escape_class[middle] | json_escape_class[last]) return NULL;
    *high |= first | middle | last;
  }

  if (__builtin_expect(special != 0, 0)) {
    if (json_text_escapes(text, len)) return NULL;
    *high = 0x80;
  }

  dst[len] = '"';
  return dst + len + 1;
}

static inline __attribute__((always_inline)) bool json_cursor_key(json_cursor_t *c, json_out_t *o, const char *key, size_t key_len) {
  char *end = key_len <= JSON_CURSOR_KEY_MAX ? json_cursor_text(c, key, key_len, &o->high) : NULL;
  if (__builtin_expect(end != NULL, 1)) {
    *end = ':';
    c->p = end + 1;
    return true;
  }

  json_cursor_save(c, o);
  if (!json_out_key_slow(o, key, key_len)) return false;
  json_cursor_load(c, o);
  return json_cursor_room(c, o);
}

static inline bool json_out_quoted(ant_t *js, json_out_t *o, ant_value_t value) {
  size_t byte_len = 0;
  char *str = js_getstr(js, value, &byte_len);
  if (!str) { o->oom = true; return false; }
  return json_out_quoted_raw(o, str, byte_len);
}

static inline uint64_t json_digits_8(uint32_t value) {
  uint64_t v = value;
  v += (0x100000000ull - 10000) * ((v * 0x68DB8BBull) >> 40);
  v += (0x10000ull - 100) * (((v * 0x147Bull) >> 19) & 0x7F0000007Full);
  v += (0x100ull - 10) * (((v * 0x67ull) >> 10) & 0xF000F000F000Full);
  return v;
}

static inline uint32_t json_digit_count(uint32_t value) {
  static const uint32_t powers[9] = { 0, 10, 100, 1000, 10000, 100000, 1000000, 10000000, 100000000 };
  uint32_t guess = ((32 - (uint32_t)__builtin_clz(value | 1)) * 1233) >> 12;
  return guess + (value >= powers[guess]);
}

static inline char *json_write_uint(char *p, uint64_t u) {
  const uint64_t zeros = 0x3030303030303030ull;
  if (u < 10) {
    *p = (char)('0' + u);
    return p + 1;
  }

  uint32_t head = (uint32_t)u;
  bool wide = u >= 100000000;
  if (__builtin_expect(wide, 0)) head = (uint32_t)(u / 100000000);

  uint32_t count = json_digit_count(head);
  uint64_t text = (__builtin_bswap64(json_digits_8(head)) >> (8 * (8 - count))) + zeros;
  memcpy(p, &text, 8);
  if (__builtin_expect(!wide, 1)) return p + count;

  uint64_t tail = __builtin_bswap64(json_digits_8((uint32_t)(u % 100000000))) + zeros;
  memcpy(p + count, &tail, 8);
  return p + count + 8;
}

static inline __attribute__((always_inline)) bool json_cursor_integer(json_cursor_t *c, double num) {
  if (!(fabs(num) <= 9007199254740992.0 && (double)(int64_t)num == num)) return false;

  char *p = c->p;
  int64_t as_int = (int64_t)num;
  uint64_t u = (uint64_t)as_int;

  if (as_int < 0) {
    *p++ = '-';
    u = 0 - u;
  }

  c->p = json_write_uint(p, u);
  return true;
}

static inline __attribute__((always_inline)) void json_cursor_number(json_cursor_t *c, double num) {
  if (__builtin_expect(json_cursor_integer(c, num), 1)) return;
  c->p = json_write_double(c->p, num);
}

static inline bool json_out_number(json_out_t *o, double num) {
  json_cursor_t c;
  json_cursor_load(&c, o);
  if (!json_cursor_room(&c, o)) return false;

  json_cursor_number(&c, num);
  json_cursor_save(&c, o);
  return true;
}

static inline size_t json_key_text(const char *key, size_t key_len, char *index_buf, size_t index_cap, const char **out) {
  if (key) {
    *out = key;
    return key_len;
  }
  *out = index_buf;
  return uint_to_str(index_buf, index_cap, (uint64_t)key_len);
}

static inline size_t json_seen_slot(const json_cycle_ctx *ctx, ant_value_t val) {
  return (size_t)(ant_hash_word(val) >> 32) & ctx->seen_mask;
}

static inline ant_value_t *json_seen_find(const json_cycle_ctx *ctx, ant_value_t val) {
  size_t slot = json_seen_slot(ctx, val);
  while (ctx->seen[slot] && ctx->seen[slot] != val) slot = (slot + 1) & ctx->seen_mask;
  return &ctx->seen[slot];
}

static inline bool json_cycle_seen(json_cycle_ctx *ctx, ant_value_t val) {
  if (ctx->seen || (ctx->stack_size > JSON_CYCLE_SCAN && json_seen_build(ctx))) return *json_seen_find(ctx, val) == val;
  for (int i = 0; i < ctx->stack_size; i++) if (ctx->stack[i] == val) return true;
  return false;
}

static inline int json_cycle_check(json_cycle_ctx *ctx, ant_value_t val, const char *key, size_t key_len) {
  return json_cycle_seen(ctx, val) ? json_cycle_found(ctx, val, key, key_len) : 0;
}

static inline bool json_cycle_push(json_cycle_ctx *ctx, ant_value_t val) {
  if (ctx->stack_size >= ctx->stack_cap && !json_cycle_grow(ctx)) return false;
  ctx->stack[ctx->stack_size++] = val;
  if (__builtin_expect(ctx->seen != NULL, 0)) json_seen_add(ctx, val);
  return true;
}

static inline void json_cycle_pop(json_cycle_ctx *ctx) {
  if (ctx->stack_size <= 0) return;
  ant_value_t val = ctx->stack[--ctx->stack_size];
  if (__builtin_expect(ctx->seen != NULL, 0)) *json_seen_find(ctx, val) = 0;
}

static inline ant_value_t json_snapshot_keys(ant_t *js, ant_value_t value) {
  if (!is_special_object(value)) return Ant_Array_Create(js);
  return js_own_property_keys(js, value, false, true);
}

static inline __attribute__((always_inline)) json_write_t json_cursor_scalar(
  json_cycle_ctx *ctx, json_cursor_t *c, json_out_t *out, ant_value_t val, int in_array
) {
  uint8_t type = vtype(val);
  bool ok;

  if (__builtin_expect(type == kTypeNumber, 1)) {
    json_cursor_number(c, Ant_Value_AsNumberUnchecked(val));
    return JSON_W_OK;
  }

  switch (type) {
    case kTypeString: {
      const ant_flat_string_t *flat = ant_str_flat_ptr(val);
      if (!flat && str_is_heap_rope(val)) flat = ant_str_flat_ptr(rope_cached_flat(val));

      char *end = flat && flat->len <= JSON_CURSOR_KEY_MAX ? json_cursor_text(c, flat->bytes, flat->len, &out->high) : NULL;
      if (end) {
        c->p = end;
        return JSON_W_OK;
      }

      json_cursor_save(c, out);
      ok = flat ? json_out_quoted_raw(out, flat->bytes, flat->len) : json_out_quoted(ctx->js, out, val);
      json_cursor_load(c, out);
      return ok ? JSON_W_OK : JSON_W_ABORT;
    }

    case kTypeBool:
      if (val != Ant_Value_True) {
        memcpy(c->p, "false", 5);
        c->p += 5;
        return JSON_W_OK;
      }
      memcpy(c->p, "true", 4);
      c->p += 4;
      return JSON_W_OK;

    case kTypeUndefined:
    case kTypeSymbol:
      if (!in_array) return JSON_W_SKIP;
      [[fallthrough]];

    case kTypeNull:
      memcpy(c->p, "null", 4);
      c->p += 4;
      return JSON_W_OK;

    default: return JSON_W_FALLBACK;
  }
}

static inline json_write_t json_write_scalar(json_cycle_ctx *ctx, json_out_t *out, ant_value_t val, int in_array) {
  json_cursor_t c;
  json_cursor_load(&c, out);
  if (!json_cursor_room(&c, out)) return JSON_W_ABORT;

  json_write_t result = json_cursor_scalar(ctx, &c, out, val, in_array);
  json_cursor_save(&c, out);
  return result;
}

static inline uint32_t json_plan_count(const ant_object_t *ptr) {
  uint32_t count = ant_shape_count(ptr->shape);
  return count > ptr->prop_count ? ptr->prop_count : count;
}

static inline bool json_is_raw(ant_value_t value) {
  return vtype(value) == kTypeObject && ((const ant_object_t *)vptr(value))->native_tag == JSON_RAW_NATIVE_TAG;
}
