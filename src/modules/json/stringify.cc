#include "writer.hh"

using ant::json::Defer;
using ant::json::SlotKeys;

static ant_value_t json_too_long(ant_t *js) {
  return js_mkerr_typed(js, JS_ERR_RANGE, "Invalid string length");
}

static ant_value_t json_cycle_error(ant_t *js, const json_cycle_ctx *ctx) {
  const char *ctor = ctx->cycle_start == js->global ? "global" : "Object";
  char message[384];
  snprintf(
    message, sizeof(message),
    "Converting circular structure to JSON\n"
    "    --> starting at object with constructor '%s'\n"
    "    --- property '%s' closes the circle",
    ctor,
    ctx->cycle_key
  );
  return js_mkerr_typed(js, JS_ERR_TYPE, "%s", message);
}

static inline int key_matches(const char *a, size_t a_len, const char *b, size_t b_len) {
  return a_len == b_len && memcmp(a, b, a_len) == 0;
}

static ant_value_t json_key_arg(ant_t *js, const char *key, size_t key_len) {
  char index[32];
  const char *text;
  size_t len = json_key_text(key, key_len, index, sizeof(index), &text);
  return js_mkstr(js, text, len);
}

static ant_prop_loc_t json_tojson_find_proto(ant_t *js, json_cycle_ctx *ctx, ant_value_t proto, bool *cacheable, bool *generic) {
  ant_value_t cur = proto;
  
  for (int depth = 0; is_object_type(cur); depth++) {
    if (is_proxy(cur)) {
      *cacheable = false;
      *generic = true;
      return ANT_PROP_LOC_NONE;
    }
    ant_object_t *obj = depth < MAX_PROTO_CHAIN_DEPTH ? js_obj_ptr(js_as_obj(cur)) : NULL;
    if (!obj || obj->flags.is_exotic) {
      *cacheable = false;
      return lkp_proto(js, proto, "toJSON", 6);
    }

    int32_t slot = obj->shape ? ant_shape_lookup_interned(obj->shape, ctx->tojson_key) : -1;
    if (slot >= 0) return (ant_prop_loc_t){ obj, (uint32_t)slot };

    ant_object_guard_absence(obj);
    cur = ant_object_proto(obj);
  }
  
  return ANT_PROP_LOC_NONE;
}

static ant_prop_loc_t json_tojson_lookup_proto(ant_t *js, json_cycle_ctx *ctx, ant_value_t proto, bool *generic, bool *cached) {
  if (ctx->tojson_epoch != js->ic.epoch) {
    ctx->tojson_epoch = js->ic.epoch;
    ctx->tojson_count = 0;
  }

  *cached = true;
  for (uint8_t i = 0; i < ctx->tojson_count; i++)
    if (ctx->tojson_cache[i].proto == proto) return ctx->tojson_cache[i].loc;

  bool cacheable = true;
  ant_prop_loc_t loc = json_tojson_find_proto(js, ctx, proto, &cacheable, generic);
  *cached = cacheable;
  if (!cacheable) return loc;

  uint8_t slot = ctx->tojson_count < 4 ? ctx->tojson_count++ : (ctx->tojson_next++ & 3);
  ctx->tojson_cache[slot].proto = proto;
  ctx->tojson_cache[slot].loc = loc;
  
  return loc;
}

