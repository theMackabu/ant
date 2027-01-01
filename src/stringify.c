// TODO: split module into smaller files

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stddefer.h>

#include "ant.h"
#include "modules/proxy.h"
#include "internal.h"
#include "stringify.h"
#include "builder.h"
#include "utils.h"
#include "cfunc.h"
#include "numbers.h"
#include "silver/call.h"
#include "modules/collections.h"
#include "modules/bigint.h"
#include "modules/date.h"
#include "arrays.h"
#include "convert.h"
#include "props.h"

static inline bool stringify_has(ant_t *js, int flags) {
  return js->stringify->options.flags & flags;
}

size_t stringify_style(ant_t *js, ant_inspect_style_t style, bool open, char *buf, size_t len) {
  if (!stringify_has(js, ANT_INSPECT_COLORS)) return 0;
  ant_inspect_color_t color = js->stringify->options.palette[style];
  if (!color.open && !color.close) return 0;
  return (size_t)snprintf(buf, len, "\x1b[%dm", open ? color.open : color.close);
}

size_t stringify_styled(ant_t *js, ant_inspect_style_t style, const char *text, size_t text_len, char *buf, size_t len) {
  size_t n = stringify_style(js, style, true, buf, len);
  n += cpy(buf + n, Ant_Remaining(n, len), text, text_len);
  return n + stringify_style(js, style, false, buf + n, Ant_Remaining(n, len));
}

static bool stringify_recall(ant_t *js, ant_value_t source, ant_value_t *result) {
  ant_stringify_ctx_t *ctx = js->stringify;
  if (vtype(ctx->results) != kTypeArray || ctx->result_index + 1 >= js_arr_len(js, ctx->results)) return false;
  if (js_arr_get(js, ctx->results, ctx->result_index) != source) return false;
  
  *result = js_arr_get(js, ctx->results, ctx->result_index + 1);
  ctx->result_index += 2;
  return true;
}

static void stringify_remember(ant_t *js, ant_value_t source, ant_value_t result) {
  ant_stringify_ctx_t *ctx = js->stringify;
  if (!ctx->keeps_results) return;
  if (vtype(ctx->results) != kTypeArray) ctx->results = Ant_Array_Create(js);
  
  ctx->keeps_results = ctx->result_index == js_arr_len(js, ctx->results);
  if (!ctx->keeps_results) return;
  
  js_arr_push(js, ctx->results, source);
  js_arr_push(js, ctx->results, result);
  ctx->result_index += 2;
}

static size_t stringify_hex_bytes(const uint8_t *data, size_t count, bool lead_space, char *buf, size_t len) {
  size_t n = 0;
  for (size_t i = 0; i < count; i++) {
    if (lead_space || i > 0) n += cpy(buf + n, Ant_Remaining(n, len), " ", 1);
    char hex[2];
    hex_encode(data + i, 1, hex);
    n += cpy(buf + n, Ant_Remaining(n, len), hex, 2);
  }
  return n;
}

static size_t stringify_typed_element(ant_t *js, const TypedArrayData *ta, size_t i, char *buf, size_t len) {
  ant_value_t value;
  if (!buffer_typedarray_data_read_index(js, ta, i, &value)) return 0;
  if (vtype(value) == kTypeNumber && Ant_Value_AsNumberUnchecked(value) == 0 && signbit(Ant_Value_AsNumberUnchecked(value))) return stringify_styled(js, INSPECT_STYLE_NUMBER, "-0", 2, buf, len);
  return tostr(js, value, buf, len);
}

static bool stringify_is_buffer(ant_t *js, ant_value_t obj) {
  ant_value_t proto = js_get_proto(js, obj);
  ant_value_t buffer_proto = js->builtins.buffer_proto;
  return vtype(proto) == kTypeObject && vtype(buffer_proto) == kTypeObject && vdata(proto) == vdata(buffer_proto);
}

static size_t stringify_more_bytes(size_t remaining, char *buf, size_t len) {
  return (size_t)snprintf(buf, len, " ... %zu more byte%s", remaining, remaining == 1 ? "" : "s");
}

static size_t stringify_node_buffer(const uint8_t *data, size_t byte_length, char *buf, size_t len) {
  size_t shown = byte_length < BUFFER_INSPECT_MAX_BYTES ? byte_length : BUFFER_INSPECT_MAX_BYTES;
  size_t n = cpy(buf, len, "<Buffer", 7);
  n += stringify_hex_bytes(data, shown, true, buf + n, Ant_Remaining(n, len));
  if (shown < byte_length) n += stringify_more_bytes(byte_length - shown, buf + n, Ant_Remaining(n, len));
  return n + cpy(buf + n, Ant_Remaining(n, len), shown == 0 ? " >" : ">", shown == 0 ? 2 : 1);
}

size_t stringify_typedarray(ant_t *js, ant_value_t obj, const TypedArrayData *ta, char *buf, size_t len) {
  const uint8_t *data; size_t byte_length;
  bool detached = !Ant_Buffer_GetViewBytes(ta, &data, &byte_length);
  size_t length = detached ? 0 : ta->length;

  if (stringify_is_buffer(js, obj)) return stringify_node_buffer(data, byte_length, buf, len);
  
  const char *name = ta->type < TYPED_ARRAY_COUNT ? buffer_typedarray_type_name(ta->type) : "TypedArray";
  size_t n = cpy(buf, len, name, strlen(name));
  n += (size_t)snprintf(buf + n, Ant_Remaining(n, len), "(%zu) [", length);
  if (length == 0) return n + cpy(buf + n, Ant_Remaining(n, len), "]", 1);
  
  size_t max = js->stringify->options.max_entries;
  size_t shown = length < max ? length : max, more = length - shown;
  
  for (size_t i = 0; i < shown; i++) {
    n += cpy(buf + n, Ant_Remaining(n, len), i ? ", " : " ", i ? 2 : 1);
    n += stringify_typed_element(js, ta, i, buf + n, Ant_Remaining(n, len));
  }
  
  if (more) n += (size_t)snprintf(buf + n, Ant_Remaining(n, len), "%s... %zu more item%s", shown ? ", " : " ", more, more == 1 ? "" : "s");
  return n + cpy(buf + n, Ant_Remaining(n, len), " ]", 2);
}

static size_t stringify_arraybuffer_body(ant_t *js, const ArrayBufferData *ab, const char *indent, char *buf, size_t len) {
  const char *name = ab->is_shared ? "SharedArrayBuffer" : "ArrayBuffer";
  if (ab->is_detached) return (size_t)snprintf(buf, len, "%s { (detached), [byteLength]: 0 }", name);
  
  bool flat = stringify_has(js, ANT_INSPECT_INLINE);
  const char *line = flat ? " " : "\n", *step = flat ? "" : "  ";
  if (flat) indent = "";
  
  size_t max = js->stringify->options.max_entries;
  size_t shown = ab->length < max ? ab->length : max;
  size_t n = (size_t)snprintf(buf, len, "%s {%s%s%s[Uint8Contents]: <", name, line, indent, step);
  
  if (ab->data) n += stringify_hex_bytes(ab->data, shown, false, buf + n, Ant_Remaining(n, len));
  if (shown < ab->length) n += stringify_more_bytes(ab->length - shown, buf + n, Ant_Remaining(n, len));
  
  return n + (size_t)snprintf(
    buf + n, Ant_Remaining(n, len), ">,%s%s%s[byteLength]: %zu%s%s}", 
    line, indent, step, ab->length, line, indent
  );
}

size_t stringify_arraybuffer(ant_t *js, const ArrayBufferData *ab, char *buf, size_t len) {
  return stringify_arraybuffer_body(js, ab, "", buf, len);
}

size_t stringify_dataview(ant_t *js, const DataViewData *dv, char *buf, size_t len) {
  bool flat = stringify_has(js, ANT_INSPECT_INLINE);
  const char *line = flat ? " " : "\n  ";
  
  size_t n = !Ant_Buffer_ViewIsLive(dv)
    ? (size_t)snprintf(buf, len, "DataView {%s[byteLength]: 0,%s[byteOffset]: undefined,%s[buffer]: ", line, line, line)
    : (size_t)snprintf(
      buf, len, "DataView {%s[byteLength]: %zu,%s[byteOffset]: %zu,%s[buffer]: ",
      line, dv->byte_length, line, dv->byte_offset, line
    );
  
  n += stringify_arraybuffer_body(js, dv->buffer, "  ", buf + n, Ant_Remaining(n, len));
  return n + cpy(buf + n, Ant_Remaining(n, len), flat ? " }" : "\n}", 2);
}

size_t stringify_blob(const blob_data_t *bd, bool is_file, char *buf, size_t len) {
  size_t n = (size_t)snprintf(buf, len, "%s { size: %zu, type: '%s'", is_file ? "File" : "Blob", bd->size, bd->type ? bd->type : "");
  if (is_file) n += (size_t)snprintf(
    buf + n, Ant_Remaining(n, len), ", name: '%s', lastModified: %" PRId64,
    bd->name ? bd->name : "", bd->last_modified
  );
  
  return n + cpy(buf + n, Ant_Remaining(n, len), " }", 2);
}

static int find_multiref(ant_t *js, ant_value_t obj) {
  for (int i = 0; i < js->stringify->multiref_count; i++)
    if (js->stringify->multiref_objs[i] == obj) return i + 1;
  return 0;
}

