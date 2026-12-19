#include "writer.hh"

namespace ant::json {

namespace {

enum class Enter {
  No,
  Entered,
  Abort,
};

bool is_simple(json_cycle_ctx *ctx, const ant_shape_t *shape, uint32_t count) {
  for (uint32_t slot = 0; slot < count; slot++) {
    const ant_shape_prop_t *prop = ant_shape_prop_at(shape, slot);
    if (!prop || prop->type != ANT_SHAPE_KEY_STRING) continue;

    const char *name = prop->key.interned;
    bool indexed = static_cast<unsigned char>(name[0]) - '0' < 10;
    if (name == ctx->tojson_key || prop->has_getter || prop->has_setter || indexed) return false;
  }
  return true;
}

inline Enter enter(
  json_cycle_ctx *ctx, const ant_shape_t **simple,
  const char *key, size_t key_len, ant_value_t val, int depth, bool check
) {
  uint8_t type = vtype(val);
  if (type != kTypeObject && type != kTypeArray) return Enter::No;
  if (ctx->clean_epoch != ctx->js->ic.epoch || depth >= MaxDepth) return Enter::No;

  ant_object_t *ptr = js_obj_ptr(val);
  const ant_shape_t *shape = ptr ? ptr->shape : nullptr;
  if (!shape || ptr->flags.is_exotic) return Enter::No;

  uint32_t count;
  if (type == kTypeArray) {
    if (ptr->type_tag != kTypeArray || ptr->flags.arguments_object) return Enter::No;
    if (ant_shape_count(shape) != 0 || ant_shape_proto(shape) != ctx->clean_proto[1]) return Enter::No;
    count = ptr->u.array.len;
    shape = nullptr;
  } else {
    if (ptr->extra_slots || ant_shape_proto(shape) != ctx->clean_proto[0]) return Enter::No;
    count = ant_shape_count(shape);
    if (count > ptr->prop_count) return Enter::No;

    if (shape != *simple) {
      if (!is_simple(ctx, shape, count)) return Enter::No;
      *simple = shape;
    }
  }

  if (check && json_cycle_check(ctx, val, key, key_len)) return Enter::Abort;
  if (!json_cycle_push(ctx, val)) return Enter::Abort;

  json_frame_t *frame = &ctx->frames[ctx->stack_size - 1];
  *frame = json_frame_t{};
  frame->shape = shape;
  frame->count = count;
  return Enter::Entered;
}

int cycle_repeat(json_cycle_ctx *ctx, int verified) {
  int size = ctx->stack_size;

  if ((size - verified) <= JSON_CYCLE_PAIRS / size) {
    for (int at = verified; at < size; at++)
      for (int prior = 0; prior < at; prior++) if (ctx->stack[prior] == ctx->stack[at]) return at;
    return 0;
  }

  uint32_t cap = 64;
  while (cap < static_cast<uint32_t>(size) * 4) cap <<= 1;
  auto *table = static_cast<ant_value_t *>(calloc(cap, sizeof(ant_value_t)));
  if (!table) return -1;

  int repeat = 0;
  for (int at = 0; at < size && !repeat; at++) {
    ant_value_t val = ctx->stack[at];
    uint32_t slot = static_cast<uint32_t>((val * 0x9E3779B97F4A7C15ull) >> 32) & (cap - 1);
    while (table[slot] && table[slot] != val) slot = (slot + 1) & (cap - 1);
    if (table[slot] == val) repeat = at;
    else table[slot] = val;
  }

  free(table);
  return repeat;
}

[[gnu::noinline]] bool verify(json_cycle_ctx *ctx, int *verified) {
  int repeat = cycle_repeat(ctx, *verified);
  if (repeat < 0) {
    json_set_error(ctx, json_stringify_oom(ctx->js));
    return false;
  }
  if (!repeat) {
    *verified = ctx->stack_size;
    return true;
  }

  const json_frame_t *parent = &ctx->frames[repeat - 1];
  const ant_shape_prop_t *prop = parent->shape ? ant_shape_prop_at(parent->shape, parent->next - 1) : nullptr;

  if (prop) json_cycle_found(ctx, ctx->stack[repeat], prop->key.interned, intern_length(prop->key.interned));
  else json_cycle_found(ctx, ctx->stack[repeat], nullptr, parent->next - 1);
  return false;
}

bool expose(json_cycle_ctx *ctx, int *exposed, int *verified, int *limit) {
  if (!ctx->eager && *verified < ctx->stack_size && !verify(ctx, verified)) return false;
  ctx->eager = true;
  *limit = JSON_CYCLE_EAGER;

  for (int at = *exposed; at < ctx->stack_size; at++) {
    json_frame_t *frame = &ctx->frames[at];
    if (!json_ctx_pin_value(ctx, ctx->stack[at])) return false;
    if (!frame->shape) continue;

    size_t count = 0;
    if (!json_collect_own_keys(ctx->js, ctx->stack[at], frame->next, &frame->keys, &count, nullptr, 0)) {
      json_set_error(ctx, json_stringify_oom(ctx->js));
      return false;
    }
    frame->key_count = static_cast<uint32_t>(count);
    frame->keyed = true;
  }

  *exposed = ctx->stack_size;
  return true;
}

template <bool Pretty>
[[gnu::noinline]] bool finish_keyed(
  json_cycle_ctx *ctx, json_out_t *out, ant_value_t self, json_frame_t *frame, int depth, bool *wrote_any
) {
  json_slot_key_t *keys = frame->keys;
  frame->keyed = false;

  Sink sink(out);
  Members<Fixed<Pretty>> members(ctx, sink, depth, {}, *wrote_any);
  bool ok = write_slots(members, ctx, self, keys, frame->key_count);

  free(keys);
  *wrote_any = members.wrote_any;
  sink.flush();
  return ok;
}

template <bool Pretty>
[[gnu::noinline]] json_write_t run(
  json_cycle_ctx *ctx, json_out_t *out, const char *key, size_t key_len, ant_value_t val, int depth
) {
  ant_t *js = ctx->js;
  const ant_shape_t *simple = nullptr;
  int base = ctx->stack_size;
  int exposed = base;
  int verified = base + 1;
  int limit = ctx->eager ? JSON_CYCLE_EAGER : base + JSON_CYCLE_STRIDE;
  int low = 0;
  size_t checked = out->cap < JSON_CYCLE_BYTES ? JSON_CYCLE_BYTES : out->cap;
  bool opened = true;
  Sink sink(out);

  Enter entered = enter(ctx, &simple, key, key_len, val, depth, true);
  if (entered == Enter::No) return JSON_W_FALLBACK;
  if (entered == Enter::Abort) goto abort;

  for (;;) {
    int top = ctx->stack_size - 1;
    int level = depth + (top - base);
    json_frame_t *frame = &ctx->frames[top];
    ant_value_t self = ctx->stack[top];
    ant_object_t *ptr = js_obj_ptr(self);

    if (!sink.room()) goto abort;
    if (opened) {
      opened = false;
      sink.put(frame->shape ? '{' : '[');

      if (__builtin_expect(ctx->stack_size >= limit || out->cap > checked, 0)) {
        if (limit != JSON_CYCLE_EAGER && !verify(ctx, &verified)) goto abort;
        if (ctx->stack_size >= limit) {
          limit = ctx->stack_size * 4;
          low = limit / 8;
        }
        if (out->cap > checked) checked = out->cap;
      }
    }

    if (!frame->shape) {
      uint32_t count = frame->count;

      for (uint32_t i = frame->next; i < count; i++) {
        if (!sink.room()) goto abort;
        if (i) sink.put(',');
        if (Pretty && !sink.indent(ctx, level + 1)) goto abort;
        ant_value_t elem;

        if (
          ptr->flags.fast_array && ptr->u.array.data &&
          i < ptr->u.array.len && i < ptr->u.array.cap &&
          !is_empty_slot(elem = ptr->u.array.data[i])
        ) {
          json_write_t scalar = sink.scalar(ctx, elem, 1);
          if (scalar == JSON_W_ABORT) goto abort;
          if (scalar != JSON_W_FALLBACK) continue;

          frame->next = i + 1;
          Enter nested = enter(ctx, &simple, nullptr, i, elem, level + 1, limit == JSON_CYCLE_EAGER);
          if (nested == Enter::Entered) goto descend;
          if (nested == Enter::Abort || !expose(ctx, &exposed, &verified, &limit)) goto abort;
        } else {
          frame->next = i + 1;
          if (!expose(ctx, &exposed, &verified, &limit)) goto abort;
          elem = js_arr_get(js, self, i);
          if (is_err(elem) || Ant_Exception_Pending(js)) {
            json_capture_error(ctx, elem);
            goto abort;
          }
        }

        simple = nullptr;
        if (!json_ctx_pin_value(ctx, elem)) goto abort;

        sink.flush();
        json_write_t w = write_slow(ctx, out, nullptr, i, elem, 1, level + 1);
        if (w == JSON_W_ABORT) goto abort;
        if (w == JSON_W_SKIP && !json_out_write(out, "null", 4)) goto abort;

        sink.reload();
        frame = &ctx->frames[top];
      }

      if (!sink.room()) goto abort;
      if (Pretty && count && !sink.indent(ctx, level)) goto abort;
      sink.put(']');
      goto pop;
    }

    {
      const ant_shape_t *shape = frame->shape;
      uint32_t count = frame->count;
      Members<Fixed<Pretty>> members(ctx, sink, level + 1, {}, frame->wrote_any);

      if (frame->keyed) {
        bool wrote_any = members.wrote_any;
        sink.flush();
        if (!finish_keyed<Pretty>(ctx, out, self, frame, level + 1, &wrote_any)) goto abort;
        sink.reload();
        members.wrote_any = wrote_any;
        goto close;
      }

      for (uint32_t slot = frame->next; slot < count; slot++) {
        const ant_shape_prop_t *prop = ant_shape_prop_at(shape, slot);
        if (!prop || prop->type != ANT_SHAPE_KEY_STRING || !(prop->attrs & ANT_PROP_ATTR_ENUMERABLE)) continue;

        ant_value_t value = js_prop_load(ant_prop_loc_t{ ptr, slot });
        Key member{ prop->key.interned, intern_length(prop->key.interned) };
        json_write_t result = members.scalar(member, value);
        if (result == JSON_W_ABORT) goto abort;
        if (result != JSON_W_FALLBACK) continue;

        frame->next = slot + 1;
        Enter nested = enter(ctx, &simple, member.name, member.len, value, members.depth, limit == JSON_CYCLE_EAGER);
        if (nested == Enter::Abort) goto abort;
        if (nested == Enter::Entered) {
          ctx->frames[top].wrote_any = true;
          goto descend;
        }

        simple = nullptr;
        if (!expose(ctx, &exposed, &verified, &limit) || !json_ctx_pin_value(ctx, value)) goto abort;

        sink.flush();
        result = write_slow(ctx, out, member.name, member.len, value, 0, members.depth);
        if (!members.finish(result)) goto abort;
        ctx->frames[top].wrote_any = members.wrote_any;
        sink.reload();
        goto next;
      }

    close:
      if (!members.close()) goto abort;
    }

  pop:
    json_cycle_pop(ctx);
    if (ctx->stack_size == base) {
      sink.flush();
      return JSON_W_OK;
    }
    if (exposed > ctx->stack_size) exposed = ctx->stack_size;
    if (verified > ctx->stack_size) verified = ctx->stack_size;
    if (__builtin_expect(ctx->stack_size < low, 0)) {
      low = 0;
      if (limit != JSON_CYCLE_EAGER) {
        limit = ctx->stack_size * 4;
        if (limit <= base + JSON_CYCLE_STRIDE) limit = base + JSON_CYCLE_STRIDE;
        else low = limit / 8;
      }
    }
    continue;

  descend:
    opened = true;
  next:;
  }

abort:
  while (ctx->stack_size > base) {
    json_frame_t *frame = &ctx->frames[ctx->stack_size - 1];
    if (frame->keyed) free(frame->keys);
    json_cycle_pop(ctx);
  }
  return JSON_W_ABORT;
}

}

json_write_t write_quick(
  json_cycle_ctx *ctx, json_out_t *out, const char *key, size_t key_len,
  ant_value_t val, int in_array, int depth
) {
  json_write_t scalar = json_write_scalar(ctx, out, val, in_array);
  if (scalar != JSON_W_FALLBACK) return scalar;
  if (ctx->indent_len) return run<true>(ctx, out, key, key_len, val, depth);
  return run<false>(ctx, out, key, key_len, val, depth);
}

}