ant_value_t json_apply_tojson(ant_t *js, const char *key, size_t key_len, ant_value_t val, json_cycle_ctx *ctx) {
  bool bigint = vtype(val) == kTypeBigInt;
  if (!bigint && !is_special_object(val)) return val;

  ant_value_t toJSON = Ant_Value_Undefined;
  bool needs_generic = bigint || is_proxy(val);
  ant_prop_loc_t found = ANT_PROP_LOC_NONE;

  if (!needs_generic) {
    found = lkp_interned(val, ctx->tojson_key);

    if (!found.obj) {
      ant_value_t proto = js_get_proto(js, val);
      bool cached = false;
      if (is_object_type(proto)) found = json_tojson_lookup_proto(js, ctx, proto, &needs_generic, &cached);

      if (cached && !found.obj && !needs_generic && vtype(val) != kTypeFunction) {
        if (ctx->clean_epoch != js->ic.epoch) {
          ctx->clean_epoch = js->ic.epoch;
          ctx->clean_proto[0] = ctx->clean_proto[1] = Ant_Value_Undefined;
        }
        ctx->clean_proto[vtype(val) == kTypeArray] = proto;
      }
    }

    if (found.obj) {
      const ant_shape_prop_t *meta = ant_shape_prop_at(found.obj->shape, found.slot);
      if (meta && (meta->has_getter || meta->has_setter)) needs_generic = true;
      else toJSON = js_prop_load(found);
    }
  }

  if (needs_generic) {
    ant_value_t generic = js_get(js, val, "toJSON");
    if (is_err(generic)) {
      json_capture_error(ctx, generic);
      return Ant_Value_Undefined;
    }
    toJSON = generic;
  }

  if (!is_callable(toJSON)) return val;
  ant_value_t key_arg = json_key_arg(js, key, key_len);
  if (is_err(key_arg)) {
    json_capture_error(ctx, key_arg);
    return Ant_Value_Undefined;
  }
  
  if (!json_ctx_pin_value(ctx, key_arg)) return Ant_Value_Undefined;
  ant_value_t args[1] = { key_arg };
  
  ant_value_t transformed = sv_vm_call(
    js->vm, js,
    toJSON, val,
    args, 1, NULL, Ant_Value_Undefined
  );
  
  if (is_err(transformed)) {
    json_capture_error(ctx, transformed);
    return Ant_Value_Undefined;
  }
  if (!json_ctx_pin_value(ctx, transformed)) return Ant_Value_Undefined;

  return transformed;
}

ant_value_t json_apply_replacer(
  ant_t *js,
  const char *key,
  size_t key_len,
  ant_value_t val,
  json_cycle_ctx *ctx
) {
  if (!ctx->has_replacer) return val;
  ant_value_t key_arg = json_key_arg(js, key, key_len);
  if (is_err(key_arg)) {
    json_capture_error(ctx, key_arg);
    return Ant_Value_Undefined;
  }
  if (!json_ctx_pin_value(ctx, key_arg)) return Ant_Value_Undefined;
  ant_value_t args[2] = { key_arg, val };
  
  ant_value_t transformed = sv_vm_call(
    js->vm, js, 
    ctx->replacer_func, ctx->holder, 
    args, 2, NULL, Ant_Value_Undefined
  );
  
  if (is_err(transformed)) {
    json_capture_error(ctx, transformed);
    return Ant_Value_Undefined;
  }
  if (!json_ctx_pin_value(ctx, transformed)) return Ant_Value_Undefined;

  return transformed;
}

static inline ant_value_t json_create_root_holder(ant_t *js, ant_value_t value, json_cycle_ctx *ctx) {
  ant_value_t holder = Ant_Object_CreateBare(js);
  if (is_err(holder)) return holder;
  if (!json_ctx_pin_value(ctx, holder)) return Ant_Value_Undefined;
  js_set(js, holder, "", value);
  return holder;
}