static bool is_on_stack(ant_t *js, ant_value_t obj) {
  for (int i = 0; i < js->stringify->depth; i++)
    if (js->stringify->stack[i] == obj) return true;
  return false;
}

static void mark_multiref(ant_t *js, ant_value_t obj) {
  if (find_multiref(js, obj)) return;
  
  if (js->stringify->multiref_count < MAX_MULTIREF_OBJS) 
    js->stringify->multiref_objs[js->stringify->multiref_count++] = obj;
}

static void stringify_begin_pass(ant_t *js) {
  js->stringify->depth = 0;
  js->stringify->indent = 0;
  js->stringify->multiref_count = 0;
  js->stringify->result_index = 0;
}

static size_t stringify_ref_label(ant_t *js, ant_value_t obj, char *buf, size_t len, size_t n) {
  int id = find_multiref(js, obj);
  if (!id) return n;

  char text[24], label[48];
  size_t text_len = (size_t)snprintf(text, sizeof(text), "<ref *%d>", id);
  size_t label_len = stringify_styled(js, INSPECT_STYLE_SPECIAL, text, text_len, label, sizeof(label));
  label_len += cpy(label + label_len, sizeof(label) - label_len, " ", 1);
  if (len == 0) return n + label_len;

  size_t cap = len - 1;
  size_t have = n < cap ? n : cap;
  if (label_len < cap) memmove(buf + label_len, buf, have < cap - label_len ? have : cap - label_len);
  memcpy(buf, label, label_len < cap ? label_len : cap);

  size_t total = n + label_len;
  buf[total < cap ? total : cap] = '\0';
  return total;
}

static bool stringify_has_shown_props(ant_value_t obj) {
  ant_object_t *ptr = js_obj_ptr(js_as_obj(obj));
  if (!ptr || !ptr->shape) return false;
  uint32_t count = ant_shape_count(ptr->shape);
  for (uint32_t i = 0; i < count; i++)
    if (ant_shape_get_attrs(ptr->shape, i) & ANT_PROP_ATTR_ENUMERABLE) return true;
  return false;
}

static bool stringify_too_deep(ant_t *js) {
  return js->stringify->depth - 1 > js->stringify->options.max_depth;
}

static size_t stringify_depth_marker(ant_t *js, ant_value_t obj, const char *fallback, char *buf, size_t len) {
  if (vtype(get_proto(js, obj)) == kTypeNull) return stringify_styled(js, INSPECT_STYLE_SPECIAL, "[Object: null prototype]", 24, buf, len);
  ant_offset_t name_len = 0;
  const char *name = get_class_name(js, obj, &name_len, NULL);
  if (!name) { name = fallback; name_len = (ant_offset_t)strlen(fallback); }
  
  size_t n = stringify_style(js, INSPECT_STYLE_SPECIAL, true, buf, len);
  n += cpy(buf + n, Ant_Remaining(n, len), "[", 1);
  n += cpy(buf + n, Ant_Remaining(n, len), name, name_len);
  n += cpy(buf + n, Ant_Remaining(n, len), "]", 1);
  return n + stringify_style(js, INSPECT_STYLE_SPECIAL, false, buf + n, Ant_Remaining(n, len));
}

static size_t stringify_circular(ant_t *js, int ref, char *buf, size_t len) {
  char text[32];
  size_t text_len = ref > 0 ? (size_t)snprintf(text, sizeof(text), "[Circular *%d]", ref) : cpy(text, sizeof(text), "[Circular]", 10);
  return stringify_styled(js, INSPECT_STYLE_SPECIAL, text, text_len, buf, len);
}

static int get_circular_ref(ant_t *js, ant_value_t obj) {
  if (!is_on_stack(js, obj)) return 0;
  mark_multiref(js, obj);
  int ref = find_multiref(js, obj);
  return ref ? ref : -1;
}

static void push_stringify(ant_t *js, ant_value_t obj) {
  if (js->stringify->depth < MAX_STRINGIFY_DEPTH)
    js->stringify->stack[js->stringify->depth++] = obj;
}

static void pop_stringify(ant_t *js) {
  if (js->stringify->depth > 0) js->stringify->depth--;
}

static size_t add_indent(char *buf, size_t len, int level) {
  size_t wanted = (size_t)(level * 2);
  size_t n = 0;
  for (int i = 0; i < level * 2 && n < len; i++) {
    buf[n++] = ' ';
  }
  return wanted;
}

const char *get_str_prop(ant_t *js, ant_value_t obj, const char *key, ant_offset_t klen, ant_offset_t *out_len) {
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, obj);
  ant_value_t v = js_getprop_fallback_len(js, obj, key, (size_t)klen);
  
  GC_ROOT_PIN(js, v);
  if (vtype(v) != kTypeString) return NULL;
  
  const char *str = (const char *)(uintptr_t)(vstr(js, v, out_len));
  
  return str;
}

static ant_value_t get_obj_ctor(ant_t *js, ant_value_t obj) {
  ant_value_t ctor = js_get_slot(obj, SLOT_CTOR);
  if (vtype(ctor) == kTypeFunction) return ctor;
  ant_value_t proto = js_get_slot(obj, SLOT_PROTO);
  if (vtype(proto) != kTypeObject) return Ant_Value_Undefined;
  return lkp_interned_val(js, proto, js->intern.constructor);
}

const char *get_func_name(ant_t *js, ant_value_t func, ant_offset_t *out_len) {
  if (vtype(func) == kTypeBuiltin) {
    const ant_cfunc_meta_t *meta = js_as_cfunc_meta(func);
    if (!meta || !meta->name) return NULL;
    if (out_len) *out_len = (ant_offset_t)strlen(meta->name);
    return meta->name;
  }

  if (vtype(func) != kTypeFunction) return NULL;
  ant_value_t func_obj = js_func_obj(func);
  ant_value_t name = lkp_val(js, func_obj, "name", 4);
  
  if (vtype(name) == kTypeString) {
    ant_offset_t str_off = vstr(js, name, out_len);
    return (const char *)(uintptr_t)(str_off);
  }

  ant_value_t cfunc_slot = js_get_slot(func_obj, SLOT_CFUNC);
  if (vtype(cfunc_slot) == kTypeBuiltin) return get_func_name(js, cfunc_slot, out_len);
  
  return NULL;
}

bool js_cfunc_try_get_own(ant_t *js, ant_value_t cfunc, const char *key, size_t key_len, ant_value_t *out) {
  if (key_len == 4 && memcmp(key, "name", 4) == 0) {
    ant_value_t name = js_cfunc_name_value(js, cfunc);
    if (vtype(name) != kTypeUndefined) {
      *out = name;
      return true;
    }
    return false;
  }

  if (key_len == 6 && memcmp(key, "length", 6) == 0) {
    *out = js_cfunc_length_value(cfunc);
    return true;
  }

  if (key_len == 9 && memcmp(key, "prototype", 9) == 0 && js_cfunc_has_prototype(cfunc)) {
    ant_value_t promoted = js_cfunc_promote(js, cfunc);
    if (is_err(promoted)) {
      *out = promoted;
      return true;
    }
    *out = js_get(js, promoted, "prototype");
    return true;
  }

  return false;
}

const char *get_class_name(ant_t *js, ant_value_t obj, ant_offset_t *out_len, const char *skip) {
  const char *name = get_func_name(js, get_obj_ctor(js, obj), out_len);
  if (!name || *out_len == 0) return NULL;
  if (skip && *out_len == (ant_offset_t)strlen(skip) && memcmp(name, skip, *out_len) == 0) return NULL;
  return name;
}

ant_offset_t dense_iterable_length(ant_t *js, ant_value_t obj) {
  ant_offset_t doff = get_dense_buf(obj);
  if (!doff) return 0;
  ant_offset_t dense_len = dense_capacity(doff);
  ant_offset_t semantic_len = get_array_length(js, obj);
  return dense_len < semantic_len ? dense_len : semantic_len;
}

typedef struct {
  ant_value_t value;
  ant_value_t setter;
  uint32_t index;
  bool accessor;
} arr_sparse_entry_t;

typedef bool (*arr_entry_fn)(
  ant_t *js, void *ctx, ant_offset_t index, 
  ant_offset_t holes, ant_value_t value, const arr_sparse_entry_t *accessor
);

static int arr_sparse_entry_cmp(const void *a, const void *b) {
  ant_offset_t x = ((const arr_sparse_entry_t *)a)->index;
  ant_offset_t y = ((const arr_sparse_entry_t *)b)->index;
  return x < y ? -1 : x > y;
}

