#include "writer.hh"

namespace ant::json {

namespace {

struct HolderScope {
  json_cycle_ctx *ctx;
  ant_value_t saved;

  HolderScope(json_cycle_ctx *ctx, ant_value_t holder) : ctx(ctx), saved(ctx->holder) {
    if (ctx->has_replacer) json_set_holder(ctx, holder);
  }

  ~HolderScope() {
    if (ctx->has_replacer) json_set_holder(ctx, saved);
  }
};

json_write_t literal(json_out_t *out, const char *text, size_t len) {
  return json_out_write(out, text, len) ? JSON_W_OK : JSON_W_ABORT;
}

json_write_t boolean(json_out_t *out, ant_value_t value) {
  return value == Ant_Value_True ? literal(out, "true", 4) : literal(out, "false", 5);
}

json_write_t absent(json_out_t *out, int in_array) {
  return in_array ? literal(out, "null", 4) : JSON_W_SKIP;
}

json_write_t bigint(json_cycle_ctx *ctx) {
  json_capture_error(ctx, js_mkerr_typed(ctx->js, JS_ERR_TYPE, "Do not know how to serialize a BigInt"));
  return JSON_W_ABORT;
}

json_write_t write_array(json_cycle_ctx *ctx, json_out_t *out, ant_value_t val, int depth) {
  ant_t *js = ctx->js;
  ant_offset_t length = js_arr_len(js, val);

  if (!json_out_char(out, '[')) return JSON_W_ABORT;
  HolderScope holder(ctx, val);
  ant_object_t *fast = vtype(val) == kTypeArray ? array_obj_ptr(val) : nullptr;

  for (ant_offset_t i = 0; i < length; i++) {
    if (i && !json_out_char(out, ',')) return JSON_W_ABORT;
    if (!json_write_indent(ctx, out, depth + 1)) return JSON_W_ABORT;
    ant_value_t elem;

    if (
      fast && fast->flags.fast_array && fast->u.array.data &&
      i < static_cast<ant_offset_t>(fast->u.array.len) && i < static_cast<ant_offset_t>(fast->u.array.cap) &&
      !is_empty_slot(elem = fast->u.array.data[i])
    ) {
      json_write_t scalar = ctx->has_replacer ? JSON_W_FALLBACK : json_write_scalar(ctx, out, elem, 1);
      if (scalar == JSON_W_ABORT) return JSON_W_ABORT;
      if (scalar != JSON_W_FALLBACK) continue;
    } else {
      elem = js_arr_get(js, val, i);
      if (is_err(elem) || Ant_Exception_Pending(js)) {
        json_capture_error(ctx, elem);
        return JSON_W_ABORT;
      }
    }

    json_write_t w = json_write_with_key(ctx, out, nullptr, static_cast<size_t>(i), elem, 1, depth + 1);
    if (w == JSON_W_ABORT) return JSON_W_ABORT;
    if (w == JSON_W_SKIP && !json_out_write(out, "null", 4)) return JSON_W_ABORT;
  }

  if (length && !json_write_indent(ctx, out, depth)) return JSON_W_ABORT;
  return json_out_char(out, ']') ? JSON_W_OK : JSON_W_ABORT;
}

bool write_plan(
  Members<Dynamic> &members, json_cycle_ctx *ctx, json_out_t *out, ant_value_t val, json_plan_t *plan
) {
  ant_object_t *ptr = js_obj_ptr(js_as_obj(val));
  plan->in_use++;
  Defer release{[plan] { plan->in_use--; }};
  out->high |= plan->high;

  for (uint32_t i = 0; i < plan->key_count; i++) {
    const json_plan_key_t *entry = &plan->keys[i];
    Key key{ entry->key, entry->key_len, plan->quoted + entry->quoted_off, entry->quoted_len };
    ant_value_t value;

    if (ptr->shape == plan->shape && ctx->js->ic.epoch == plan->epoch) {
      value = js_prop_load(ant_prop_loc_t{ ptr, entry->slot });
    } else {
      json_write_t loaded = load_member(ctx, val, ptr, entry->slot, key, &value);
      if (loaded == JSON_W_SKIP) continue;
      if (loaded == JSON_W_ABORT) return false;
    }
    if (!members.write(key, value)) return false;
  }
  return true;
}

bool write_keys(Members<Dynamic> &members, json_cycle_ctx *ctx, ant_value_t val, ant_value_t keys) {
  ant_t *js = ctx->js;
  ant_offset_t count = js_arr_len(js, keys);

  for (ant_offset_t i = 0; i < count; i++) {
    ant_value_t key_val = js_arr_get(js, keys, i);
    size_t len = 0;
    const char *name = js_getstr(js, key_val, &len);
    if (!name) continue;

    ant_value_t value = js_getprop_fallback_len(js, val, name, len);
    if (is_err(value)) {
      json_capture_error(ctx, value);
      return false;
    }
    if (!members.write(Key{ name, len }, value)) return false;
  }
  return true;
}

bool write_members(Members<Dynamic> &members, json_cycle_ctx *ctx, json_out_t *out, ant_value_t val) {
  if (vtype(ctx->property_list) != kTypeUndefined) return write_keys(members, ctx, val, ctx->property_list);

  json_plan_t *plan = json_plan_for(ctx, val);
  if (plan) return write_plan(members, ctx, out, val, plan);

  SlotKeys slots;
  if (slots.collect(ctx->js, val)) return write_slots(members, ctx, val, slots.keys, slots.count);

  ant_value_t keys = json_snapshot_keys(ctx->js, val);
  if (is_err(keys)) {
    json_capture_error(ctx, keys);
    return false;
  }
  if (!json_ctx_pin_value(ctx, keys)) return false;
  return write_keys(members, ctx, val, keys);
}

json_write_t write_object(json_cycle_ctx *ctx, json_out_t *out, ant_value_t val, int depth) {
  if (!json_out_char(out, '{')) return JSON_W_ABORT;
  HolderScope holder(ctx, val);

  Sink sink(out);
  Members<Dynamic> members(ctx, sink, depth + 1, Dynamic{ ctx->indent_len != 0, ctx->has_replacer });
  if (!write_members(members, ctx, out, val) || !members.close()) return JSON_W_ABORT;

  sink.flush();
  return JSON_W_OK;
}

[[gnu::noinline]] json_write_t write_raw(json_cycle_ctx *ctx, json_out_t *out, ant_value_t val) {
  ant_value_t text = js_get(ctx->js, val, "rawJSON");
  if (vtype(text) != kTypeString) return literal(out, "null", 4);

  size_t len = 0;
  const char *bytes = js_getstr(ctx->js, text, &len);
  out->high = 0x80;
  return literal(out, bytes, len);
}

json_write_t write_value(
  json_cycle_ctx *ctx, json_out_t *out, const char *key, size_t key_len,
  ant_value_t val, int in_array, int depth
) {
  switch (vtype(val)) {
    case kTypeNull: return literal(out, "null", 4);
    case kTypeBool: return boolean(out, val);

    case kTypeUndefined:
    case kTypeFunction:
    case kTypeBuiltin:
    case kTypeSymbol: return absent(out, in_array);

    case kTypeBigInt: return bigint(ctx);
    case kTypeNumber: return json_out_number(out, Ant_Value_AsNumberUnchecked(val)) ? JSON_W_OK : JSON_W_ABORT;
    case kTypeString: return json_out_quoted(ctx->js, out, val) ? JSON_W_OK : JSON_W_ABORT;

    case kTypeObject:
    case kTypeArray:
    case kTypePromise:
    case kTypeGenerator: break;
    default: return literal(out, "null", 4);
  }

  ant_object_t *plain = vtype(val) == kTypeObject ? js_obj_ptr(val) : nullptr;
  if (plain && (plain->extra_slots || plain->flags.is_exotic)) {
    ant_value_t prim = js_get_slot(val, SLOT_PRIMITIVE);
    switch (vtype(prim)) {
      case kTypeNumber: return json_out_number(out, Ant_Value_AsNumberUnchecked(prim)) ? JSON_W_OK : JSON_W_ABORT;
      case kTypeString: return json_out_quoted(ctx->js, out, prim) ? JSON_W_OK : JSON_W_ABORT;
      case kTypeBool: return boolean(out, prim);
      case kTypeBigInt: return bigint(ctx);

      case kTypeNull:
        if (json_is_raw(val)) return write_raw(ctx, out, val);
        break;

      default: break;
    }
    if (plain->flags.is_exotic && is_proxy(val) && is_callable(val)) return absent(out, in_array);
  }

  if (__builtin_expect(sv_check_c_stack_overflow(ctx->js), 0)) {
    json_capture_error(ctx, Ant_Error_CreateStackOverflow(ctx->js));
    return JSON_W_ABORT;
  }

  if (json_cycle_check(ctx, val, key, key_len)) return JSON_W_ABORT;
  if (!json_cycle_push(ctx, val)) return JSON_W_ABORT;

  json_write_t result = is_array_value(val) ? write_array(ctx, out, val, depth) : write_object(ctx, out, val, depth);
  json_cycle_pop(ctx);
  return result;
}

}

json_write_t load_member(
  json_cycle_ctx *ctx, ant_value_t val, ant_object_t *ptr, uint32_t slot, const Key &key, ant_value_t *out
) {
  ant_prop_loc_t loc = { ptr, slot };
  const ant_shape_prop_t *meta = ant_shape_prop_at(ptr->shape, slot);

  if (!meta || meta->type != ANT_SHAPE_KEY_STRING || meta->key.interned != key.name) {
    loc = lkp_interned(val, key.name);
    if (!loc.obj) return JSON_W_SKIP;
    meta = ant_shape_prop_at(loc.obj->shape, loc.slot);
  }

  if (!meta || (!meta->has_getter && !meta->has_setter)) {
    *out = js_prop_load(loc);
    return JSON_W_OK;
  }

  *out = js_getprop_fallback_len(ctx->js, val, key.name, key.len);
  if (!is_err(*out)) return JSON_W_OK;
  json_capture_error(ctx, *out);
  return JSON_W_ABORT;
}

json_write_t write_slow(
  json_cycle_ctx *ctx, json_out_t *out, const char *key, size_t key_len,
  ant_value_t val, int in_array, int depth
) {
  ctx->eager = true;
  val = json_apply_tojson(ctx->js, key, key_len, val, ctx);
  if (json_has_abort(ctx)) return JSON_W_ABORT;

  val = json_apply_replacer(ctx->js, key, key_len, val, ctx);
  if (json_has_abort(ctx)) return JSON_W_ABORT;

  return write_value(ctx, out, key, key_len, val, in_array, depth);
}

}

extern "C" json_write_t json_write_with_key(
  json_cycle_ctx *ctx, json_out_t *out, const char *key, size_t key_len,
  ant_value_t val, int in_array, int depth
) {
  if (ctx->quick) {
    json_write_t quick = ant::json::write_quick(ctx, out, key, key_len, val, in_array, depth);
    if (quick != JSON_W_FALLBACK) return quick;
  }
  return ant::json::write_slow(ctx, out, key, key_len, val, in_array, depth);
}
