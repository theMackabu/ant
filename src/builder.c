#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "errors.h"
#include "builder.h"
#include "arrays.h"
#include "internal.h"
#include "stringify.h"

#include "gc/roots.h"
#include "silver/engine.h"
#include "modules/collections.h"

static bool is_valid_identifier(const char *str, ant_offset_t slen) {
  if (slen == 0) return false;
  char c = str[0];
  if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$')) return false;
  for (ant_offset_t i = 1; i < slen; i++) {
    c = str[i];
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '$')) return false;
  }
  return true;
}

static size_t strkey_interned(ant_t *js, const char *key, size_t klen, char *buf, size_t len) {
  if (is_valid_identifier(key, (ant_offset_t)klen)) return cpy(buf, len, key, klen);
  
  ant_value_t key_str = js_mkstr(js, key, klen);
  size_t n = stringify_style(js, INSPECT_STYLE_STRING, true, buf, len);
  n += strstring(js, key_str, buf + n, Ant_Remaining(n, len));
  
  return n + stringify_style(js, INSPECT_STYLE_STRING, false, buf + n, Ant_Remaining(n, len));
}

static inline bool js_inspect_has_flag(ant_t *js, ant_inspect_flags_t flag) {
  return js->stringify && (js->stringify->options.flags & flag);
}

static bool js_inspect_showing_hidden(ant_t *js) {
  return js_inspect_has_flag(js, ANT_INSPECT_SHOW_HIDDEN);
}

typedef bool (*js_inspect_hidden_visit_t)(
  void *ctx, ant_value_t obj, ant_value_t key, ant_value_t desc
);

static bool js_inspect_each_hidden(ant_t *js, ant_value_t obj, js_inspect_hidden_visit_t visit, void *ctx) {
  if (!js_inspect_showing_hidden(js)) return true;
  if (vtype(obj) == kTypeBuiltin) obj = js_cfunc_promote(js, obj);
  if (!is_object_type(obj) || is_proxy(js_as_obj(obj))) return true;

  GC_ROOT_SCOPE(mark, js);
  GC_ROOT_PIN(js, obj);
  
  ant_value_t keys = js_own_property_keys(js, obj, true, false);
  GC_ROOT_PIN(js, keys);
  
  if (is_err(keys)) {
    Ant_Exception_Clear(js);
    return true;
  }

  bool ok = true;
  ant_offset_t count = js_arr_len(js, keys);
  
  for (ant_offset_t i = 0; ok && i < count; i++) {
    ant_value_t args[2] = { obj, js_arr_get(js, keys, i) };
    ant_value_t desc = builtin_object_getOwnPropertyDescriptor(js, args, 2, Ant_Value_Undefined, Ant_Value_Undefined, Ant_Value_Undefined);
    
    if (is_err(desc)) {
      Ant_Exception_Clear(js);
      continue;
    }
    
    if (!is_object_type(desc) || js_truthy(js, js_get(js, desc, "enumerable"))) continue;
    GC_ROOT_PIN(js, desc);
    ok = visit(ctx, obj, args[1], desc);
  }

  return ok;
}

typedef struct {
  ant_t *js;
  int count;
  bool has_nested;
} js_inspect_hidden_tally_t;

static bool js_inspect_tally_hidden(void *ctx, ant_value_t obj, ant_value_t key, ant_value_t desc) {
  js_inspect_hidden_tally_t *tally = ctx;
  tally->count++;
  ant_value_t value = js_get(tally->js, desc, "value");
  uint8_t t = vtype(value);
  if (t == kTypeObject || t == kTypeArray || t == kTypeFunction) tally->has_nested = true;
  return true;
}

int js_inspect_hidden_count(ant_t *js, ant_value_t obj, bool *has_nested) {
  js_inspect_hidden_tally_t tally = { js, 0, false };
  js_inspect_each_hidden(js, obj, js_inspect_tally_hidden, &tally);
  if (has_nested) *has_nested = tally.has_nested;
  return tally.count;
}

static bool is_small_object(ant_t *js, ant_value_t obj, int *prop_count) {
  int count = 0;
  bool has_nested = false;

  ant_value_t as_obj = js_as_obj(obj);
  ant_object_t *ptr = js_obj_ptr(as_obj);
  uintptr_t obj_off = (uintptr_t)vdata(as_obj);
  if (ptr && ptr->shape) {
    uint32_t shape_count = ant_shape_count(ptr->shape);
    for (uint32_t i = 0; i < shape_count; i++) {
      const ant_shape_prop_t *prop = ant_shape_prop_at(ptr->shape, i);
      if (!prop) continue;
      if ((ant_shape_get_attrs(ptr->shape, i) & ANT_PROP_ATTR_ENUMERABLE) == 0) continue;

      if (prop->type == ANT_SHAPE_KEY_SYMBOL) {
        count++;
        continue;
      }

      ant_value_t val = (i < ptr->prop_count) ? ant_object_prop_get_unchecked(ptr, i) : Ant_Value_Undefined;
      uint8_t t = vtype(val);
      if (t == kTypeObject || t == kTypeArray || t == kTypeFunction) has_nested = true;
      count++;
    }
  }
  
  if (ptr && ptr->flags.is_exotic) {
    descriptor_entry_t *desc, *tmp;
    HASH_ITER(hh, js->desc_registry, desc, tmp) {
      if (desc->obj_off != obj_off) continue;
      if (!desc->enumerable) continue;
      if (!desc->has_getter && !desc->has_setter) continue;
      count++;
    }
  }
  
  bool hidden_nested = false;
  count += js_inspect_hidden_count(js, obj, &hidden_nested);
  has_nested |= hidden_nested;

  if (prop_count) *prop_count = count;
  if (js_inspect_has_flag(js, ANT_INSPECT_INLINE)) return true;
  
  return count <= 4 && !has_nested && !js_inspect_has_flag(js, ANT_INSPECT_EXPAND);
}