static void arr_for_each_entry(ant_t *js, ant_value_t obj, arr_entry_fn fn, void *ctx) {
  ant_object_t *ptr = js_obj_ptr(js_as_obj(obj));
  ant_offset_t length = get_array_length(js, obj);
  ant_offset_t d_len = dense_iterable_length(js, obj);
  ant_offset_t iter_len = d_len < length ? d_len : length;
  ant_offset_t doff = get_dense_buf(obj);

  arr_sparse_entry_t *sparse = NULL;
  defer free(sparse);
  
  size_t sparse_len = 0, sparse_cap = 0;
  uint32_t shape_count = ptr && ptr->shape ? ant_shape_count(ptr->shape) : 0;
  
  for (uint32_t i = 0; i < shape_count; i++) {
    const ant_shape_prop_t *prop = ant_shape_prop_at(ptr->shape, i);
    if (!prop || prop->type == ANT_SHAPE_KEY_SYMBOL) continue;
    
    const char *key = prop->key.interned;
    unsigned long idx;
    if (!parse_array_index(key, intern_length(key), length, &idx)) continue;
    
    if (sparse_len == sparse_cap) {
      size_t cap = sparse_cap ? sparse_cap * 2 : 8;
      arr_sparse_entry_t *grown = realloc(sparse, cap * sizeof(*grown));
      if (!grown) break;
      sparse = grown;
      sparse_cap = cap;
    }
    
    bool accessor = prop->has_getter || prop->has_setter;
    ant_value_t value = i < ptr->prop_count ? ant_object_prop_get_unchecked(ptr, i) : Ant_Value_Undefined;
    sparse[sparse_len++] = (arr_sparse_entry_t){
      .index = (uint32_t)idx, .accessor = accessor,
      .value = !accessor ? value : prop->has_getter ? prop->getter : Ant_Value_Undefined,
      .setter = prop->has_setter ? prop->setter : Ant_Value_Undefined,
    };
  }
  
  if (sparse_len > 1) qsort(sparse, sparse_len, sizeof(*sparse), arr_sparse_entry_cmp);

  size_t k = 0;
  ant_offset_t pos = 0, holes = 0;
  
  while (pos < length) {
    while (k < sparse_len && sparse[k].index < pos) k++;
    
    ant_value_t value = T_EMPTY;
    const arr_sparse_entry_t *accessor = NULL;
    if (pos < iter_len && doff) value = dense_get(doff, pos);
    if (is_empty_slot(value) && k < sparse_len && sparse[k].index == pos) {
      value = sparse[k].value;
      accessor = sparse[k].accessor ? &sparse[k] : NULL;
    }
    
    if (!is_empty_slot(value)) {
      if (holes && !fn(js, ctx, pos - holes, holes, Ant_Value_Undefined, NULL)) return;
      holes = 0;
      if (!fn(js, ctx, pos, 0, value, accessor)) return;
      pos++;
      continue;
    }
    
    ant_offset_t next = pos + 1;
    if (pos >= iter_len) next = k < sparse_len ? sparse[k].index : length;
    holes += next - pos;
    pos = next;
  }
  
  if (holes) fn(js, ctx, length - holes, holes, Ant_Value_Undefined, NULL);
}

typedef struct {
  int count;
  bool nested;
} arr_small_ctx_t;

static bool arr_small_entry(
  ant_t *js, void *ctx, ant_offset_t index, 
  ant_offset_t holes, ant_value_t value, const arr_sparse_entry_t *accessor
) {
  arr_small_ctx_t *small = ctx;
  uint8_t t = vtype(value);
  if (!holes && !accessor && (t == kTypeObject || t == kTypeArray || t == kTypeFunction)) small->nested = true;
  return ++small->count <= 4 && !small->nested;
}

static bool is_small_array(ant_t *js, ant_value_t obj) {
  if (stringify_has(js, ANT_INSPECT_EXPAND | ANT_INSPECT_INLINE)) return stringify_has(js, ANT_INSPECT_INLINE);
  arr_small_ctx_t small = {0};
  arr_for_each_entry(js, obj, arr_small_entry, &small);
  return small.count <= 4 && !small.nested;
}

typedef struct {
  char *buf;
  size_t len;
  size_t n;
  size_t room;
  ant_value_t array;
  ant_offset_t length;
  bool inline_mode;
  bool printed_first;
} arr_print_ctx_t;

__attribute__((noinline)) static size_t arr_print_accessor(ant_t *js, const arr_print_ctx_t *p, ant_value_t getter, ant_value_t setter) {
  js_inspect_builder_t builder;
  js_inspect_builder_init_fixed(&builder, js, p->buf, p->len, p->n);
  js_inspect_accessor(&builder, p->array, getter, setter);
  return builder.n;
}

__attribute__((noinline)) static size_t arr_print_holes(ant_t *js, ant_offset_t holes, char *buf, size_t len) {
  char text[48];
  size_t text_len = (size_t) snprintf(text, sizeof(text), "<%llu empty item%s>", (unsigned long long)holes, holes == 1 ? "" : "s");
  return stringify_styled(js, INSPECT_STYLE_UNDEFINED, text, text_len, buf, len);
}

static bool arr_print_entry(
  ant_t *js, void *ctx, ant_offset_t index, 
  ant_offset_t holes, ant_value_t value, const arr_sparse_entry_t *accessor
) {
  arr_print_ctx_t *p = ctx;
  if (p->printed_first) p->n += cpy(p->buf + p->n, Ant_Remaining(p->n, p->len), p->inline_mode ? ", " : ",\n", 2);
  if (!p->inline_mode) p->n += add_indent(p->buf + p->n, Ant_Remaining(p->n, p->len), js->stringify->indent);
  p->printed_first = true;
  
  if (p->room-- == 0) {
    unsigned long long more = p->length - index;
    p->n += (size_t) snprintf(p->buf + p->n, Ant_Remaining(p->n, p->len), "... %llu more item%s", more, more == 1 ? "" : "s");
    return false;
  }
  
  if (holes) p->n += arr_print_holes(js, holes, p->buf + p->n, Ant_Remaining(p->n, p->len));
  else if (accessor) p->n = arr_print_accessor(js, p, value, accessor->setter);
  else p->n += tostr(js, value, p->buf + p->n, Ant_Remaining(p->n, p->len));
    
  return true;
}

static size_t strarr_body(ant_t *js, ant_value_t obj, char *buf, size_t len) {
  ant_object_t *ptr = js_obj_ptr(js_as_obj(obj));
  ant_offset_t length = get_array_length(js, obj);
  
  ant_offset_t d_len = dense_iterable_length(js, obj);
  ant_offset_t iter_len = (d_len >= length) ? length : d_len;
  
  bool arguments = ptr && ptr->flags.arguments_object;
  ant_offset_t class_len = 0;
  const char *class_name = arguments ? NULL : get_class_name(js, obj, &class_len, "Array");
  
  bool hidden_nested = false;
  int hidden = js_inspect_hidden_count(js, obj, &hidden_nested);
  bool inline_mode = is_small_array(js, obj) && !hidden_nested;
  size_t n = 0;
  
  if (arguments) n += cpy(buf + n, Ant_Remaining(n, len), "[Arguments] ", 12);
  if (class_name) {
    n += cpy(buf + n, Ant_Remaining(n, len), class_name, class_len);
    n += (size_t) snprintf(buf + n, Ant_Remaining(n, len), "(%u) ", (unsigned) length);
  }
  
  char open = arguments ? '{' : '[';
  char close = arguments ? '}' : ']';
  if (length == 0 && hidden == 0 && !(arguments && stringify_has_shown_props(obj)))
    return n + (size_t) snprintf(buf + n, Ant_Remaining(n, len), "%c%c", open, close);
  
  n += (size_t) snprintf(buf + n, Ant_Remaining(n, len), inline_mode ? "%c " : "%c\n", open);
  if (!inline_mode) js->stringify->indent++;
  
  bool printed_first = false;
  if (arguments) for (ant_offset_t i = 0; i < iter_len; i++) {
    if (!arr_has_own(js, obj, i)) continue;
    if (printed_first) n += cpy(buf + n, Ant_Remaining(n, len), inline_mode ? ", " : ",\n", 2);
    if (!inline_mode) n += add_indent(buf + n, Ant_Remaining(n, len), js->stringify->indent);

    n += (size_t) snprintf(buf + n, Ant_Remaining(n, len), "'%u': ", (unsigned) i);
    n += tostr(js, arr_get(js, obj, i), buf + n, Ant_Remaining(n, len));
    printed_first = true;
  } else {
    arr_print_ctx_t print = {
      .buf = buf, .len = len, .n = n, .array = obj, .length = length,
      .room = js->stringify->options.max_entries, .inline_mode = inline_mode,
    };
    
    arr_for_each_entry(js, obj, arr_print_entry, &print);
    n = print.n;
    printed_first = print.printed_first;
  }

  if (ptr && ptr->shape) {
    uint32_t shape_count = ant_shape_count(ptr->shape);
    for (uint32_t i = 0; i < shape_count; i++) {
      const ant_shape_prop_t *prop = ant_shape_prop_at(ptr->shape, i);
      if (!prop || prop->type == ANT_SHAPE_KEY_SYMBOL) continue;
      
      const char *key = prop->key.interned;
      ant_offset_t klen = (ant_offset_t)intern_length(key);
      
      if (is_length_key(key, klen)) continue;
      if (!(prop->attrs & ANT_PROP_ATTR_ENUMERABLE)) continue;
      if (!arguments && is_array_index(key, klen)) continue;
      
      if (printed_first) n += cpy(buf + n, Ant_Remaining(n, len), inline_mode ? ", " : ",\n", 2);
      if (!inline_mode) n += add_indent(buf + n, Ant_Remaining(n, len), js->stringify->indent);
      
      ant_value_t val = (i < ptr->prop_count) ? ant_object_prop_get_unchecked(ptr, i) : Ant_Value_Undefined;
      if (arguments && is_array_index(key, klen)) {
        n += (size_t) snprintf(buf + n, Ant_Remaining(n, len), "'%.*s': ", (int)klen, key);
        n += tostr(js, val, buf + n, Ant_Remaining(n, len));
      } else {
        n += cpy(buf + n, Ant_Remaining(n, len), key, klen);
        n += cpy(buf + n, Ant_Remaining(n, len), ": ", 2);
        n += tostr(js, val, buf + n, Ant_Remaining(n, len));
      }
      
      printed_first = true;
    }
  }

  if (hidden) {
    js_inspect_builder_t hidden_builder;
    js_inspect_builder_init_fixed(&hidden_builder, js, buf, len, n);
    hidden_builder.inline_mode = inline_mode;
    hidden_builder.first = !printed_first;
    hidden_builder.did_indent = true;
    js_inspect_hidden_props(&hidden_builder, obj);
    n = hidden_builder.n;
  }
  
  if (!inline_mode) {
    js->stringify->indent--;
    n += cpy(buf + n, Ant_Remaining(n, len), "\n", 1);
    n += add_indent(buf + n, Ant_Remaining(n, len), js->stringify->indent);
  }
  
  return n + (size_t) snprintf(buf + n, Ant_Remaining(n, len), inline_mode ? " %c" : "%c", close);
}

