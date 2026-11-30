#ifdef ANT_HAVE_INTL
#include "intl_internal.h"

#include "modules/iterator.h"
#include "modules/string.h"

_Pragma("clang attribute push(__attribute__((minsize)), apply_to = function)")

static const char *const sg_granularities[] = {
#define INTL_SG_GRANULARITY(name) name,
#include "intl/segmenter.h"
};

static ant_value_t segmenter_constructor(ant_params_t) {
  if (vtype(call_new_target) == kTypeUndefined)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Constructor Intl.Segmenter requires 'new'");

  ant_value_t obj = intl_new_object(js, js->builtins.intl_segmenter_proto, call_new_target, BRAND_INTL_SEGMENTER);
  if (is_err(obj)) return obj;

  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, obj);
  intl_resolved_t resolved;
  ant_value_t status = intl_resolve(js, nargs > 0 ? args[0] : Ant_Value_Undefined, &resolved);
  GC_ROOT_PIN(js, resolved.locale);

  ant_value_t options = Ant_Value_Undefined;
  int granularity = 0;
  if (!is_err(status)) status = options = intl_get_options_object(js, nargs > 1 ? args[1] : Ant_Value_Undefined);
  if (!is_err(status)) status = intl_locale_matcher(js, options);
  if (!is_err(status)) status = intl_option_enum(js, options, "granularity", sg_granularities, 3, 0, &granularity);
  if (is_err(status)) {
    GC_ROOT_RESTORE(js, mark);
    return status;
  }

  ant_value_t state = intl_state(obj, BRAND_INTL_SEGMENTER);
  js_set(js, state, "locale", resolved.locale);
  intl_state_set_int(js, state, "granularity", granularity);
  GC_ROOT_RESTORE(js, mark);
  return obj;
}

static ant_value_t segmenter_resolved_options(ant_params_t) {
  ant_value_t state = intl_state(call_this, BRAND_INTL_SEGMENTER);
  if (!is_object_type(state)) return intl_incompatible(js, "Intl.Segmenter.prototype.resolvedOptions");

  ant_value_t obj = Ant_Object_Create(js);
  js_set(js, obj, "locale", js_get(js, state, "locale"));
  js_set(js, obj, "granularity", intl_str(js, sg_granularities[intl_state_int(js, state, "granularity")]));
  return obj;
}

static ant_value_t segmenter_segment(ant_params_t) {
  ant_value_t state = intl_state(call_this, BRAND_INTL_SEGMENTER);
  if (!is_object_type(state)) return intl_incompatible(js, "Intl.Segmenter.prototype.segment");

  ant_value_t string = intl_to_string(js, nargs > 0 ? args[0] : Ant_Value_Undefined);
  if (is_err(string)) return string;

  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, string);
  ant_value_t segments = intl_new_object(js, js->builtins.intl_segments_proto, Ant_Value_Undefined, BRAND_INTL_SEGMENTS);
  GC_ROOT_PIN(js, segments);

  ant_value_t segments_state = intl_state(segments, BRAND_INTL_SEGMENTS);
  js_set(js, segments_state, "string", string);
  intl_state_set_int(js, segments_state, "granularity", intl_state_int(js, state, "granularity"));
  GC_ROOT_RESTORE(js, mark);
  return segments;
}

typedef struct {
  double byte, unit;
} segment_cursor_t;

static segment_cursor_t segment_cursor_load(ant_t *js, ant_value_t state) {
  ant_value_t byte = js_get(js, state, "byte"), unit = js_get(js, state, "unit");
  if (vtype(byte) != kTypeNumber || vtype(unit) != kTypeNumber) return (segment_cursor_t){ 0, 0 };
  return (segment_cursor_t){ Ant_Value_AsNumberUnchecked(byte), Ant_Value_AsNumberUnchecked(unit) };
}

static void segment_cursor_store(ant_t *js, ant_value_t state, segment_cursor_t cursor) {
  js_set(js, state, "byte", Ant_Value_FromNumber(cursor.byte));
  js_set(js, state, "unit", Ant_Value_FromNumber(cursor.unit));
}