bool json_collect_own_keys(
  ant_t *, ant_value_t val, uint32_t first_slot, json_slot_key_t **out_keys, size_t *out_count,
  json_slot_key_t *inline_keys, size_t inline_cap
) {
  if (vtype(val) != kTypeObject || is_proxy(val)) return false;

  ant_object_t *ptr = js_obj_ptr(js_as_obj(val));
  if (!ptr || !ptr->shape || ptr->flags.is_exotic) return false;

  uint32_t count = ant_shape_count(ptr->shape);
  if (count > ptr->prop_count) count = ptr->prop_count;

  json_slot_key_t *keys = inline_keys;
  if (count > inline_cap) {
    keys = static_cast<json_slot_key_t *>(malloc(sizeof(*keys) * count));
    if (!keys) return false;
  }

  own_index_list_t indices;
  own_index_list_init(&indices);
  size_t n = 0;

  for (uint32_t i = first_slot; i < count; i++) {
    const ant_shape_prop_t *prop = ant_shape_prop_at(ptr->shape, i);
    if (!prop || prop->type != ANT_SHAPE_KEY_STRING) continue;
    if (!(prop->attrs & ANT_PROP_ATTR_ENUMERABLE)) continue;

    unsigned long index = 0;
    const char *key = prop->key.interned;
    if ((unsigned char)key[0] - '0' >= 10 || !own_key_is_array_index(key, intern_length(key), &index)) {
      keys[n++] = (json_slot_key_t){ key, i };
      continue;
    }

    if (!own_index_list_push(&indices, i, index)) {
      own_index_list_free(&indices);
      if (keys != inline_keys) free(keys);
      return false;
    }
  }

  if (indices.count) {
    own_index_keys_sort(indices.items, indices.count);
    memmove(keys + indices.count, keys, n * sizeof(*keys));
    for (uint32_t i = 0; i < indices.count; i++) {
      uint32_t slot = indices.items[i].slot;
      keys[i] = (json_slot_key_t){ ant_shape_prop_at(ptr->shape, slot)->key.interned, slot };
    }
    n += indices.count;
  }

  own_index_list_free(&indices);
  *out_keys = keys;
  *out_count = n;
  
  return true;
}

static json_plan_t *json_plan_build(ant_t *js, ant_value_t val, ant_object_t *ptr) {
  SlotKeys slots;
  if (!slots.collect(js, val)) return NULL;

  const json_slot_key_t *keys = slots.keys;
  size_t key_count = slots.count;
  auto *plan = static_cast<json_plan_t *>(calloc(1, sizeof(json_plan_t) + key_count * sizeof(json_plan_key_t)));
  if (!plan) return NULL;

  plan->shape = ptr->shape;
  ant_shape_retain(plan->shape);
  plan->count = json_plan_count(ptr);
  plan->epoch = js->ic.epoch;
  plan->key_count = (uint32_t)key_count;
  plan->usable = true;

  size_t quoted_cap = 0;
  for (size_t i = 0; i < key_count; i++) {
    const ant_shape_prop_t *meta = ant_shape_prop_at(ptr->shape, keys[i].slot);
    if (!meta || meta->has_getter || meta->has_setter) plan->usable = false;
    quoted_cap += utf8_json_quote_bound(intern_length(keys[i].key)) + 1;
  }
  if (!plan->usable) return plan;

  plan->quoted = static_cast<char *>(malloc(quoted_cap ? quoted_cap : 1));
  if (!plan->quoted) { plan->usable = false; return plan; }

  size_t pos = 0;
  for (size_t i = 0; i < key_count; i++) {
    size_t key_len = intern_length(keys[i].key);
    size_t quoted_len = utf8_json_quote_into(plan->quoted + pos, keys[i].key, key_len, &plan->high);
    plan->quoted[pos + quoted_len++] = ':';
    plan->keys[i] = (json_plan_key_t){
      keys[i].key, (uint32_t)key_len, keys[i].slot, (uint32_t)pos, (uint32_t)quoted_len
    };
    pos += quoted_len;
  }

  return plan;
}

static void json_plan_free(json_plan_t *plan) {
  if (!plan) return;
  ant_shape_release(plan->shape);
  free(plan->quoted);
  free(plan);
}

static void json_plan_drop(json_cycle_ctx *ctx, json_plan_t *plan) {
  if (!plan) return;
  if (!plan->in_use) {
    json_plan_free(plan);
    return;
  }
  plan->next_retired = ctx->plans_retired;
  ctx->plans_retired = plan;
}