static size_t strarr(ant_t *js, ant_value_t obj, char *buf, size_t len) {
  int ref = get_circular_ref(js, obj);
  if (ref) return stringify_circular(js, ref, buf, len);

  push_stringify(js, obj);
  bool arguments = js_obj_ptr(js_as_obj(obj))->flags.arguments_object;
  bool has_contents = get_array_length(js, obj) > 0 || stringify_has_shown_props(obj);
  
  size_t n = stringify_too_deep(js) && has_contents
    ? stringify_depth_marker(js, obj, arguments ? "Arguments" : "Array", buf, len)
    : strarr_body(js, obj, buf, len);
  
  pop_stringify(js);
  return stringify_ref_label(js, obj, buf, len, n);
}

static size_t strdate(ant_t *js, ant_value_t obj, char *buf, size_t len) {
  ant_value_t time_val = js_get_slot(obj, SLOT_DATA);
  if (vtype(time_val) != kTypeNumber || !isfinite(Ant_Value_AsNumberUnchecked(time_val)))
    return stringify_styled(js, INSPECT_STYLE_DATE, "Invalid Date", 12, buf, len);

  static const date_string_spec_t kSpec = {DATE_STRING_FMT_ISO, DATE_STRING_PART_ALL};
  ant_value_t iso = get_date_string(js, obj, kSpec);
  if (is_err(iso) || vtype(iso) != kTypeString) return stringify_styled(js, INSPECT_STYLE_DATE, "Invalid Date", 12, buf, len);

  ant_offset_t slen;
  ant_offset_t soff = vstr(js, iso, &slen);
  
  return stringify_styled(js, INSPECT_STYLE_DATE, (const char *)(uintptr_t)(soff), slen, buf, len);
}

static size_t strobj(ant_t *js, ant_value_t obj, char *buf, size_t len);

static size_t strobj_host_proxy(ant_t *js, ant_value_t obj, char *buf, size_t len) {
  GC_ROOT_SCOPE(root_mark, js);
  ant_value_t copy = Ant_Object_CreateBare(js);
  
  GC_ROOT_PIN(js, copy);
  (void)js_copy_data_props(js, copy, obj, NULL, 0);
  
  size_t n = strobj(js, copy, buf, len);
  
  return n;
}

static size_t strobj_error(ant_t *js, ant_value_t obj, char *buf, size_t len, size_t n) {
  js_inspect_builder_t builder;
  js_inspect_builder_init_fixed(&builder, js, buf, len, n);
  js_inspect_error(&builder, obj);
  return builder.n;
}

static size_t strobj_map(ant_t *js, ant_value_t obj, collection_table_t *map, char *buf, size_t len, size_t n) {
  js_inspect_builder_t builder;
  js_inspect_builder_init_fixed(&builder, js, buf, len, n);
  js_inspect_map(&builder, obj, map);
  return builder.n;
}

static size_t strobj_set(ant_t *js, ant_value_t obj, collection_table_t *set, char *buf, size_t len, size_t n) {
  js_inspect_builder_t builder;
  js_inspect_builder_init_fixed(&builder, js, buf, len, n);
  js_inspect_set(&builder, obj, set);
  return builder.n;
}

static ant_value_t strobj_inspect_tag(ant_t *js, ant_value_t obj) {
  ant_offset_t sym_off = (ant_offset_t)vdata(js->sym.toStringTag_sym);
  prop_meta_t meta;
  ant_value_t cur = obj;
  
  for (int hops = 0; is_object_type(cur) && !is_proxy(cur) && hops < 64; hops++) {
    if (lookup_symbol_prop_meta(js, cur, sym_off, &meta)) {
      if (cur == obj && meta.enumerable) return Ant_Value_Undefined;
      if (!meta.has_getter) {
        ant_prop_loc_t loc = lkp_sym(cur, sym_off);
        return loc.obj ? js_prop_load(loc) : Ant_Value_Undefined;
      }
      
      GC_ROOT_SAVE(mark, js);
      ant_value_t saved = Ant_Exception_Peek(js);
      GC_ROOT_PIN(js, saved);
      ant_value_t tag = js_call_getter(js, obj, meta.getter);
      if (is_err(tag) || Ant_Exception_Pending(js)) tag = Ant_Value_Undefined;
      Ant_Exception_Set(js, saved);
      GC_ROOT_RESTORE(js, mark);
      return tag;
    }
    cur = js_get_proto(js, cur);
  }
  
  return Ant_Value_Undefined;
}

static size_t strobj_trailing_props(ant_t *js, ant_value_t obj, char *buf, size_t len, size_t n) {
  js_inspect_builder_t builder;
  js_inspect_builder_init_fixed(&builder, js, buf, len, n);
  js_inspect_trailing_props(&builder, obj);
  return builder.n;
}

static size_t strobj_inspect(ant_t *js, ant_value_t obj, char *buf, size_t len, size_t n) {
  ant_value_t tag = strobj_inspect_tag(js, obj);
  js_inspect_builder_t builder;
  js_inspect_builder_init_fixed(&builder, js, buf, len, n);
  
  bool ok;
  if (vtype(tag) == kTypeString) {
    ant_offset_t tag_len = 0;
    const char *tag_str = (const char *)(uintptr_t)vstr(js, tag, &tag_len);
    ok = js_inspect_tagged_header(&builder, obj, tag_str, (size_t)tag_len);
  } else ok = js_inspect_plain_header(&builder, obj);
  
  if (ok) ok = js_inspect_object_body(&builder, obj);
  if (ok) js_inspect_close(&builder);
  return builder.n;
}

static size_t strregexp(ant_t *js, ant_value_t obj, char *buf, size_t len) {
  ant_value_t source = regexp_source_value(js, obj);
  ant_value_t flags = regexp_flags_value(js, obj);

  size_t source_len = 0, flags_len = 0;
  const char *source_str = vtype(source) == kTypeString ? js_getstr(js, source, &source_len) : "(?:)";
  const char *flags_str = vtype(flags) == kTypeString ? js_getstr(js, flags, &flags_len) : "";
  if (vtype(source) != kTypeString) source_len = 4;

  size_t n = stringify_style(js, INSPECT_STYLE_REGEXP, true, buf, len);
  n += cpy(buf + n, Ant_Remaining(n, len), "/", 1);
  n += cpy(buf + n, Ant_Remaining(n, len), source_str, source_len);
  n += cpy(buf + n, Ant_Remaining(n, len), "/", 1);
  n += cpy(buf + n, Ant_Remaining(n, len), flags_str, flags_len);
  
  return n + stringify_style(js, INSPECT_STYLE_REGEXP, false, buf + n, Ant_Remaining(n, len));
}

static size_t tostr_plain(ant_t *js, ant_value_t value, char *buf, size_t len);

static ant_inspect_style_t stringify_value_style(ant_value_t value) {
  switch (vtype(value)) {
    case kTypeUndefined: return INSPECT_STYLE_UNDEFINED;
    case kTypeNull:      return INSPECT_STYLE_NULL;
    case kTypeBool:      return INSPECT_STYLE_BOOLEAN;
    case kTypeNumber:    return INSPECT_STYLE_NUMBER;
    case kTypeBigInt:    return INSPECT_STYLE_BIGINT;
    case kTypeString:    return INSPECT_STYLE_STRING;
    case kTypeSymbol:    return INSPECT_STYLE_SYMBOL;
    default:             return INSPECT_STYLE_SPECIAL;
  }
}

static size_t strobj_boxed(ant_t *js, ant_value_t obj, ant_value_t primitive, char *buf, size_t len) {
  static const char *const names[] = {
    [kTypeString] = "String", [kTypeNumber] = "Number", [kTypeBool] = "Boolean",
    [kTypeSymbol] = "Symbol", [kTypeBigInt] = "BigInt",
  };
  
  const char *name = names[vtype(primitive)];
  ant_offset_t class_len = 0;
  const char *class_name = get_class_name(js, obj, &class_len, name);
  if (vtype(get_proto(js, obj)) == kTypeNull) {
    class_name = "null prototype";
    class_len = 14;
  }
  
  ant_inspect_style_t style = stringify_value_style(primitive);
  size_t n = stringify_style(js, style, true, buf, len);
  n += (size_t)snprintf(buf + n, Ant_Remaining(n, len), "[%s", name);
  if (class_name) n += (size_t)snprintf(buf + n, Ant_Remaining(n, len), " (%.*s)", (int)class_len, class_name);
  
  n += cpy(buf + n, Ant_Remaining(n, len), ": ", 2);
  n += tostr_plain(js, primitive, buf + n, Ant_Remaining(n, len));
  n += cpy(buf + n, Ant_Remaining(n, len), "]", 1);
  return n + stringify_style(js, style, false, buf + n, Ant_Remaining(n, len));
}