void js_inspect_builder_init_fixed(js_inspect_builder_t *builder, ant_t *js, char *buf, size_t len, size_t initial_n) {
  builder->js = js;
  builder->buf = buf;
  builder->len = len;
  builder->n = initial_n;
  builder->growable = false;
  builder->inline_mode = false;
  builder->bare_mode = false;
  builder->first = true;
  builder->closed = false;
  builder->did_indent = false;
  builder->error_stack = NULL;
  builder->error_stack_len = 0;
}

bool js_inspect_builder_init_dynamic(js_inspect_builder_t *builder, ant_t *js, size_t initial_cap) {
  size_t cap = initial_cap ? initial_cap : 128;
  char *buf = malloc(cap);
  if (!buf) return false;

  buf[0] = '\0';
  builder->js = js;
  builder->buf = buf;
  builder->len = cap;
  builder->n = 0;
  builder->growable = true;
  builder->inline_mode = false;
  builder->bare_mode = false;
  builder->first = true;
  builder->closed = false;
  builder->did_indent = false;
  builder->error_stack = NULL;
  builder->error_stack_len = 0;
  
  return true;
}

void js_inspect_builder_dispose(js_inspect_builder_t *builder) {
  if (builder->growable) free(builder->buf);
  builder->buf = NULL;
  builder->len = 0;
  builder->n = 0;
}

ant_value_t js_inspect_builder_result(js_inspect_builder_t *builder) {
  ant_value_t out = js_mkstr(builder->js, builder->buf ? builder->buf : "", builder->n);
  js_inspect_builder_dispose(builder);
  return out;
}

static inline char *js_inspect_builder_write_ptr(js_inspect_builder_t *builder, size_t *avail) {
  return fixed_buf_write_ptr(builder->buf, builder->len, builder->n, avail);
}

static bool js_inspect_builder_reserve(js_inspect_builder_t *builder, size_t extra) {
  if (!builder->growable) return true;

  size_t needed = builder->n + extra + 1;
  if (needed <= builder->len) return true;

  size_t new_cap = builder->len ? builder->len : 128;
  while (new_cap < needed) new_cap *= 2;

  char *new_buf = realloc(builder->buf, new_cap);
  if (!new_buf) return false;

  builder->buf = new_buf;
  builder->len = new_cap;
  
  return true;
}

static bool js_inspect_append(js_inspect_builder_t *builder, const char *src, size_t srclen) {
  if (builder->growable) {
    if (!js_inspect_builder_reserve(builder, srclen)) return false;
    memcpy(builder->buf + builder->n, src, srclen);
    builder->n += srclen;
    builder->buf[builder->n] = '\0';
    return true;
  }

  size_t avail = 0;
  char *dst = js_inspect_builder_write_ptr(builder, &avail);
  builder->n += cpy(dst, avail, src, srclen);
  
  return true;
}

static bool __attribute__((format(printf, 2, 0)))
js_inspect_vappendf(js_inspect_builder_t *builder, const char *fmt, va_list args) {
  if (builder->growable) {
    va_list copy;
    va_copy(copy, args);
    int needed = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    if (needed < 0) return false;
    if (!js_inspect_builder_reserve(builder, (size_t)needed)) return false;
    vsnprintf(builder->buf + builder->n, builder->len - builder->n, fmt, args);
    builder->n += (size_t)needed;
    return true;
  }

  size_t avail = 0;
  char *dst = js_inspect_builder_write_ptr(builder, &avail);
  int needed = vsnprintf(dst, avail, fmt, args);
  
  if (needed < 0) return false;
  builder->n += (size_t)needed;
  
  return true;
}

static bool __attribute__((format(printf, 2, 3)))
js_inspect_appendf(js_inspect_builder_t *builder, const char *fmt, ...) {
  va_list args; va_start(args, fmt);
  bool ok = js_inspect_vappendf(builder, fmt, args);
  va_end(args);
  return ok;
}

static bool js_inspect_append_indent(js_inspect_builder_t *builder, int indent) {
  for (int i = 0; i < indent; i++) if (!js_inspect_append(builder, "  ", 2)) return false;
  return true;
}

static bool js_inspect_append_tostr(js_inspect_builder_t *builder, ant_value_t value) {
  ant_t *js = builder->js;
  uint32_t results = js->stringify->result_index;
  
  while (true) {
    size_t avail = 0;
    char *dst = js_inspect_builder_write_ptr(builder, &avail);
    size_t written = tostr(js, value, dst, avail);
    
    if (!builder->growable || written < avail) {
      builder->n += written;
      return true;
    }
    
    if (!js_inspect_builder_reserve(builder, written)) return false;
    js->stringify->result_index = results;
  }
}

static bool js_inspect_append_key(js_inspect_builder_t *builder, const char *key, size_t klen) {
  if (!js_inspect_builder_reserve(builder, klen * 6 + 32)) return false;
  size_t avail = 0;
  char *dst = js_inspect_builder_write_ptr(builder, &avail);
  builder->n += strkey_interned(builder->js, key, klen, dst, avail);
  return true;
}

