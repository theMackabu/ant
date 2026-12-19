#pragma once

#include <atomic>

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc99-designator"
#pragma clang diagnostic ignored "-Wreorder-init-list"
#pragma clang diagnostic ignored "-Wmissing-designated-field-initializers"
#pragma clang diagnostic ignored "-Wunused-parameter"

extern "C" {
#include <yyjson.h>
#include "json_internal.h"
}

#pragma clang diagnostic pop

namespace ant::json {

constexpr int MaxDepth = 2000;
constexpr size_t InlineKeys = 24;

template <class F>
struct Defer {
  F run;
  ~Defer() { run(); }
};

template <class F>
Defer(F) -> Defer<F>;

class SlotKeys {
public:
  json_slot_key_t *keys = nullptr;
  size_t count = 0;

  SlotKeys() = default;
  SlotKeys(const SlotKeys &) = delete;
  SlotKeys &operator=(const SlotKeys &) = delete;
  ~SlotKeys() { if (keys != inline_keys) free(keys); }

  bool collect(ant_t *js, ant_value_t val) {
    return json_collect_own_keys(js, val, 0, &keys, &count, inline_keys, InlineKeys);
  }

private:
  json_slot_key_t inline_keys[InlineKeys];
};

struct Sink {
  json_out_t *out;
  json_cursor_t c;

  [[gnu::always_inline]] explicit Sink(json_out_t *out) : out(out) { json_cursor_load(&c, out); }

  [[gnu::always_inline]] void flush() { json_cursor_save(&c, out); }
  [[gnu::always_inline]] void reload() { json_cursor_load(&c, out); }
  [[gnu::always_inline]] bool room() { return json_cursor_room(&c, out); }
  [[gnu::always_inline]] void put(char ch) { *c.p++ = ch; }
  [[gnu::always_inline]] size_t offset() const { return static_cast<size_t>(c.p - out->buf); }
  [[gnu::always_inline]] bool indent(json_cycle_ctx *ctx, int depth) { return json_cursor_indent(ctx, &c, out, depth); }

  [[gnu::always_inline]] json_write_t scalar(json_cycle_ctx *ctx, ant_value_t value, int in_array) {
    return json_cursor_scalar(ctx, &c, out, value, in_array);
  }
};

template <bool Pretty>
struct Fixed {
  constexpr bool pretty() const { return Pretty; }
  constexpr bool replacer() const { return false; }
};

struct Dynamic {
  bool is_pretty;
  bool has_replacer;

  bool pretty() const { return is_pretty; }
  bool replacer() const { return has_replacer; }
};

struct Key {
  const char *name;
  size_t len;
  const char *quoted = nullptr;
  size_t quoted_len = 0;
};

json_write_t write_slow(
  json_cycle_ctx *ctx, json_out_t *out, const char *key, size_t key_len,
  ant_value_t val, int in_array, int depth
);

json_write_t write_quick(
  json_cycle_ctx *ctx, json_out_t *out, const char *key, size_t key_len,
  ant_value_t val, int in_array, int depth
);

json_write_t load_member(
  json_cycle_ctx *ctx, ant_value_t val, ant_object_t *ptr, uint32_t slot, const Key &key, ant_value_t *out
);

template <class Mode>
class Members {
public:
  int depth;
  bool wrote_any;

  [[gnu::always_inline]] Members(json_cycle_ctx *ctx, Sink &sink, int depth, Mode mode, bool wrote_any = false)
    : depth(depth), wrote_any(wrote_any), ctx(ctx), sink(sink), mode(mode) {}

  [[gnu::always_inline]] json_write_t scalar(const Key &key, ant_value_t value) {
    uint8_t type = vtype(value);
    if (!mode.replacer() && (type == kTypeUndefined || type == kTypeSymbol)) return JSON_W_SKIP;

    if (!sink.room()) return JSON_W_ABORT;
    mark = sink.offset();
    if (wrote_any) sink.put(',');
    if (mode.pretty() && !sink.indent(ctx, depth)) return JSON_W_ABORT;

    if (key.quoted) {
      sink.flush();
      if (!json_out_write(sink.out, key.quoted, key.quoted_len)) return JSON_W_ABORT;
      sink.reload();
      if (!sink.room()) return JSON_W_ABORT;
    } else if (!json_cursor_key(&sink.c, sink.out, key.name, key.len)) return JSON_W_ABORT;

    if (mode.pretty()) sink.put(' ');
    if (mode.replacer()) return JSON_W_FALLBACK;

    json_write_t result = sink.scalar(ctx, value, 0);
    if (result == JSON_W_OK) wrote_any = true;
    return result;
  }

  [[gnu::always_inline]] bool finish(json_write_t result) {
    if (result == JSON_W_ABORT) return false;
    if (result == JSON_W_SKIP) sink.out->len = mark;
    else wrote_any = true;
    return true;
  }

  bool write(const Key &key, ant_value_t value) {
    json_write_t result = scalar(key, value);
    if (result == JSON_W_ABORT) return false;
    if (result != JSON_W_FALLBACK) return true;
    if (!json_ctx_pin_value(ctx, value)) return false;

    sink.flush();
    bool ok = finish(json_write_with_key(ctx, sink.out, key.name, key.len, value, 0, depth));
    sink.reload();
    return ok;
  }

  [[gnu::always_inline]] bool close() {
    if (!sink.room()) return false;
    if (mode.pretty() && wrote_any && !sink.indent(ctx, depth - 1)) return false;
    sink.put('}');
    return true;
  }

private:
  json_cycle_ctx *ctx;
  Sink &sink;
  Mode mode;
  size_t mark = 0;
};

template <class Mode>
bool write_slots(
  Members<Mode> &members, json_cycle_ctx *ctx, ant_value_t val, const json_slot_key_t *keys, size_t count
) {
  ant_object_t *ptr = js_obj_ptr(js_as_obj(val));
  for (size_t i = 0; i < count; i++) {
    Key key{ keys[i].key, intern_length(keys[i].key) };
    ant_value_t value;
    json_write_t loaded = load_member(ctx, val, ptr, keys[i].slot, key, &value);
    if (loaded == JSON_W_SKIP) continue;
    if (loaded == JSON_W_ABORT || !members.write(key, value)) return false;
  }
  return true;
}

}