static size_t strobj_iterator(ant_t *js, ant_value_t obj, const collection_iter_state_t *state, char *buf, size_t len, size_t n) {
  js_inspect_builder_t builder;
  js_inspect_builder_init_fixed(&builder, js, buf, len, n);
  js_inspect_iterator(&builder, obj, state);
  return builder.n;
}

static size_t strobj_plain(ant_t *js, ant_value_t obj, char *buf, size_t len, size_t n) {
  if (!stringify_too_deep(js) || !stringify_has_shown_props(obj)) return strobj_inspect(js, obj, buf, len, n);
  return n + stringify_depth_marker(js, obj, "Object", buf + n, Ant_Remaining(n, len));
}

static size_t strobj_body(ant_t *js, ant_value_t obj, char *buf, size_t len, size_t n) {
  if (Ant_Error_IsInstance(js, obj)) return strobj_error(js, obj, buf, len, n);
  
  const ant_object_t *ptr = js_obj_ptr(obj);
  if (!ptr->native_tag && !ptr->extra_slots && !ptr->flags.regexp_brand) return strobj_plain(js, obj, buf, len, n);
  
  if (is_date_instance(obj)) 
    return strobj_trailing_props(js, obj, buf, len, n + strdate(js, obj, buf + n, Ant_Remaining(n, len)));
  
  if (js_obj_ptr(obj)->flags.regexp_brand) 
    return strobj_trailing_props(js, obj, buf, len, n + strregexp(js, obj, buf + n, Ant_Remaining(n, len)));
  
  TypedArrayData *ta = buffer_get_typedarray_data(obj);
  if (ta && ta->buffer) {
    bool hidden = stringify_too_deep(js) && ta->length && !stringify_is_buffer(js, obj);
    if (hidden) return n + stringify_depth_marker(js, obj, "TypedArray", buf + n, Ant_Remaining(n, len));
    return n + stringify_typedarray(js, obj, ta, buf + n, Ant_Remaining(n, len));
  }
  
  ArrayBufferData *ab = buffer_get_arraybuffer_data(obj);
  if (ab) return n + stringify_arraybuffer(js, ab, buf + n, Ant_Remaining(n, len));
  
  DataViewData *dv = buffer_get_dataview_data(obj);
  if (dv && dv->buffer) return n + stringify_dataview(js, dv, buf + n, Ant_Remaining(n, len));
  
  blob_data_t *bd = blob_get_data(obj);
  if (bd) return n + stringify_blob(bd, js_brand_id(obj) == BRAND_FILE, buf + n, Ant_Remaining(n, len));
  
  bool too_deep = stringify_too_deep(js);
  collection_table_t *map = get_map_from_obj(obj);
  if (map) return too_deep && map->size ? n + stringify_styled(js, INSPECT_STYLE_SPECIAL, "[Map]", 5, buf + n, Ant_Remaining(n, len)) : strobj_map(js, obj, map, buf, len, n);
  
  collection_table_t *set = get_set_from_obj(obj);
  if (set) return too_deep && set->size ? n + stringify_styled(js, INSPECT_STYLE_SPECIAL, "[Set]", 5, buf + n, Ant_Remaining(n, len)) : strobj_set(js, obj, set, buf, len, n);
  
  if (too_deep && stringify_has_shown_props(obj)) return strobj_plain(js, obj, buf, len, n);
  
  ant_value_t primitive = js_get_slot(obj, SLOT_PRIMITIVE);
  if (vtype(primitive) != kTypeUndefined && !lkp_interned(obj, js->intern.constructor).obj) 
    return strobj_trailing_props(js, obj, buf, len, n + strobj_boxed(js, obj, primitive, buf + n, Ant_Remaining(n, len)));
  
  map_iterator_state_t *entries = get_map_iter_state(obj);
  if (!entries) entries = get_set_iter_state(obj);
  if (entries && too_deep) {
    const char *marker = entries->type <= ITER_TYPE_MAP_ENTRIES ? "[Map Iterator]" : "[Set Iterator]";
    return n + stringify_styled(js, INSPECT_STYLE_SPECIAL, marker, 14, buf + n, Ant_Remaining(n, len));
  }
  if (entries) return strobj_iterator(js, obj, entries, buf, len, n);
  
  return strobj_plain(js, obj, buf, len, n);
}

static size_t strobj_proxy_pair(ant_t *js, ant_value_t obj, const ant_proxy_state_t *proxy, char *buf, size_t len) {
  push_stringify(js, obj);
  if (stringify_too_deep(js)) {
    pop_stringify(js);
    return cpy(buf, len, "Proxy [Array]", 13);
  }
  
  size_t n = cpy(buf, len, "Proxy [ ", 8);
  n += tostr(js, proxy->trap_target, buf + n, Ant_Remaining(n, len));
  n += cpy(buf + n, Ant_Remaining(n, len), ", ", 2);
  n += tostr(js, proxy->handler, buf + n, Ant_Remaining(n, len));
  n += cpy(buf + n, Ant_Remaining(n, len), " ]", 2);
  
  pop_stringify(js);
  return n;
}

static size_t strobj_proxy(ant_t *js, ant_value_t obj, const ant_proxy_state_t *proxy, char *buf, size_t len) {
  if (proxy->revoked) return cpy(buf, len, "<Revoked Proxy>", 15);
  if (stringify_has(js, ANT_INSPECT_SHOW_PROXY)) return strobj_proxy_pair(js, obj, proxy, buf, len);
  
  int ref = get_circular_ref(js, proxy->target);
  if (ref) return stringify_circular(js, ref, buf, len);
  
  size_t n = cpy(buf, len, "Proxy(", 6);
  n += tostr(js, proxy->trap_target, buf + n, Ant_Remaining(n, len));
  return n + cpy(buf + n, Ant_Remaining(n, len), ")", 1);
}

static size_t strobj(ant_t *js, ant_value_t obj, char *buf, size_t len) {
  if (js_proxy_is_host(obj)) return strobj_host_proxy(js, obj, buf, len);
  
  const ant_proxy_state_t *proxy = is_proxy(obj) ? get_proxy_data(obj) : NULL;
  if (proxy) return strobj_proxy(js, obj, proxy, buf, len);
  
  int ref = get_circular_ref(js, obj);
  if (ref) return stringify_circular(js, ref, buf, len);
  
  push_stringify(js, obj);
  
  size_t n = strobj_body(js, obj, buf, len, 0);
  pop_stringify(js);
  return stringify_ref_label(js, obj, buf, len, n);
}

static bool strstring_has_template(const char *str, size_t slen) {
  for (const char *p = str; (p = memchr(p, '$', (size_t)(str + slen - p))); p++)
    if (p + 1 < str + slen && p[1] == '{') return true;
  return false;
}

static char strstring_quote(const char *str, ant_offset_t slen) {
  size_t n = (size_t)slen;

  if (!memchr(str, '\'', n)) return '\'';
  if (!memchr(str, '"', n)) return '"';
  if (!memchr(str, '`', n) && !strstring_has_template(str, n)) return '`';

  return '\'';
}

static const uint8_t strstring_escape_tbl[256] = {
  [0x00] = 1, [0x01] = 1, [0x02] = 1, [0x03] = 1, [0x04] = 1, [0x05] = 1, [0x06] = 1,
  [0x07] = 1, [0x08] = 1, [0x09] = 1, [0x0a] = 1, [0x0b] = 1, [0x0c] = 1, [0x0d] = 1,
  [0x0e] = 1, [0x0f] = 1, [0x10] = 1, [0x11] = 1, [0x12] = 1, [0x13] = 1, [0x14] = 1,
  [0x15] = 1, [0x16] = 1, [0x17] = 1, [0x18] = 1, [0x19] = 1, [0x1a] = 1, [0x1b] = 1,
  [0x1c] = 1, [0x1d] = 1, [0x1e] = 1, [0x1f] = 1, [0x7f] = 1, ['\\'] = 1, [0xed] = 1,
};

static inline bool strstring_is_surrogate(const char *str, size_t left) {
  return left > 2 && (unsigned char)str[0] == 0xed && (unsigned char)str[1] >= 0xa0;
}

static ant_offset_t strstring_plain_end(const char *str, ant_offset_t i, ant_offset_t slen, char quote) {
  for (;; i++) {
    while (i < slen && !strstring_escape_tbl[(unsigned char)str[i]] && str[i] != quote) i++;
    if (i >= slen || (unsigned char)str[i] != 0xed || strstring_is_surrogate(str + i, slen - i)) return i;
  }
}