static bool js_inspect_append_special(js_inspect_builder_t *builder, const char *text, size_t text_len) {
  char styled[48];
  size_t len = stringify_styled(builder->js, INSPECT_STYLE_SPECIAL, text, text_len, styled, sizeof(styled));
  return js_inspect_append(builder, styled, len);
}

static bool js_inspect_getter_value(js_inspect_builder_t *builder, ant_value_t value, bool failed) {
  if (!failed) return js_inspect_append_tostr(builder, value);
  size_t len = 0;
  const char *message = js_getstr(builder->js, value, &len);
  return js_inspect_appendf(builder, "<Inspection threw (%.*s)>", (int)len, message);
}

bool js_inspect_accessor(js_inspect_builder_t *builder, ant_value_t obj, ant_value_t getter, ant_value_t setter) {
  ant_t *js = builder->js;
  bool pair = vtype(setter) != kTypeUndefined;
  if (vtype(getter) == kTypeUndefined) return js_inspect_append_special(builder, "[Setter]", 8);
  
  const char *label = pair ? "[Getter/Setter]" : "[Getter]";
  size_t len = strlen(label);
  if (!js_inspect_has_flag(js, pair ? ANT_INSPECT_GETTER_PAIRS : ANT_INSPECT_GETTERS)) return js_inspect_append_special(builder, label, len);

  GC_ROOT_SCOPE(mark, js);
  bool failed = false;
  ant_value_t value = stringify_read_getter(js, obj, getter, &failed);
  GC_ROOT_PIN(js, value);
  
  if (!failed && is_object_type(value)) return 
    js_inspect_append_special(builder, label, len) &&
    js_inspect_append(builder, " ", 1) &&
    js_inspect_append_tostr(builder, value);
  
  return 
    js_inspect_append_special(builder, pair ? "[Getter/Setter:" : "[Getter:", len) &&
    js_inspect_append(builder, " ", 1) &&
    js_inspect_getter_value(builder, value, failed) &&
    js_inspect_append_special(builder, "]", 1);
}

static bool js_inspect_open_body(js_inspect_builder_t *builder, bool spaced, bool empty, bool inline_mode) {
  builder->inline_mode = !empty && inline_mode;
  builder->first = true;
  builder->closed = empty;
  builder->did_indent = false;
  
  if (spaced && !js_inspect_append(builder, " ", 1)) return false;
  return js_inspect_append(builder, empty ? "{}" : inline_mode ? "{ " : "{\n", 2);
}

static bool __attribute__((format(printf, 3, 0)))
js_inspect_vheader_for(js_inspect_builder_t *builder, ant_value_t obj, const char *fmt, va_list args) {
  if (!js_inspect_vappendf(builder, fmt, args)) return false;
  if (!is_object_type(obj)) return js_inspect_open_body(builder, true, false, false);

  int prop_count = 0;
  bool inline_mode = is_small_object(builder->js, obj, &prop_count);
  
  return js_inspect_open_body(builder, true, prop_count == 0, inline_mode);
}

bool js_inspect_header_for(js_inspect_builder_t *builder, ant_value_t obj, const char *fmt, ...) {
  va_list args; va_start(args, fmt);
  bool ok = js_inspect_vheader_for(builder, obj, fmt, args);
  va_end(args);
  return ok;
}

bool js_inspect_header(js_inspect_builder_t *builder, const char *fmt, ...) {
  va_list args; va_start(args, fmt);
  bool ok = js_inspect_vheader_for(builder, Ant_Value_Undefined, fmt, args);
  va_end(args);
  return ok;
}

bool js_inspect_tagged_header(js_inspect_builder_t *builder, ant_value_t obj, const char *tag, size_t tag_len) {
  ant_offset_t class_len = 0;
  const char *class_name = get_class_name(builder->js, obj, &class_len, NULL);
  
  if (class_name && (size_t)class_len == tag_len && memcmp(class_name, tag, tag_len) == 0)
    return js_inspect_plain_header(builder, obj);
  
  int prop_count = 0;
  bool inline_mode = is_small_object(builder->js, obj, &prop_count);

  size_t name_len = (size_t)class_len;
  bool qualified = class_name && name_len > 0 && tag_len > name_len
    && tag[tag_len - name_len - 1] == '.'
    && memcmp(tag + tag_len - name_len, class_name, name_len) == 0;

  if (qualified) {
    if (!js_inspect_append(builder, tag, tag_len)) return false;
    return js_inspect_open_body(builder, true, prop_count == 0, inline_mode);
  }

  if (vtype(js_get_proto(builder->js, obj)) == kTypeNull) { class_name = "[Object: null prototype]"; class_len = 24; }
  else if (!class_name || class_len == 0) { class_name = "Object"; class_len = 6; }
  
  if (!js_inspect_append(builder, class_name, (size_t)class_len)) return false;
  if (!js_inspect_append(builder, " [", 2)) return false;
  if (!js_inspect_append(builder, tag, tag_len)) return false;
  if (!js_inspect_append(builder, "]", 1)) return false;

  return js_inspect_open_body(builder, true, prop_count == 0, inline_mode);
}