static void json_plans_free(json_cycle_ctx *ctx) {
  for (json_plan_t *plan = ctx->plans_retired, *next; plan; plan = next) {
    next = plan->next_retired;
    json_plan_free(plan);
  }
  if (!ctx->plans) return;
  for (int i = 0; i < JSON_PLAN_SLOTS; i++) json_plan_free(ctx->plans[i].plan);
  free(ctx->plans);
}

json_plan_t *json_plan_for(json_cycle_ctx *ctx, ant_value_t val) {
  if (vtype(val) != kTypeObject || is_proxy(val)) return NULL;
  ant_object_t *ptr = js_obj_ptr(js_as_obj(val));
  if (!ptr || !ptr->shape || ptr->flags.is_exotic) return NULL;

  ant_shape_t *shape = ptr->shape;
  size_t index = ((uintptr_t)shape >> 4) & (JSON_PLAN_SLOTS - 1);
  json_plan_slot_t *entry = ctx->plans ? &ctx->plans[index] : NULL;

  if (entry && entry->shape == shape) {
    json_plan_t *plan = entry->plan;
    if (plan->epoch == ctx->js->ic.epoch && plan->count == json_plan_count(ptr))
      return plan->usable ? plan : NULL;
  } else if (ctx->plan_seen[index] != shape) {
    ctx->plan_seen[index] = shape;
    return NULL;
  }

  json_plan_t *plan = json_plan_build(ctx->js, val, ptr);
  if (!plan) return NULL;

  if (!entry) {
    ctx->plans = static_cast<json_plan_slot_t *>(calloc(JSON_PLAN_SLOTS, sizeof(*ctx->plans)));
    if (!ctx->plans) {
      json_plan_free(plan);
      return NULL;
    }
    entry = &ctx->plans[index];
  }

  json_plan_drop(ctx, entry->plan);
  entry->shape = shape;
  entry->plan = plan;
  return plan->usable ? plan : NULL;
}

static void json_clean_protos_load(ant_t *js, json_cycle_ctx *ctx) {
  uint32_t epoch = js->ic.epoch;

  if (js->json_chain_plain_epoch != epoch) {
    bool generic = false, cached_object = false, cached_array = false;
    bool found =
      json_tojson_lookup_proto(js, ctx, js->sym.object_proto, &generic, &cached_object).obj ||
      json_tojson_lookup_proto(js, ctx, js->sym.array_proto, &generic, &cached_array).obj;
    if (found || generic || !cached_object || !cached_array || js->ic.epoch != epoch) return;
    js->json_chain_plain_epoch = epoch;
  }

  ctx->clean_epoch = epoch;
  ctx->clean_proto[0] = js->sym.object_proto;
  ctx->clean_proto[1] = js->sym.array_proto;
}

static ant_value_t json_property_list_item(ant_t *js, ant_value_t item) {
  uint8_t t = vtype(item);
  if (t == kTypeString) return item;
  if (t == kTypeObject) {
    uint8_t prim = vtype(js_get_slot(item, SLOT_PRIMITIVE));
    if (prim != kTypeString && prim != kTypeNumber) return Ant_Value_Undefined;
  } else if (t != kTypeNumber) return Ant_Value_Undefined;
  return coerce_to_str(js, item);
}

static bool json_property_list_has(ant_t *js, ant_value_t list, ant_value_t item) {
  size_t item_len = 0;
  
  const char *item_str = js_getstr(js, item, &item_len);
  ant_offset_t count = js_arr_len(js, list);

  for (ant_offset_t i = 0; i < count; i++) {
    size_t len = 0;
    const char *str = js_getstr(js, js_arr_get(js, list, i), &len);
    if (key_matches(str, len, item_str, item_len)) return true;
  }

  return false;
}

