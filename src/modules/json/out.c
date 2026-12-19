#include <float.h>
#include "json_internal.h"

void json_set_error(json_cycle_ctx *ctx, ant_value_t value) {
  ctx->has_error = true;
  ctx->error = value;
  gc_temp_root_set(ctx->error_handle, value);
}

void json_capture_error(json_cycle_ctx *ctx, ant_value_t value) {
  if (ctx->has_error) return;
  if (!is_err(value) && Ant_Exception_Pending(ctx->js))
    value = Ant_Exception_Current(ctx->js);
  json_set_error(ctx, value);
  if (Ant_Exception_Peek(ctx->js) == value) Ant_Exception_Clear(ctx->js);
}

__attribute__((noinline)) bool json_out_grow(json_out_t *o, size_t extra) {
  if (o->oom) return false;
  if (o->len + extra > JSON_OUT_MAX_BYTES) {
    o->oom = o->too_long = true;
    return false;
  }

  size_t want = o->cap;
  
  while (want < o->len + extra) {
    size_t next = want * 2;
    if (next < want) { o->oom = true; return false; }
    want = next;
  }

  bool on_heap = o->buf != o->inline_buf;
  char *next = on_heap ? realloc(o->buf, want) : malloc(want);
  if (!next) { o->oom = true; return false; }
  if (!on_heap) memcpy(next, o->buf, o->len);

  o->buf = next;
  o->cap = want;
  
  return true;
}

__attribute__((noinline)) bool json_text_escapes(const char *text, size_t len) {
  uint64_t found = 0;
  uint64_t word;

  for (size_t i = 0; i + 8 <= len; i += 8) {
    memcpy(&word, text + i, 8);
    found |= json_word_escapes(word);
  }
  memcpy(&word, text + len - 8, 8);
  return (found | json_word_escapes(word)) != 0;
}

__attribute__((noinline)) bool json_out_key_slow(json_out_t *o, const char *key, size_t key_len) {
  if (key_len > SIZE_MAX / 8) { o->oom = true; return false; }
  if (!json_out_reserve(o, utf8_json_quote_bound(key_len) + 1)) return false;

  char *p = o->buf + o->len;
  size_t quoted = utf8_json_quote_into(p, key, key_len, &o->high);
  p[quoted] = ':';
  o->len += quoted + 1;
  return true;
}

__attribute__((noinline)) char *json_write_double(char *p, double num) {
  double magnitude = fabs(num);
  if (!(magnitude <= DBL_MAX)) {
    memcpy(p, "null", 4);
    return p + 4;
  }

  double scaled = magnitude * JSON_FIXED_SCALE;
  if (scaled < JSON_FIXED_LIMIT && (double)(uint64_t)scaled == scaled && scaled / JSON_FIXED_SCALE == magnitude) {
    uint64_t units = (uint64_t)scaled;
    uint64_t fraction = json_digits_8((uint32_t)(units % JSON_FIXED_UNITS)) << 16;
    uint32_t zeros = ((uint32_t)__builtin_ctzll(fraction) >> 3) - 2;

    *p = '-';
    p = json_write_uint(p + (num < 0), units / JSON_FIXED_UNITS);
    *p++ = '.';

    fraction = __builtin_bswap64(fraction) + 0x3030303030303030ull;
    memcpy(p, &fraction, 8);
    return p + JSON_FIXED_DIGITS - zeros;
  }

  yyjson_val number = { .tag = YYJSON_TYPE_NUM | YYJSON_SUBTYPE_REAL, .uni.f64 = num };
  char *end = yyjson_write_number(&number, p);

  if (magnitude >= 1e21 || magnitude < 1e-6) {
    char *exponent = end - 2;
    while (*exponent != 'e') exponent--;
    if (exponent[1] == '-') return end;

    memmove(exponent + 2, exponent + 1, (size_t)(end - exponent - 1));
    exponent[1] = '+';
    return end + 1;
  }

  return magnitude >= 9007199254740992.0 ? end - 2 : end;
}

__attribute__((noinline)) int json_cycle_found(json_cycle_ctx *ctx, ant_value_t val, const char *key, size_t key_len) {
  char index[32];
  const char *text;
  size_t len = json_key_text(key, key_len, index, sizeof(index), &text);

  ctx->has_cycle = 1;
  ctx->cycle_start = val;
  snprintf(ctx->cycle_key, sizeof(ctx->cycle_key), "%.*s", (int)(len < sizeof(ctx->cycle_key) ? len : sizeof(ctx->cycle_key) - 1), text);
  return 1;
}

__attribute__((noinline)) bool json_cycle_grow(json_cycle_ctx *ctx) {
  int cap = ctx->stack_cap * 4;
  bool on_heap = ctx->stack != ctx->stack_inline;
  
  ant_value_t *next = on_heap
    ? realloc(ctx->stack, (size_t)cap * sizeof(*next))
    : malloc((size_t)cap * sizeof(*next));
  
  if (!next) {
    json_set_error(ctx, json_stringify_oom(ctx->js));
    return false;
  }
  
  if (!on_heap) memcpy(next, ctx->stack, (size_t)ctx->stack_size * sizeof(*next));
  ctx->stack = next;

  json_frame_t *frames = on_heap
    ? realloc(ctx->frames, (size_t)cap * sizeof(*frames))
    : malloc((size_t)cap * sizeof(*frames));

  if (!frames) {
    json_set_error(ctx, json_stringify_oom(ctx->js));
    return false;
  }

  if (!on_heap) memcpy(frames, ctx->frames, (size_t)ctx->stack_size * sizeof(*frames));
  ctx->frames = frames;
  ctx->stack_cap = cap;

  return true;
}

__attribute__((noinline)) bool json_seen_build(json_cycle_ctx *ctx) {
  size_t cap = 64;
  while (cap < (size_t)ctx->stack_size * 4) cap <<= 1;

  free(ctx->seen);
  ctx->seen = calloc(cap, sizeof(*ctx->seen));
  if (!ctx->seen) return false;

  ctx->seen_mask = cap - 1;
  for (int i = 0; i < ctx->stack_size; i++) *json_seen_find(ctx, ctx->stack[i]) = ctx->stack[i];
  return true;
}

__attribute__((noinline)) void json_seen_add(json_cycle_ctx *ctx, ant_value_t val) {
  if ((size_t)ctx->stack_size * 2 > ctx->seen_mask) json_seen_build(ctx);
  else *json_seen_find(ctx, val) = val;
}

__attribute__((noinline)) bool json_cursor_indent(json_cycle_ctx *ctx, json_cursor_t *c, json_out_t *out, int depth) {
  json_cursor_save(c, out);
  if (!json_write_indent(ctx, out, depth)) return false;
  json_cursor_load(c, out);
  return json_cursor_room(c, out);
}

bool json_write_indent(json_cycle_ctx *ctx, json_out_t *out, int depth) {
  if (!ctx->indent_len) return true;
  out->high = 0x80;
  if (!json_out_char(out, '\n')) return false;
  for (int i = 0; i < depth; i++)
    if (!json_out_write(out, ctx->indent, ctx->indent_len)) return false;
  return true;
}