static bool js_inspect_plain_prefix(js_inspect_builder_t *builder, ant_value_t obj, bool *wrote) {
  ant_t *js = builder->js;
  
  ant_value_t proto = js_get_proto(js, obj);
  uint8_t pt = vtype(proto);
  *wrote = false;

  if (pt == kTypeNull) {
    *wrote = true;
    return js_inspect_append(builder, "[Object: null prototype]", 24);
  }
  
  if (pt != kTypeObject && pt != kTypeFunction) return true;

  bool proto_is_null_proto =
    vtype(js_get_proto(js, proto)) == kTypeNull &&
    vdata(proto) != vdata(js->sym.object_proto);

  ant_offset_t class_len = 0;
  const char *class_name = get_class_name(js, obj, &class_len, "Object");
  
  if (class_name && class_len > 0) {
    if (!js_inspect_append(builder, class_name, (size_t)class_len)) return false;
    *wrote = true;
  }

  if (!proto_is_null_proto) return true;
  if (*wrote && !js_inspect_append(builder, " ", 1)) return false;
  *wrote = true;
  
  return js_inspect_append(builder, "<[Object: null prototype] {}>", 29);
}

bool js_inspect_plain_header(js_inspect_builder_t *builder, ant_value_t obj) {
  int prop_count = 0;
  bool inline_mode = is_small_object(builder->js, obj, &prop_count);

  bool wrote = false;
  if (!js_inspect_plain_prefix(builder, obj, &wrote)) return false;
  return js_inspect_open_body(builder, wrote, prop_count == 0, inline_mode);
}

static bool js_inspect_property_prefix(js_inspect_builder_t *builder) {
  if (builder->bare_mode) return js_inspect_append(builder, "\n ", 2);
  if (!builder->first && !js_inspect_append(builder, builder->inline_mode ? ", " : ",\n", 2)) return false;
  builder->first = false;
  return builder->inline_mode || js_inspect_append_indent(builder, builder->js->stringify->indent);
}

static void js_inspect_begin_body(js_inspect_builder_t *builder) {
  if (!builder->bare_mode && !builder->inline_mode && !builder->did_indent) {
    builder->js->stringify->indent++;
    builder->did_indent = true;
  }
}

bool js_inspect_field(js_inspect_builder_t *builder, const char *key, ant_value_t value) {
  if (builder->closed) return true;
  js_inspect_begin_body(builder);
  
  if (!js_inspect_property_prefix(builder)) return false;
  if (!js_inspect_append(builder, key, strlen(key))) return false;
  if (!js_inspect_append(builder, ": ", 2)) return false;
  
  return js_inspect_append_tostr(builder, value);
}

static bool js_inspect_contains(const char *hay, size_t hay_len, const char *needle, size_t needle_len) {
  if (needle_len == 0) return true;
  for (size_t i = 0; i + needle_len <= hay_len; i++)
    if (hay[i] == needle[0] && memcmp(hay + i, needle, needle_len) == 0) return true;
  return false;
}

static bool js_inspect_error_key_in_stack(js_inspect_builder_t *builder, const char *key, size_t klen, ant_value_t val) {
  if (!builder->error_stack || vtype(val) != kTypeString) return false;
  if (!streq(key, klen, "name", 4) && !streq(key, klen, "message", 7) && !streq(key, klen, "stack", 5)) return false;
  size_t len = 0;
  const char *text = js_getstr(builder->js, val, &len);
  return text && js_inspect_contains(builder->error_stack, builder->error_stack_len, text, len);
}

static bool js_inspect_append_prop_key(js_inspect_builder_t *builder, const ant_shape_prop_t *prop, const char *key, size_t klen) {
  if (prop->type != ANT_SHAPE_KEY_SYMBOL) return js_inspect_append_key(builder, key, klen);
  return js_inspect_append_tostr(builder, mkval(kTypeSymbol, prop->key.sym_off));
}

static bool js_inspect_emit_hidden(void *ctx, ant_value_t obj, ant_value_t key, ant_value_t desc) {
  js_inspect_builder_t *builder = ctx;
  ant_t *js = builder->js;
  if (!js_inspect_property_prefix(builder)) return false;
  if (!js_inspect_append(builder, "[", 1)) return false;

  if (vtype(key) == kTypeSymbol) {
    const char *text = js_str(js, key);
    if (!js_inspect_append(builder, text, strlen(text))) return false;
  } else {
    size_t key_len = 0;
    const char *text = js_getstr(js, key, &key_len);
    if (!js_inspect_append(builder, text, key_len)) return false;
  }
  if (!js_inspect_append(builder, "]: ", 3)) return false;

  ant_value_t getter = js_get(js, desc, "get"), setter = js_get(js, desc, "set");
  bool accessor = vtype(getter) != kTypeUndefined || vtype(setter) != kTypeUndefined;
  if (accessor) return js_inspect_accessor(builder, obj, getter, setter);
  
  return js_inspect_append_tostr(builder, js_get(js, desc, "value"));
}

bool js_inspect_hidden_props(js_inspect_builder_t *builder, ant_value_t obj) {
  if (!js_inspect_showing_hidden(builder->js)) return true;
  js_inspect_begin_body(builder);
  return js_inspect_each_hidden(builder->js, obj, js_inspect_emit_hidden, builder);
}

bool js_inspect_hidden_trailer(js_inspect_builder_t *builder, ant_value_t obj) {
  bool nested = false;
  if (js_inspect_hidden_count(builder->js, obj, &nested) == 0) return true;

  builder->inline_mode = !nested || js_inspect_has_flag(builder->js, ANT_INSPECT_INLINE);
  if (!js_inspect_append(builder, builder->inline_mode ? " { " : " {\n", 3)) return false;
  builder->first = true;
  builder->closed = false;
  builder->did_indent = false;

  return js_inspect_hidden_props(builder, obj) && js_inspect_close(builder);
}