static bool json_set_replacer(ant_t *js, json_cycle_ctx *ctx, ant_value_t replacer, ant_value_t *error_out) {
  if (is_callable(replacer)) {
    ctx->replacer_func = replacer;
    if (json_ctx_pin_value(ctx, replacer)) return true;
    *error_out = ctx->error;
    return false;
  }
  
  if (!is_object_type(replacer)) return true;

  bool replacer_is_array = false;
  ant_value_t checked = js_is_array_value_checked(js, replacer, &replacer_is_array);
  
  if (is_err(checked)) {
    *error_out = checked;
    return false;
  }
  
  if (!replacer_is_array) return true;
  ant_value_t len_val = js_get(js, replacer, "length");
  
  if (is_err(len_val)) {
    json_capture_error(ctx, len_val);
    *error_out = js_throw(js, ctx->error);
    return false;
  }
  
  if (vtype(len_val) != kTypeNumber) return true;

  ant_value_t list = Ant_Array_Create(js);
  if (is_err(list)) {
    *error_out = list;
    return false;
  }

  if (!json_ctx_pin_value(ctx, list)) {
    *error_out = ctx->error;
    return false;
  }

  double len = Ant_Value_AsNumberUnchecked(len_val);
  ant_offset_t count = len > 0 ? (ant_offset_t)len : 0;

  for (ant_offset_t i = 0; i < count; i++) {
    char idxstr[32];
    uint_to_str(idxstr, sizeof(idxstr), (uint64_t)i);

    ant_value_t item = js_get(js, replacer, idxstr);
    if (!is_err(item)) item = json_property_list_item(js, item);
    if (is_err(item)) {
      *error_out = item;
      return false;
    }

    if (vtype(item) == kTypeString && !json_property_list_has(js, list, item)) js_arr_push(js, list, item);
  }

  ctx->property_list = list;
  return true;
}

static bool json_set_indent(ant_t *js, json_cycle_ctx *ctx, ant_args_t) {
  ctx->indent_len = 0;
  if (nargs < 3) return true;
  ant_value_t space = args[2];

  if (is_special_object(space)) {
    uint8_t boxed = vtype(js_get_slot(space, SLOT_PRIMITIVE));
    if (boxed != kTypeNumber && boxed != kTypeString) return true;

    ant_value_t prim = boxed == kTypeNumber
      ? js_to_primitive(js, space, 0)
      : js_tostring_val(js, space);

    if (is_err(prim) || Ant_Exception_Pending(js)) {
      json_capture_error(ctx, prim);
      return false;
    }
    space = prim;
  }

  if (vtype(space) == kTypeNumber) {
    double d = Ant_Value_AsNumberUnchecked(space);
    if (isnan(d) || d < 1) return true;
    size_t n = d > 10 ? 10 : (size_t)d;
    memset(ctx->indent, ' ', n);
    ctx->indent_len = n;
    return true;
  }

  if (vtype(space) != kTypeString) return true;

  size_t byte_len = 0;
  char *str = js_getstr(js, space, &byte_len);
  if (!str || !byte_len) return true;

  size_t units = (size_t)str_utf16_len(js, space);
  size_t take = byte_len;

  if (units > 10) {
    size_t char_bytes = 0;
    int off = utf16_index_to_byte_offset(str, byte_len, 10, &char_bytes);
    if (off >= 0) take = (size_t)off;
  }
  if (take > sizeof(ctx->indent)) take = sizeof(ctx->indent);

  memcpy(ctx->indent, str, take);
  ctx->indent_len = take;
  
  return true;
}