__attribute__((noinline)) static size_t strstring_bytes(const char *str, ant_offset_t slen, char *buf, size_t len) {
  char quote = strstring_quote(str, slen);

  size_t n = 0; size_t avail = 0;
  char *dst = fixed_buf_write_ptr(buf, len, n, &avail);
  
  ant_offset_t i = 0;
  n += cpy(dst, avail, &quote, 1);

  while (i < slen) {
    ant_offset_t start = i;
    const char *escaped = NULL;
    
    size_t escaped_len = 2;
    char scratch[8];

    i = strstring_plain_end(str, i, slen, quote);

    if (i > start) {
      dst = fixed_buf_write_ptr(buf, len, n, &avail);
      n += cpy(dst, avail, str + start, (size_t)(i - start));
    }

    if (i >= slen) break;

    switch (str[i]) {
      case '\n': escaped = "\\n";  break;
      case '\r': escaped = "\\r";  break;
      case '\t': escaped = "\\t";  break;
      case '\b': escaped = "\\b";  break;
      case '\f': escaped = "\\f";  break;
      case '\v': escaped = "\\v";  break;
      case '\\': escaped = "\\\\"; break;
      
      default: {
        unsigned char c = (unsigned char)str[i];
        scratch[0] = '\\';

        if (c == (unsigned char)quote) scratch[1] = quote;
        else if (c == 0xed) {
          unsigned unit = 0xd000 | (str[i + 1] & 0x3f) << 6 | (str[i + 2] & 0x3f);
          escaped_len = (size_t)snprintf(scratch, sizeof(scratch), "\\u%04x", unit);
          i += 2;
        } else {
          scratch[1] = 'x';
          scratch[2] = "0123456789ABCDEF"[c >> 4];
          scratch[3] = "0123456789ABCDEF"[c & 0x0f];
          escaped_len = 4;
        }

        escaped = scratch;
        break;
      }
    }

    dst = fixed_buf_write_ptr(buf, len, n, &avail);
    n += cpy(dst, avail, escaped, escaped_len);
    i++;
  }

  dst = fixed_buf_write_ptr(buf, len, n, &avail);
  n += cpy(dst, avail, &quote, 1);

  return n;
}

size_t strstring(ant_t *js, ant_value_t value, char *buf, size_t len) {
  ant_offset_t slen, off = vstr(js, value, &slen);
  return strstring_bytes((const char *)(uintptr_t)off, slen, buf, len);
}

__attribute__((noinline)) static size_t strstring_cut(ant_t *js, ant_value_t value, bool styled, char *buf, size_t len) {
  size_t max = js->stringify->options.max_string, length = (size_t)str_utf16_len(js, value);
  if (length > max) value = js_string_slice(js, value, 0, (double)max);
  if (is_err(value)) return 0;
  
  size_t n = styled ? stringify_style(js, INSPECT_STYLE_STRING, true, buf, len) : 0;
  n += strstring(js, value, buf + n, Ant_Remaining(n, len));
  if (styled) n += stringify_style(js, INSPECT_STYLE_STRING, false, buf + n, Ant_Remaining(n, len));
  if (length <= max) return n;
  
  size_t more = length - max;
  return n + (size_t)snprintf(buf + n, Ant_Remaining(n, len), "... %zu more character%s", more, more == 1 ? "" : "s");
}

struct func_format {
  const char *prefix;
  size_t prefix_len;
  const char *anon;
  size_t anon_len;
};

// TODO: migrate to Symbol.inspect
static const struct func_format formats[] = {
  [0] = { "[Function: ",               11, "[Function (anonymous)]",               22 },
  [1] = { "[AsyncFunction: ",          16, "[AsyncFunction (anonymous)]",          27 },
  [2] = { "[GeneratorFunction: ",      20, "[GeneratorFunction (anonymous)]",      31 },
  [3] = { "[AsyncGeneratorFunction: ", 25, "[AsyncGeneratorFunction (anonymous)]", 36 },
};

bool func_has_code(ant_value_t code_val) {
  uint8_t type = vtype(code_val);
  return type == kTypeSourceCode || type == kTypeString;
}

const char *func_code_text(ant_t *js, ant_value_t code_val) {
  if (vtype(code_val) == kTypeSourceCode) return (const char *)vptr(code_val);
  if (vtype(code_val) != kTypeString) return NULL;
  ant_offset_t len = 0;
  return (const char *)(uintptr_t)vstr(js, code_val, &len);
}

static size_t strclass(ant_t *js, ant_value_t value, const char *name, ant_offset_t name_len, char *buf, size_t len) {
  size_t n = cpy(buf, len, "[class ", 7);
  n += name && name_len > 0
    ? cpy(buf + n, Ant_Remaining(n, len), name, name_len)
    : cpy(buf + n, Ant_Remaining(n, len), "(anonymous)", 11);

  ant_offset_t parent_len = 0;
  const char *parent = get_func_name(js, get_proto(js, value), &parent_len);
  if (parent && parent_len > 0) {
    n += cpy(buf + n, Ant_Remaining(n, len), " extends ", 9);
    n += cpy(buf + n, Ant_Remaining(n, len), parent, parent_len);
  }

  return n + cpy(buf + n, Ant_Remaining(n, len), "]", 1);
}

// todo: make it work with bytecode NAME
static size_t strfunc(ant_t *js, ant_value_t value, char *buf, size_t len) {
  ant_offset_t name_len = 0;
  const char *name = get_func_name(js, value, &name_len);
  
  ant_value_t func_obj = js_func_obj(value);
  ant_value_t code_slot = js_get_slot(func_obj, SLOT_CODE);
  ant_value_t async_slot = js_get_slot(func_obj, SLOT_ASYNC);
  sv_closure_t *closure = js_func_closure(value);
  
  if (
    closure && ((closure->call_flags & SV_CALL_IS_DEFAULT_CTOR) || 
    (closure->func && closure->func->is_class_ctor))
  ) return strclass(js, value, name, name_len, buf, len);
  
  bool is_async = (async_slot == Ant_Value_True);
  bool has_code = func_has_code(code_slot);
  bool is_generator = closure != NULL && closure->func != NULL && closure->func->is_generator;
  
  const struct func_format *fmt = &formats[(is_generator ? 2 : 0) | (is_async ? 1 : 0)];
  
  if (!has_code) {
    ant_value_t cfunc_slot = js_get_slot(func_obj, SLOT_CFUNC);
    bool is_native = (vtype(cfunc_slot) == kTypeBuiltin);
    size_t n;
    
    if (name && name_len > 0) {
      n = cpy(buf, len, fmt->prefix, fmt->prefix_len);
      n += cpy(buf + n, Ant_Remaining(n, len), name, name_len);
      n += cpy(buf + n, Ant_Remaining(n, len), "]", 1);
    } else {
      n = cpy(buf, len, fmt->anon, fmt->anon_len);
    }
    
    if (!is_native) return n;
    
    ant_value_t proto = js_get_slot(func_obj, SLOT_PROTO);
    uint8_t pt = vtype(proto);
    if (pt != kTypeObject && pt != kTypeFunction) return n;
    
    ant_value_t ctor = lkp_val(js, proto, "constructor", 11);
    uint8_t ct = vtype(ctor);
    if (ct != kTypeFunction && ct != kTypeBuiltin) return n;
    
    ant_offset_t ctor_name_len = 0;
    const char *ctor_name = get_func_name(js, ctor, &ctor_name_len);
    if (ctor_name && ctor_name_len > 0) {
      n += cpy(buf + n, Ant_Remaining(n, len), " ", 1);
      n += cpy(buf + n, Ant_Remaining(n, len), ctor_name, ctor_name_len);
    }
    return n;
  }
  
  if (name && name_len > 0) {
    size_t n = cpy(buf, len, fmt->prefix, fmt->prefix_len);
    n += cpy(buf + n, Ant_Remaining(n, len), name, name_len);
    n += cpy(buf + n, Ant_Remaining(n, len), "]", 1);
    return n;
  }
  
  return cpy(buf, len, fmt->anon, fmt->anon_len);
}

static size_t strfunc_inspect(ant_t *js, ant_value_t value, char *buf, size_t len) {
  int ref = get_circular_ref(js, value);
  if (ref) return stringify_circular(js, ref, buf, len);

  push_stringify(js, value);
  size_t n = stringify_style(js, INSPECT_STYLE_SPECIAL, true, buf, len);
  n += strfunc(js, value, buf + n, Ant_Remaining(n, len));
  n += stringify_style(js, INSPECT_STYLE_SPECIAL, false, buf + n, Ant_Remaining(n, len));
  n = strobj_trailing_props(js, value, buf, len, n);
  pop_stringify(js);
  return stringify_ref_label(js, value, buf, len, n);
}

static size_t strcfunc(ant_t *js, ant_value_t value, char *buf, size_t len) {
  ant_offset_t name_len = 0;
  const char *name = get_func_name(js, value, &name_len);
  const struct func_format *fmt = &formats[0];

  if (name && name_len > 0) {
    size_t n = cpy(buf, len, fmt->prefix, fmt->prefix_len);
    n += cpy(buf + n, Ant_Remaining(n, len), name, name_len);
    n += cpy(buf + n, Ant_Remaining(n, len), "]", 1);
    return n;
  }

  return cpy(buf, len, fmt->anon, fmt->anon_len);
}

static size_t strcfunc_inspect(ant_t *js, ant_value_t value, char *buf, size_t len) {
  size_t n = stringify_style(js, INSPECT_STYLE_SPECIAL, true, buf, len);
  n += strcfunc(js, value, buf + n, Ant_Remaining(n, len));
  n += stringify_style(js, INSPECT_STYLE_SPECIAL, false, buf + n, Ant_Remaining(n, len));
  if (!stringify_has(js, ANT_INSPECT_SHOW_HIDDEN)) return n;

  js_inspect_builder_t builder;
  js_inspect_builder_init_fixed(&builder, js, buf, len, n);
  js_inspect_hidden_trailer(&builder, value);
  return builder.n;
}

static size_t strpromise(ant_t *js, ant_value_t value, char *buf, size_t len);