static bool js_inspect_shape_entry(js_inspect_builder_t *builder, ant_value_t as_obj, ant_object_t *ptr, uint32_t i) {
  ant_t *js = builder->js;
  const ant_shape_prop_t *prop = ant_shape_prop_at(ptr->shape, i);
  if (!prop) return true;
  if ((ant_shape_get_attrs(ptr->shape, i) & ANT_PROP_ATTR_ENUMERABLE) == 0) return true;
  
  ant_value_t val = (i < ptr->prop_count) ? ant_object_prop_get_unchecked(ptr, i) : Ant_Value_Undefined;
  bool is_sym = prop->type == ANT_SHAPE_KEY_SYMBOL;
  const char *key = is_sym ? NULL : prop->key.interned;
  ant_offset_t klen = is_sym ? 0 : (ant_offset_t)intern_length(key);
  
  if (ptr && ptr->flags.is_exotic) {
    prop_meta_t meta;
    bool found = is_sym
      ? lookup_symbol_prop_meta(js, as_obj, prop->key.sym_off, &meta)
      : lookup_string_prop_meta(js, as_obj, key, (size_t)klen, &meta);
    if (found && !meta.enumerable) return true;
  }

  if (prop->has_getter || prop->has_setter) {
    if (!js_inspect_property_prefix(builder)) return false;
    if (!js_inspect_append_prop_key(builder, prop, key, (size_t)klen)) return false;
    if (!js_inspect_append(builder, ": ", 2)) return false;
    ant_value_t getter = prop->has_getter ? prop->getter : Ant_Value_Undefined;
    ant_value_t setter = prop->has_setter ? prop->setter : Ant_Value_Undefined;
    return js_inspect_accessor(builder, as_obj, getter, setter);
  }

  if (is_sym) {
    if (!js_inspect_property_prefix(builder)) return false;
    if (!js_inspect_append_prop_key(builder, prop, key, 0)) return false;
    if (!js_inspect_append(builder, ": ", 2)) return false;
    return js_inspect_append_tostr(builder, val);
  }

  if (js_inspect_error_key_in_stack(builder, key, (size_t)klen, val)) return true;
  if (!js_inspect_property_prefix(builder)) return false;

  bool is_special_global = false;
  if (vtype(val) == kTypeUndefined && streq(key, klen, "undefined", 9)) {
    is_special_global = true;
  } else if (vtype(val) == kTypeNumber) {
    double d = Ant_Value_AsNumberUnchecked(val);
    if (isinf(d) && d > 0 && streq(key, klen, "Infinity", 8)) {
      is_special_global = true;
    } else if (isnan(d) && streq(key, klen, "NaN", 3)) {
      is_special_global = true;
    }
  }

  if (!is_special_global) {
    if (!js_inspect_append_key(builder, key, (size_t)klen)) return false;
    if (!js_inspect_append(builder, ": ", 2)) return false;
  }
  
  return js_inspect_append_tostr(builder, val);
}

typedef enum: uint8_t {
  INSPECT_KEY_INDEX,
  INSPECT_KEY_NAME,
  INSPECT_KEY_SYMBOL,
} js_inspect_key_rank_t;

typedef struct {
  const char *name;
  unsigned long order;
  uint32_t slot;
  js_inspect_key_rank_t rank;
} js_inspect_key_t;

static int js_inspect_key_cmp(const void *a, const void *b) {
  const js_inspect_key_t *x = a, *y = b;
  if (x->rank != y->rank) return x->rank < y->rank ? -1 : 1;
  int c = x->name ? strcmp(x->name, y->name) : 0;
  return c ? c : (x->order > y->order) - (x->order < y->order);
}

static bool js_inspect_shape_ordered(js_inspect_builder_t *builder, ant_value_t as_obj, ant_object_t *ptr, uint32_t count) {
  js_inspect_key_t stack_keys[32];
  js_inspect_key_t *keys = count <= 32 ? stack_keys : malloc(count * sizeof(*keys));
  if (!keys) return false;

  bool sorted = js_inspect_has_flag(builder->js, ANT_INSPECT_SORTED);
  for (uint32_t i = 0; i < count; i++) {
    const ant_shape_prop_t *prop = ant_shape_prop_at(ptr->shape, i);
    js_inspect_key_t *key = &keys[i];
    *key = (js_inspect_key_t){ .order = i, .slot = i, .rank = INSPECT_KEY_SYMBOL };
    if (!prop || prop->type == ANT_SHAPE_KEY_SYMBOL) continue;
    
    const char *name = prop->key.interned;
    bool index = !sorted && parse_array_index(name, intern_length(name), UINT32_MAX, &key->order);
    key->rank = index ? INSPECT_KEY_INDEX : INSPECT_KEY_NAME;
    if (sorted) key->name = name;
  }
  qsort(keys, count, sizeof(*keys), js_inspect_key_cmp);

  bool ok = true;
  for (uint32_t i = 0; ok && i < count; i++) ok = js_inspect_shape_entry(builder, as_obj, ptr, keys[i].slot);
  if (keys != stack_keys) free(keys);
  return ok;
}

static bool js_inspect_needs_order(ant_t *js, const ant_shape_t *shape, uint32_t count) {
  if (count < 2) return false;
  if (js_inspect_has_flag(js, ANT_INSPECT_SORTED) || ant_shape_may_have_index_keys(shape)) return true;
  
  bool symbols = false;
  for (uint32_t i = 0; i < count; i++) {
    const ant_shape_prop_t *prop = ant_shape_prop_at(shape, i);
    if (prop && prop->type == ANT_SHAPE_KEY_SYMBOL) symbols = true;
    else if (symbols) return true;
  }
  
  return false;
}