static ant_value_t segments_find(ant_t *js, ant_value_t segments, segment_cursor_t from, double target, segment_cursor_t *start, segment_cursor_t *end) {
  ant_value_t string = js_get(js, segments, "string");
  int granularity = intl_state_int(js, segments, "granularity");
  size_t len = 0;
  const char *text = js_getstr(js, string, &len);
  size_t offset = (size_t)from.byte;
  if (offset >= len || target - from.unit >= (double)(len - offset)) return Ant_Value_Undefined;

  uint64_t found[ANT_INTL_SEGMENT_FIELDS];
  if (!ant_intl_segment_seek((uint8_t)granularity, text + offset, len - offset, (uint64_t)(target - from.unit), found)) return Ant_Value_Undefined;

  *start = (segment_cursor_t){ from.byte + (double)found[ANT_INTL_SEGMENT_START], from.unit + (double)found[ANT_INTL_SEGMENT_UNITS_BEFORE] };
  *end = (segment_cursor_t){ from.byte + (double)found[ANT_INTL_SEGMENT_END], start->unit + (double)found[ANT_INTL_SEGMENT_UNITS] };

  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, string);
  ant_value_t data = Ant_Object_Create(js);
  GC_ROOT_PIN(js, data);
  text = js_getstr(js, string, &len);
  js_set(js, data, "segment", js_mkstr_byte_range(js, text, (size_t)start->byte, (size_t)(end->byte - start->byte)));
  js_set(js, data, "index", Ant_Value_FromNumber(start->unit));
  js_set(js, data, "input", string);
  if (granularity == 1) js_set(js, data, "isWordLike", Ant_Value_FromBool(found[ANT_INTL_SEGMENT_WORD_LIKE] != 0));
  GC_ROOT_RESTORE(js, mark);
  return data;
}

static ant_value_t segments_containing(ant_params_t) {
  ant_value_t state = intl_state(call_this, BRAND_INTL_SEGMENTS);
  if (!is_object_type(state)) return intl_incompatible(js, "%Segments.prototype%.containing");

  double position = 0;
  ant_value_t status = string_to_integer_or_infinity(js, nargs > 0 ? args[0] : Ant_Value_Undefined, &position);
  if (is_err(status)) return status;
  if (position < 0) return Ant_Value_Undefined;

  segment_cursor_t from = segment_cursor_load(js, state), start, end;
  if (position < from.unit) from = (segment_cursor_t){ 0, 0 };
  ant_value_t data = segments_find(js, state, from, position, &start, &end);
  if (is_object_type(data)) segment_cursor_store(js, state, start);
  return data;
}

static ant_value_t segments_iterator(ant_params_t) {
  ant_value_t state = intl_state(call_this, BRAND_INTL_SEGMENTS);
  if (!is_object_type(state)) return intl_incompatible(js, "%Segments.prototype%[@@iterator]");

  ant_value_t iterator = intl_new_object(js, js->builtins.intl_segment_iterator_proto, Ant_Value_Undefined, BRAND_INTL_SEGMENT_ITERATOR);
  if (is_err(iterator)) return iterator;
  js_set(js, intl_state(iterator, BRAND_INTL_SEGMENT_ITERATOR), "segments", state);
  return iterator;
}

static ant_value_t segment_iterator_next(ant_params_t) {
  ant_value_t state = intl_state(call_this, BRAND_INTL_SEGMENT_ITERATOR);
  if (!is_object_type(state)) return intl_incompatible(js, "%SegmentIterator.prototype%.next");

  segment_cursor_t from = segment_cursor_load(js, state), start, end;
  ant_value_t data = segments_find(js, js_get(js, state, "segments"), from, from.unit, &start, &end);
  if (!is_object_type(data)) return js_iter_result(js, false, Ant_Value_Undefined);

  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, data);
  segment_cursor_store(js, state, end);
  ant_value_t result = js_iter_result(js, true, data);
  GC_ROOT_RESTORE(js, mark);
  return result;
}

void intl_init_segmenter(ant_t *js, ant_value_t intl) {
  ant_value_t proto = js->builtins.intl_segmenter_proto = Ant_Object_Create(js);
  defmethod(js, proto, "segment", 7, Ant_Function_CreateWithArity(segmenter_segment, 1));
  defmethod(js, proto, "resolvedOptions", 15, Ant_Function_Create(segmenter_resolved_options));
  ant_value_t ctor = Ant_Function_CreateIntrinsicConstructor(js, segmenter_constructor, proto, "Segmenter", 0);
  intl_define_class(js, intl, "Segmenter", ctor, proto, "Intl.Segmenter", true);

  ant_value_t segments_proto = js->builtins.intl_segments_proto = Ant_Object_Create(js);
  defmethod(js, segments_proto, "containing", 10, Ant_Function_CreateWithArity(segments_containing, 1));
  defmethod_sym(js, segments_proto, js->sym.iterator_sym, Ant_Function_CreateWithMeta(segments_iterator, "[Symbol.iterator]", 0, 0));

  ant_value_t iterator_proto = js->builtins.intl_segment_iterator_proto = Ant_Object_CreateBare(js);
  if (is_object_type(js->sym.iterator_proto)) js_set_proto_init(iterator_proto, js->sym.iterator_proto);
  defmethod(js, iterator_proto, "next", 4, Ant_Function_Create(segment_iterator_next));
  js_set_tostringtag(js, iterator_proto, intl_str(js, "Segmenter String Iterator"));
}

#pragma clang attribute pop
#endif