ant_value_t js_json_stringify(ant_params_t) {
  (void)call_new_target;
  (void)call_this;
  (void)call_func;

  ant_value_t result;
  json_out_t out;
  
  out.buf = out.inline_buf;
  out.len = 0;
  out.cap = sizeof(out.inline_buf);
  out.oom = false;
  out.too_long = false;
  out.high = 0;
  
  json_cycle_ctx ctx;
  memset(&ctx, 0, offsetof(json_cycle_ctx, cycle_key));
  
  ctx.js = js;
  ctx.replacer_func = Ant_Value_Undefined;
  ctx.property_list = Ant_Value_Undefined;
  ctx.error = Ant_Value_Undefined;
  ctx.holder = Ant_Value_Undefined;
  ctx.cycle_start = Ant_Value_Undefined;
  ctx.clean_proto[0] = ctx.clean_proto[1] = Ant_Value_Undefined;
  ctx.stack_cap = 32;
  ctx.stack = ctx.stack_inline;
  ctx.frames = ctx.frames_inline;
  
  ant_value_t value = nargs > 0 ? args[0] : Ant_Value_Undefined;
  ctx.tojson_key = js->intern.to_json;
  ant_value_t root_storage[32];
  
  gc_temp_root_scope_begin_with(js, &ctx.temp_roots, root_storage, 32);
  ctx.error_handle = gc_temp_root_add(&ctx.temp_roots, ctx.error);
  ctx.holder_handle = gc_temp_root_add(&ctx.temp_roots, ctx.holder);
  
  if (!gc_temp_root_handle_valid(ctx.error_handle) || !gc_temp_root_handle_valid(ctx.holder_handle)) {
    gc_temp_root_scope_end(&ctx.temp_roots);
    return json_stringify_oom(js);
  }

  Defer cleanup{[&] {
    json_plans_free(&ctx);
    if (out.buf != out.inline_buf) free(out.buf);
    if (ctx.stack != ctx.stack_inline) free(ctx.stack);
    if (ctx.frames != ctx.frames_inline) free(ctx.frames);
    free(ctx.seen);
    gc_temp_root_scope_end(&ctx.temp_roots);
  }};
  
  if (!json_ctx_pin_value(&ctx, value)) return ctx.error;
  if (nargs >= 2 && !json_set_replacer(js, &ctx, args[1], &result)) return result;
  
  if (!json_set_indent(js, &ctx, args, nargs)) {
    ant_value_t error = ctx.error;
    return is_err(error) ? error : js_throw(js, error);
  }

  ctx.has_replacer = is_callable(ctx.replacer_func);
  ctx.quick = !ctx.has_replacer && vtype(ctx.property_list) == kTypeUndefined;
  if (ctx.quick) json_clean_protos_load(js, &ctx);
  if (ctx.has_replacer) {
    ant_value_t root_holder = json_create_root_holder(js, value, &ctx);
    if (is_err(root_holder) || ctx.has_error) return is_err(root_holder) ? root_holder : ctx.error;
    json_set_holder(&ctx, root_holder);
  }

  json_write_t root = json_write_with_key(&ctx, &out, "", 0, value, 0, 0);
  
  if (ctx.has_error) {
    ant_value_t error = ctx.error;
    return is_err(error) ? error : js_throw(js, error);
  }

  if (ctx.has_cycle) return json_cycle_error(js, &ctx);
  if (out.too_long) return json_too_long(js);
  if (out.oom) return json_stringify_oom(js);
  if (root == JSON_W_SKIP) return Ant_Value_Undefined;

  if (out.len > JSON_OUT_MAX_UNITS) {
    bool ascii = !(out.high & 0x80);
    if (ascii || utf16_strlen(out.buf, out.len) > JSON_OUT_MAX_UNITS) return json_too_long(js);
  }

  if (out.len == 0) return js_mkstr(js, out.buf, 0);
  return (out.high & 0x80) ? js_mkstr(js, out.buf, out.len) : js_mkstr_ascii(js, out.buf, out.len);
}

ant_value_t json_stringify_value(ant_t *js, ant_value_t value) {
  ant_value_t args[1] = { value };
  return js_json_stringify(js, args, 1, Ant_Value_Undefined, Ant_Value_Undefined, Ant_Value_Undefined);
}