bool js_inspect_object_body(js_inspect_builder_t *builder, ant_value_t obj) {
  if (builder->closed) return true;
  js_inspect_begin_body(builder);

  ant_t *js = builder->js;
  ant_value_t as_obj = js_as_obj(obj);
  ant_object_t *ptr = js_obj_ptr(as_obj);
  
  uintptr_t obj_off = (uintptr_t)vdata(as_obj);
  uint32_t shape_count = (ptr && ptr->shape) ? ant_shape_count(ptr->shape) : 0;

  if (js_inspect_needs_order(js, ptr ? ptr->shape : NULL, shape_count)) {
    if (!js_inspect_shape_ordered(builder, as_obj, ptr, shape_count)) return false;
  } else for (uint32_t i = 0; i < shape_count; i++)
    if (!js_inspect_shape_entry(builder, as_obj, ptr, i)) return false;

  if (ptr && ptr->flags.is_exotic) {
    descriptor_entry_t *desc, *tmp;
    HASH_ITER(hh, js->desc_registry, desc, tmp) {
      if (desc->obj_off != obj_off) continue;
      if (!desc->enumerable) continue;
      if (!desc->has_getter && !desc->has_setter) continue;

      if (!js_inspect_property_prefix(builder)) return false;
      if (!js_inspect_append(builder, desc->prop_name, desc->prop_len)) return false;
      if (!js_inspect_append(builder, ": ", 2)) return false;

      ant_value_t getter = desc->has_getter ? desc->getter : Ant_Value_Undefined;
      ant_value_t setter = desc->has_setter ? desc->setter : Ant_Value_Undefined;
      if (!js_inspect_accessor(builder, as_obj, getter, setter)) return false;
    }
  }

  return js_inspect_hidden_props(builder, obj);
}

bool js_inspect_trailing_props(js_inspect_builder_t *builder, ant_value_t obj) {
  int prop_count = 0;
  bool inline_mode = is_small_object(builder->js, obj, &prop_count);
  if (prop_count == 0) return true;

  if (!js_inspect_append(builder, inline_mode ? " { " : " {\n", 3)) return false;
  builder->inline_mode = inline_mode;
  builder->first = true;
  builder->closed = false;
  builder->did_indent = false;

  return js_inspect_object_body(builder, obj) && js_inspect_close(builder);
}

bool js_inspect_close(js_inspect_builder_t *builder) {
  if (builder->closed) return true;

  if (builder->did_indent) {
    builder->js->stringify->indent--;
    builder->did_indent = false;
  }

  if (builder->inline_mode) {
    if (!js_inspect_append(builder, " }", 2)) return false;
  } else {
    if (!builder->first && !js_inspect_append(builder, "\n", 1)) return false;
    if (!js_inspect_append_indent(builder, builder->js->stringify->indent)) return false;
    if (!js_inspect_append(builder, "}", 1)) return false;
  }

  builder->closed = true;
  return true;
}

static inline bool js_inspect_is_nested(ant_value_t value) {
  uint8_t t = vtype(value);
  return t == kTypeObject || t == kTypeArray || t == kTypeFunction;
}

static bool js_inspect_collection_header(
  js_inspect_builder_t *builder, ant_value_t obj,
  const char *kind, size_t count, bool nested
) {
  ant_offset_t class_len = 0;
  const char *class_name = get_class_name(builder->js, obj, &class_len, kind);
  
  bool ok = class_name
    ? js_inspect_appendf(builder, "%.*s(%zu) [%s]", (int)class_len, class_name, count, kind)
    : js_inspect_appendf(builder, "%s(%zu)", kind, count);
  if (!ok) return false;
  
  int prop_count = 0;
  bool small = is_small_object(builder->js, obj, &prop_count);
  bool inline_mode = js_inspect_has_flag(builder->js, ANT_INSPECT_INLINE) || (small && !nested && count + (size_t)prop_count <= 4);
  
  return js_inspect_open_body(builder, true, count == 0 && prop_count == 0, inline_mode);
}

static bool js_inspect_more_items(js_inspect_builder_t *builder, size_t more) {
  if (!more) return true;
  return js_inspect_property_prefix(builder) &&
    js_inspect_appendf(builder, "... %zu more item%s", more, more == 1 ? "" : "s");
}

static bool js_inspect_collection(js_inspect_builder_t *builder, ant_value_t obj, collection_table_t *table, bool map) {
  ant_t *js = builder->js;
  
  size_t count = table->size, max = js->stringify->options.max_entries;
  size_t shown = count < max ? count : max;
  uint32_t width = map ? 2 : 1, len = 0;
  
  gc_temp_root_scope_t roots;
  ant_value_t root_storage[ANT_INSPECT_MAX_ENTRIES * 2];
  
  gc_temp_root_scope_begin_with(js, &roots, root_storage, ANT_INSPECT_MAX_ENTRIES * 2);
  ant_value_t *items = collections_snapshot(&roots, (collections_snapshot_t){ .table = table, .map = map, .limit = (uint32_t)shown }, &len);
  if (!shown) len = 0;
  
  bool ok = items != NULL;
  bool nested = false;
  for (uint32_t i = 0; ok && i < len && !nested; i++) nested = js_inspect_is_nested(items[i]);
  
  ok = ok && js_inspect_collection_header(builder, obj, map ? "Map" : "Set", count, nested);
  if (ok && !builder->closed) {
    js_inspect_begin_body(builder);
    for (uint32_t i = 0; ok && i < len; i += width) {
      ok = js_inspect_property_prefix(builder) && js_inspect_append_tostr(builder, items[i]);
      if (ok && map) ok = js_inspect_append(builder, " => ", 4) && js_inspect_append_tostr(builder, items[i + 1]);
    }
    ok = ok && js_inspect_more_items(builder, count - shown) && js_inspect_object_body(builder, obj) && js_inspect_close(builder);
  }
  
  gc_temp_root_scope_end(&roots);
  return ok;
}