static size_t stringify_separated(const char *text, size_t text_len, char *buf, size_t len) {
  size_t start = text[0] == '-', digits = strspn(text + start, "0123456789");
  size_t point = start + digits;
  bool plain = digits > 0 && (point == text_len || (text[point] == '.' && strspn(text + point + 1, "0123456789") == text_len - point - 1));
  if (!plain) return cpy(buf, len, text, text_len);
  
  size_t n = 0;
  for (size_t i = 0; i < text_len; i++) {
    bool gap = i < point ? i > start && (point - i) % 3 == 0 : i > point + 1 && (i - point - 1) % 3 == 0;
    if (gap) n += cpy(buf + n, Ant_Remaining(n, len), "_", 1);
    n += cpy(buf + n, Ant_Remaining(n, len), text + i, 1);
  }
  
  return n;
}

__attribute__((noinline)) static size_t stringify_separated_number(ant_value_t value, char *buf, size_t len) {
  char text[64];
  return stringify_separated(text, js_number_to_chars(value, text, sizeof(text)), buf, len);
}

__attribute__((noinline)) static size_t stringify_separated_bigint(ant_t *js, ant_value_t value, char *buf, size_t len) {
  size_t digits = strbigint(js, value, NULL, 0);
  char *text = malloc(digits + 1);
  if (!text) return 0;
  defer free(text);
  
  return stringify_separated(text, strbigint(js, value, text, digits + 1), buf, len);
}

static ant_value_t stringify_custom_method(ant_t *js, ant_value_t obj, bool *fallback) {
  ant_value_t symbol = js->sym.inspect_custom;
  if (vtype(symbol) == kTypeSymbol && !is_proxy(obj) && lkp_sym_proto(js, obj, (ant_offset_t)vdata(symbol)).obj) {
    ant_value_t method = js_get_sym(js, obj, symbol);
    if (is_err(method)) method = js_take_thrown(js, Ant_Value_Undefined);
    
    ant_value_t ctor = js_get(js, obj, "constructor");
    bool prototype = vtype(ctor) == kTypeFunction && js_get(js, ctor, "prototype") == obj;
    if (is_callable(method)) return prototype ? Ant_Value_Undefined : method;
  }
  
  *fallback = true;
  if (vtype(obj) != kTypeObject) return Ant_Value_Undefined;
  return lkp_sym_proto_val(js, obj, (ant_offset_t)vdata(js->sym.inspect_sym));
}

static ant_value_t stringify_custom_depth(ant_t *js) {
  const ant_inspect_options_t *options = &js->stringify->options;
  if (options->max_depth < MAX_STRINGIFY_DEPTH) return Ant_Value_FromNumber(options->max_depth - js->stringify->depth);
  
  ant_value_t depth = is_object_type(options->source) ? js_get(js, options->source, "depth") : Ant_Value_Undefined;
  return vtype(depth) == kTypeNull ? depth : Ant_Value_FromNumber(ANT_INFINITY);
}

static ant_value_t stringify_call_custom(ant_t *js, ant_value_t obj, ant_value_t method, bool fallback) {
  GC_ROOT_SCOPE(mark, js);
  ant_value_t saved = Ant_Exception_Peek(js);
  GC_ROOT_PIN(js, saved);
  
  ant_value_t args[3] = { stringify_custom_depth(js), Ant_Value_Undefined, Ant_Value_Undefined };
  GC_ROOT_PIN(js, args[1]);
  
  bool native = vtype(method) == kTypeBuiltin;
  if (!native) {
    args[1] = ant_inspect_user_options(js, &js->stringify->options);
    args[2] = ant_inspect_function(js);
  }
  
  ant_value_t result = sv_call_value(js, method, obj, args, native ? 1 : 3);
  bool thrown = is_err(result) || Ant_Exception_Pending(js);
  
  js->stringify->failed = thrown && !fallback && stringify_has(js, ANT_INSPECT_THROWS);
  if (!js->stringify->failed) Ant_Exception_Set(js, saved);
  
  return thrown ? obj : result;
}

static bool stringify_custom(
  ant_t *js, ant_value_t obj, ant_value_t method, bool fallback,
  char *buf, size_t len, size_t *written
) {
  *written = 0;
  if (js->stringify->failed) return true;
  if (vtype(method) != kTypeBuiltin && stringify_has(js, ANT_INSPECT_NO_CUSTOM)) return false;
  
  ant_value_t result = Ant_Value_Undefined;
  GC_ROOT_SCOPE(mark, js);
  GC_ROOT_PIN(js, result);
  
  if (!stringify_recall(js, obj, &result)) {
    result = stringify_call_custom(js, obj, method, fallback);
    if (js->stringify->failed) return true;
    stringify_remember(js, obj, result);
  }
  
  if (result == obj) return false;
  size_t text_len = 0;
  const char *text = vtype(result) == kTypeString ? js_getstr(js, result, &text_len) : NULL;
  *written = text ? cpy(buf, len, text, text_len) : tostr(js, result, buf, len);
  
  return true;
}

ant_value_t stringify_read_getter(ant_t *js, ant_value_t obj, ant_value_t getter, bool *failed) {
  ant_value_t value;
  if (stringify_recall(js, obj, &value)) return value;
  *failed = stringify_recall(js, getter, &value);
  if (*failed) return value;
  
  value = js_call_getter(js, obj, getter);
  *failed = is_err(value);
  if (*failed) {
    ant_offset_t message_len = 0;
    ant_value_t error = js_take_thrown(js, value);
    const char *message = is_object_type(error) ? get_str_prop(js, error, "message", 7, &message_len) : NULL;
    value = js_mkstr(js, message ? message : "", message_len);
  }
  
  stringify_remember(js, *failed ? getter : obj, value);
  return value;
}

static inline size_t tostr_primitive(ant_t *js, ant_value_t value, char *buf, size_t len) {
  switch (vtype(value)) {
    case kTypeUndefined: return Ant_CopyLiteral(buf, len, "undefined");
    case kTypeNull:      return Ant_CopyLiteral(buf, len, "null");
    case kTypeBool:      return vdata(value) & 1 ? Ant_CopyLiteral(buf, len, "true") : Ant_CopyLiteral(buf, len, "false");
    
    case kTypeNumber: {
      double number = Ant_Value_AsNumberUnchecked(value);
      if (number == 0 && signbit(number)) return Ant_CopyLiteral(buf, len, "-0");
      if (stringify_has(js, ANT_INSPECT_SEPARATORS)) return stringify_separated_number(value, buf, len);
      return js_number_to_chars(value, buf, len);
    }
    case kTypeBuiltin:   return strcfunc_inspect(js, value, buf, len);
    
    case kTypeString: {
      ant_offset_t slen, off = vstr(js, value, &slen);
      if (slen > js->stringify->options.max_string) return strstring_cut(js, value, false, buf, len);
      return strstring_bytes((const char *)(uintptr_t)off, slen, buf, len);
    }
    
    case kTypeBigInt: {
      bool separated = stringify_has(js, ANT_INSPECT_SEPARATORS);
      size_t n = separated ? stringify_separated_bigint(js, value, buf, len) : strbigint(js, value, buf, len);
      return n + cpy(buf + n, Ant_Remaining(n, len), "n", 1);
    }
    
    case kTypeError: {
      if (is_err(value)) {
        ant_value_t stack = Ant_Exception_Stack(js, value);
        if (vtype(stack) == kTypeString) {
          ant_offset_t slen;
          ant_offset_t off = vstr(js, stack, &slen);
          return cpy(buf, len, (const char *)(uintptr_t)(off), slen);
        }
      }
      return Ant_CopyLiteral(buf, len, "Error");
    }
    
    case kTypeSymbol: {
      const char *desc = js_sym_desc(value);
      if (desc) return (size_t) snprintf(buf, len, "Symbol(%s)", desc);
      return Ant_CopyLiteral(buf, len, "Symbol()");
    }
    
    default: return (size_t) snprintf(buf, len, "VTYPE%d", vtype(value));
  }
}

static size_t tostr_plain(ant_t *js, ant_value_t value, char *buf, size_t len) {
  return tostr_primitive(js, value, buf, len);
}

__attribute__((noinline)) static size_t tostr_colored(ant_t *js, ant_value_t value, char *buf, size_t len) {
  if (vtype(value) == kTypeString) return strstring_cut(js, value, true, buf, len);
  if (vtype(value) == kTypeBuiltin) return tostr_plain(js, value, buf, len);
  
  ant_inspect_style_t style = stringify_value_style(value);
  size_t n = stringify_style(js, style, true, buf, len);
  n += tostr_plain(js, value, buf + n, Ant_Remaining(n, len));
  return n + stringify_style(js, style, false, buf + n, Ant_Remaining(n, len));
}

__attribute__((noinline)) static size_t tostr_object(ant_t *js, ant_value_t value, char *buf, size_t len) {
  if (sv_check_c_stack_overflow(js))
    return Ant_CopyLiteral(buf, len, "[Object: Inspection interrupted prematurely. Maximum call stack size exceeded.]");
  
  size_t written;
  bool fallback = false;
  ant_value_t method = stringify_custom_method(js, value, &fallback);
  if (is_callable(method) && stringify_custom(js, value, method, fallback, buf, len, &written)) return written;
  
  switch (vtype(value)) {
    case kTypeArray:     return strarr(js, value, buf, len);
    case kTypePromise:   return strpromise(js, value, buf, len);
    case kTypeFunction:  return strfunc_inspect(js, value, buf, len);
    case kTypeGenerator: return strobj(js, mkval(kTypeObject, vdata(value)), buf, len);
    default:             return strobj(js, value, buf, len);
  }
}