static bool js_inspect_iterator_item(js_inspect_builder_t *builder, const collection_iter_state_t *state, const ant_value_t *item) {
  if (state->type == ITER_TYPE_MAP_KEYS || state->type == ITER_TYPE_SET_VALUES) return js_inspect_append_tostr(builder, item[0]);
  if (state->type == ITER_TYPE_MAP_VALUES) return js_inspect_append_tostr(builder, item[1]);
  
  return js_inspect_append(builder, "[ ", 2)
    && js_inspect_append_tostr(builder, item[0])
    && js_inspect_append(builder, ", ", 2)
    && js_inspect_append_tostr(builder, item[state->type == ITER_TYPE_MAP_ENTRIES])
    && js_inspect_append(builder, " ]", 2);
}

bool js_inspect_iterator(js_inspect_builder_t *builder, ant_value_t obj, const collection_iter_state_t *state) {
  ant_t *js = builder->js;
  bool map = state->type <= ITER_TYPE_MAP_ENTRIES;
  bool entries = state->type == ITER_TYPE_MAP_ENTRIES || state->type == ITER_TYPE_SET_ENTRIES;
  uint32_t width = map ? 2 : 1, len = 0;
  
  gc_temp_root_scope_t roots;
  gc_temp_root_scope_begin(js, &roots);
  ant_value_t *items = NULL;
  if (state->table) items = collections_snapshot(&roots, (collections_snapshot_t){ .table = state->table, .map = map, .start = state->index }, &len);
  
  size_t count = items ? len / width : 0, max = js->stringify->options.max_entries;
  size_t shown = count < max ? count : max;
  
  bool nested = false;
  for (size_t i = 0; i < shown * width && !nested; i++) nested = js_inspect_is_nested(items[i]);
  
  int prop_count = 0;
  bool small = is_small_object(js, obj, &prop_count);
  bool flat = js_inspect_has_flag(js, ANT_INSPECT_INLINE) || (small && !nested && count + (size_t)prop_count <= 4);
  
  bool ok = js_inspect_appendf(builder, "[%s %s]", map ? "Map" : "Set", entries ? "Entries" : "Iterator");
  ok = ok && js_inspect_open_body(builder, true, count == 0 && prop_count == 0, flat);
  
  if (ok && !builder->closed) {
    js_inspect_begin_body(builder);
    for (size_t i = 0; ok && i < shown; i++) ok = js_inspect_property_prefix(builder) && js_inspect_iterator_item(builder, state, items + i * width);
    ok = ok && js_inspect_more_items(builder, count - shown) && js_inspect_object_body(builder, obj) && js_inspect_close(builder);
  }
  
  gc_temp_root_scope_end(&roots);
  return ok;
}

bool js_inspect_map(js_inspect_builder_t *builder, ant_value_t obj, collection_table_t *map) {
  return js_inspect_collection(builder, obj, map, true);
}

bool js_inspect_set(js_inspect_builder_t *builder, ant_value_t obj, collection_table_t *set) {
  return js_inspect_collection(builder, obj, set, false);
}

static ant_value_t js_inspect_error_to_string(ant_t *js, ant_value_t obj) {
  ant_value_t text = js_error_header_text(js, obj);
  if (!is_err(text)) return text;
  js_take_thrown(js, text);
  return js_mkstr(js, "Error", 5);
}

static bool js_inspect_append_error_stack(js_inspect_builder_t *builder, ant_value_t obj, const char *stack, size_t stack_len) {
  ant_t *js = builder->js;
  size_t skip = 0;

  ant_offset_t class_len = 0;
  const char *class_name = get_class_name(js, obj, &class_len, NULL);
  ant_value_t name_val = js_getprop_fallback_len(js, obj, "name", 4);
  if (is_err(name_val)) name_val = js_take_thrown(js, name_val);

  size_t name_len = 0;
  const char *name = vtype(name_val) == kTypeString ? js_getstr(js, name_val, &name_len) : NULL;

  bool improve = 
    class_name && name && name_len >= 5 &&
    memcmp(name + name_len - 5, "Error", 5) == 0 &&
    stack_len >= name_len && memcmp(stack, name, name_len) == 0 &&
    (stack_len == name_len || stack[name_len] == ':' || stack[name_len] == '\n') &&
    !((size_t)class_len == name_len && memcmp(class_name, name, name_len) == 0);

  bool bracket = !js_inspect_contains(stack, stack_len, "\n    at", 7);
  if (bracket && !js_inspect_append(builder, "[", 1)) return false;

  if (improve) {
    if (!js_inspect_append(builder, class_name, (size_t)class_len)) return false;
    if (!js_inspect_contains(class_name, (size_t)class_len, name, name_len)) {
      if (!js_inspect_append(builder, " [", 2)) return false;
      if (!js_inspect_append(builder, name, name_len)) return false;
      if (!js_inspect_append(builder, "]", 1)) return false;
    }
    skip = name_len;
  }

  int indent = js->stringify->indent;
  for (const char *p = stack + skip, *end = stack + stack_len; p < end;) {
    const char *nl = memchr(p, '\n', (size_t)(end - p));
    size_t run = nl ? (size_t)(nl - p) + 1 : (size_t)(end - p);
    if (!js_inspect_append(builder, p, run)) return false;
    if (nl && !js_inspect_append_indent(builder, indent)) return false;
    p += run;
  }

  return !bracket || js_inspect_append(builder, "]", 1);
}

static bool js_inspect_hidden_own(ant_t *js, ant_value_t obj, const char *key, size_t klen, ant_value_t *out) {
  prop_meta_t meta;
  if (!lookup_string_prop_meta(js, js_as_obj(obj), key, klen, &meta) || meta.enumerable) return false;
  return js_try_get_own_data_prop(js, obj, key, klen, out);
}

bool js_inspect_error(js_inspect_builder_t *builder, ant_value_t obj) {
  ant_t *js = builder->js;
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, obj);

  ant_value_t stack = js_getprop_fallback_len(js, obj, "stack", 5);
  if (is_err(stack)) stack = js_take_thrown(js, stack);
  if (vtype(stack) != kTypeString) stack = js_inspect_error_to_string(js, obj);
  GC_ROOT_PIN(js, stack);

  size_t stack_len = 0;
  const char *stack_text = js_getstr(js, stack, &stack_len);
  bool ok = stack_text && js_inspect_append_error_stack(builder, obj, stack_text, stack_len);

  size_t mark = builder->n;
  if (ok) ok = js_inspect_append(builder, " {\n", 3);
  builder->inline_mode = false;
  builder->first = true;
  builder->closed = false;
  builder->did_indent = false;
  builder->error_stack = stack_text;
  builder->error_stack_len = stack_len;

  if (ok) ok = js_inspect_object_body(builder, obj);

  ant_value_t hidden;
  if (ok && js_inspect_hidden_own(js, obj, "cause", 5, &hidden)) ok = js_inspect_field(builder, "[cause]", hidden);
  if (ok && js_inspect_hidden_own(js, obj, "errors", 6, &hidden)) ok = js_inspect_field(builder, "[errors]", hidden);

  builder->error_stack = NULL;
  builder->error_stack_len = 0;

  if (ok && builder->first) {
    if (builder->did_indent) js->stringify->indent--;
    builder->did_indent = false;
    builder->closed = true;
    builder->n = mark;
    if (mark < builder->len) builder->buf[mark] = '\0';
  } else if (ok) ok = js_inspect_close(builder);

  return ok;
}

void string_builder_init(string_builder_t *sb, char *static_buf, size_t static_cap) {
  sb->buffer = static_buf;
  sb->capacity = static_cap;
  sb->size = 0;
  sb->is_dynamic = false;
}

void string_builder_dispose(string_builder_t *sb) {
  if (sb->is_dynamic && sb->buffer) free(sb->buffer);
  sb->buffer = NULL;
  sb->capacity = 0;
  sb->size = 0;
  sb->is_dynamic = false;
}

bool string_builder_append(string_builder_t *sb, const char *data, size_t len) {
  if (len > SIZE_MAX - sb->size) return false;
  size_t needed = sb->size + len;

  if (needed > sb->capacity) {
    size_t new_capacity = sb->capacity 
      ? sb->capacity : 256;
    
    while (new_capacity < needed) {
      if (new_capacity > SIZE_MAX / 2) { new_capacity = needed; break; }
      new_capacity *= 2;
    }
    
    char *new_buffer = sb->is_dynamic
      ? (char *)realloc(sb->buffer, new_capacity)
      : (char *)calloc(1, new_capacity);
      
    if (!new_buffer) return false;
    if (!sb->is_dynamic && sb->size > 0) memcpy(new_buffer, sb->buffer, sb->size);
    
    sb->buffer = new_buffer;
    sb->capacity = new_capacity;
    sb->is_dynamic = true;
  }
  
  if (len > 0) {
    memcpy(sb->buffer + sb->size, data, len);
    sb->size += len;
  }
  
  return true;
}

ant_value_t string_builder_finalize(ant_t *js, string_builder_t *sb) {
  ant_value_t result = js_mkstr(js, sb->buffer, sb->size);
  string_builder_dispose(sb);
  return result;
}

bool string_builder_append_value(
  ant_t *js, string_builder_t *sb, ant_value_t value, ant_value_t *err
) {
  ant_value_t s = js_tostring_val(js, value);
  if (is_err(s)) {
    if (err) *err = s;
    return false;
  }

  ant_offset_t slen = 0;
  ant_offset_t soff = vstr(js, s, &slen);
  
  if (string_builder_append(sb, 
    (const char *)(uintptr_t)soff, 
    (size_t)slen)
  ) return true;

  if (err) *err = js_mkerr(js, "oom");
  return false;
}

bool string_template_append_value(
  ant_t *js, string_builder_t *sb, 
  ant_value_t value, ant_value_t *err
) {
switch (vtype(value)) {
  case kTypeString: {
    ant_offset_t len = 0;
    ant_offset_t off = vstr(js, value, &len);
    return string_builder_append(sb, (const char *)(uintptr_t)off, (size_t)len);
  }
  
  case kTypeNumber: {
    char buf[32];
    size_t len = js_number_to_chars(value, buf, sizeof(buf));
    return string_builder_append(sb, buf, len);
  }
  
  case kTypeBool: {
    if (vdata(value)) return string_builder_append(sb, "true", 4);
    return string_builder_append(sb, "false", 5);
  }
  
  case kTypeNull: return string_builder_append(sb, "null", 4);
  case kTypeUndefined: return string_builder_append(sb, "undefined", 9);
  default: return string_builder_append_value(js, sb, value, err);
}}