size_t tostr(ant_t *js, ant_value_t value, char *buf, size_t len) {
  if (is_object_type(value)) return tostr_object(js, value, buf, len);
  if (stringify_has(js, ANT_INSPECT_COLORS)) return tostr_colored(js, value, buf, len);
  return tostr_primitive(js, value, buf, len);
}

static char *tostr_alloc(ant_t *js, ant_value_t value) {
  size_t cap = 64;
  char *buf = calloc(1, cap);
  uint32_t results = js->stringify->result_index;
  size_t n = tostr(js, value, buf, cap);
  if (n >= cap) {
    free(buf);
    buf = calloc(1, n + 1);
    js->stringify->result_index = results;
    tostr(js, value, buf, n + 1);
  }
  return buf;
}

static js_cstr_t js_cstr_render(
  ant_t *js, ant_value_t value,
  char *stack_buf, size_t stack_size, bool quote_strings
) {
  js_cstr_t out = { .ptr = "", .len = 0, .needs_free = false };

  if (is_err(value)) {
    if (is_err(value)) {
      ant_value_t stack = Ant_Exception_Stack(js, value);
      if (vtype(stack) == kTypeString) {
        ant_offset_t slen;
        ant_offset_t off = vstr(js, stack, &slen);
        out.ptr = (const char *)(uintptr_t)(off);
        out.len = slen;
        return out;
      }
    }
    out.ptr = "Error";
    out.len = 5;
    return out;
  }

  if (!quote_strings && vtype(value) == kTypeString) {
    size_t len = 0;
    char *str = js_getstr(js, value, &len);
    out.ptr = str ? str : ""; out.len = len;
    return out;
  }

  size_t capacity = stack_size;
  char *buf = stack_buf;
  out.needs_free = false;

  if (!buf || capacity == 0) {
    capacity = 64;
    buf = calloc(1, capacity);
    if (!buf) return out;
    out.needs_free = true;
  }

  for (;;) {
    stringify_begin_pass(js);
    size_t len = tostr(js, value, buf, capacity);

    if (len < capacity - 1) {
      out.ptr = buf;
      out.len = len;
      return out;
    }

    size_t new_capacity = len + 2 > capacity * 2 ? len + 2 : capacity * 2;
    char *next = out.needs_free 
      ? realloc(buf, new_capacity) 
      : calloc(1, new_capacity);
    
    if (!next) {
      if (out.needs_free) free(buf);
      out.ptr = ""; out.len = 0;
      out.needs_free = false;
      return out;
    }

    if (!out.needs_free) {
      memcpy(next, buf, capacity);
      out.needs_free = true;
    }

    buf = next;
    capacity = new_capacity;
  }
}

static js_cstr_t js_cstr_impl(
  ant_t *js, ant_value_t value, char *stack_buf, size_t stack_size, 
  bool quote_strings, const ant_inspect_options_t *options
) {
  ant_stringify_ctx_t ctx;
  ant_stringify_enter(js, &ctx, options);
  ctx.keeps_results = true;
  
  js_cstr_t out = js_cstr_render(js, value, stack_buf, stack_size, quote_strings);
  Ant_List_Remove(&ctx);
  
  return out;
}

js_cstr_t js_to_cstr(ant_t *js, ant_value_t value, char *stack_buf, size_t stack_size) {
  return js_cstr_impl(js, value, stack_buf, stack_size, false, &ANT_INSPECT_DEFAULTS);
}

js_cstr_t js_inspect_cstr(ant_t *js, ant_value_t value, char *stack_buf, size_t stack_size) {
  return js_cstr_impl(js, value, stack_buf, stack_size, true, &ANT_INSPECT_DEFAULTS);
}

js_cstr_t js_inspect_cstr_opts(ant_t *js, ant_value_t value, char *stack_buf, size_t stack_size, const ant_inspect_options_t *options) {
  return js_cstr_impl(js, value, stack_buf, stack_size, true, options);
}

ant_value_t js_tostring_val(ant_t *js, ant_value_t value) {
  uint8_t t = vtype(value);
  char *buf; size_t len, buflen;
  
  static const void *jump_table[] = {
    [kTypeObject] = &&L_OBJ, [kTypeString] = &&L_STR,
    [kTypeUndefined] = &&L_UNDEF, [kTypeNull] = &&L_NULL, [kTypeNumber] = &&L_NUM,
    [kTypeBool] = &&L_BOOL, [kTypeFunction] = &&L_OBJ, [kTypeBuiltin] = &&L_OBJ,
    [kTypeError] = &&L_DEFAULT, [kTypeArray] = &&L_OBJ,
    [kTypePromise] = &&L_DEFAULT, [kTypeTypedArray] = &&L_DEFAULT,
    [kTypeBigInt] = &&L_BIGINT, [kTypeSymbol] = &&L_DEFAULT,
    [kTypeGenerator] = &&L_DEFAULT
  };
  
  if (t < sizeof(jump_table) / sizeof(jump_table[0])) goto *jump_table[t];
  goto L_DEFAULT;

  L_STR:   return value;
  L_UNDEF: return js_mkstr(js, "undefined", 9);
  L_NULL:  return js_mkstr(js, "null", 4);
  L_BOOL:  return vdata(value) ? js_mkstr(js, "true", 4) : js_mkstr(js, "false", 5);
  L_OBJ:   return coerce_to_str_hint(js, value, 1);
  
  L_NUM: {
    int32_t integer;
    if (ant_number_as_int32(Ant_Value_AsNumberUnchecked(value), &integer)) return js_mkstr_int32(js, integer);
    char num_buf[32];
    len = js_number_to_chars(value, num_buf, sizeof(num_buf));
    return js_mkstr_ascii(js, num_buf, len);
  }
    
  L_BIGINT: {
    buflen = bigint_digits_len(js, value);
    char bigint_stack_buf[128];
    
    size_t capacity = buflen + 2;
    bool needs_free = capacity > sizeof(bigint_stack_buf);
    buf = needs_free ? (char *)calloc(1, capacity) : bigint_stack_buf;
    
    if (!buf) return js_mkerr(js, "oom");
    len = strbigint(js, value, buf, capacity);
    
    ant_value_t result = js_mkstr(js, buf, len);
    if (needs_free) free(buf);
    
    return result;
  }
    
  L_DEFAULT: {
    buf = tostr_alloc(js, value);
    ant_value_t result = js_mkstr(js, buf, strlen(buf));
    free(buf); return result;
  }
}

static const char *js_str_render(ant_t *js, ant_value_t value) {
  if (is_err(value)) {
    if (is_err(value)) {
      ant_value_t stack = Ant_Exception_Stack(js, value);
      if (vtype(stack) == kTypeString) {
        ant_offset_t slen, off = vstr(js, stack, &slen);
        return (const char *)(uintptr_t)off;
      }
    }
    return "Error";
  }
  
  size_t capacity = 4096;
  char *buf = (char *)calloc(1, capacity);
  if (!buf) return "";
  
  size_t len;
  for (;;) {
    stringify_begin_pass(js);
    len = tostr(js, value, buf, capacity);
    
    if (len < capacity - 1) break;
    
    capacity = len + 2 > capacity * 2 ? len + 2 : capacity * 2;
    buf = (char *)realloc(buf, capacity);
    if (!buf) return "";
  }
  
  ant_value_t str = js_mkstr(js, buf, len);
  free(buf);
  
  if (is_err(str)) return "";
  ant_offset_t off = vstr(js, str, NULL);
  return (const char *)(uintptr_t)off;
}

const char *js_str(ant_t *js, ant_value_t value) {
  ant_stringify_ctx_t ctx;
  ant_stringify_enter(js, &ctx, &ANT_INSPECT_DEFAULTS);
  ctx.options.max_string = ANT_INSPECT_UNLIMITED;
  ctx.keeps_results = true;
  
  const char *out = js_str_render(js, value);
  Ant_List_Remove(&ctx);
  
  return out;
}

static size_t strpromise(ant_t *js, ant_value_t value, char *buf, size_t len) {
  ant_promise_state_t *pd = js_promise_data(js, value, false);
  bool flat = stringify_has(js, ANT_INSPECT_INLINE);
  const char *line = flat ? " " : "\n  ";
  
  size_t n = (size_t)snprintf(buf, len, "Promise {%s", line);
  if (!pd || pd->state == 0) n += stringify_styled(js, INSPECT_STYLE_SPECIAL, "<pending>", 9, buf + n, Ant_Remaining(n, len));
  else {
    if (pd->state == 2) {
      n += stringify_styled(js, INSPECT_STYLE_SPECIAL, "<rejected>", 10, buf + n, Ant_Remaining(n, len));
      n += cpy(buf + n, Ant_Remaining(n, len), " ", 1);
    }
    n += tostr(js, pd->value, buf + n, Ant_Remaining(n, len));
  }
  
  n += (size_t)snprintf(buf + n, Ant_Remaining(n, len), ",%sSymbol(async_id): %u", line, js_promise_id(js, value));
  if (pd && vtype(pd->trigger_parent) == kTypePromise) 
    n += (size_t)snprintf(buf + n, Ant_Remaining(n, len), ",%sSymbol(trigger_async_id): %u", line, js_promise_id(js, pd->trigger_parent));
  
  return n + cpy(buf + n, Ant_Remaining(n, len), flat ? " }" : "\n}", 2);
}
