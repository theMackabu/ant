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
  int granularity = intl_state_int(js, state, "granularity");
  ant_value_t segments = intl_new_object(js, js->builtins.intl_segments_proto, Ant_Value_Undefined, BRAND_INTL_SEGMENTS);
  GC_ROOT_PIN(js, segments);
  ant_value_t bounds = Ant_Array_Create(js);
  GC_ROOT_PIN(js, bounds);

  size_t len = 0;
  const char *text = js_getstr(js, string, &len);
  ant_intl_out_t *out = ant_intl_segment((uint8_t)granularity, text, len);
  if (!out) {
    GC_ROOT_RESTORE(js, mark);
    return js_mkerr(js, "segmentation failed");
  }

  size_t count = ant_intl_out_part_count(out);
  for (size_t i = 0; i + 1 < count; i += 2) {
    uint32_t start, end, first, last;
    uint8_t source;
    uint8_t word_like = ant_intl_out_part(out, i, &start, &end, &source);
    ant_intl_out_part(out, i + 1, &first, &last, &source);
    js_arr_push(js, bounds, Ant_Value_FromNumber(first));
    js_arr_push(js, bounds, Ant_Value_FromNumber(last));
    js_arr_push(js, bounds, Ant_Value_FromNumber(start));
    js_arr_push(js, bounds, Ant_Value_FromNumber(end));
    js_arr_push(js, bounds, Ant_Value_FromBool(word_like));
  }
  ant_intl_out_free(out);

  ant_value_t segments_state = intl_state(segments, BRAND_INTL_SEGMENTS);
  js_set(js, segments_state, "string", string);
  js_set(js, segments_state, "bounds", bounds);
  intl_state_set_int(js, segments_state, "granularity", granularity);
  GC_ROOT_RESTORE(js, mark);
  return segments;
}

static ant_value_t segments_data(ant_t *js, ant_value_t state, ant_offset_t index) {
  ant_value_t bounds = js_get(js, state, "bounds");
  ant_value_t string = js_get(js, state, "string");
  ant_offset_t base = index * 5;

  GC_ROOT_SAVE(mark, js);
  ant_value_t obj = Ant_Object_Create(js);
  GC_ROOT_PIN(js, obj);
  size_t start = (size_t)Ant_Value_AsNumberUnchecked(js_arr_get(js, bounds, base + 2));
  size_t end = (size_t)Ant_Value_AsNumberUnchecked(js_arr_get(js, bounds, base + 3));
  const char *text = js_getstr(js, string, NULL);
  js_set(js, obj, "segment", js_mkstr_byte_range(js, text, start, end - start));
  js_set(js, obj, "index", js_arr_get(js, bounds, base));
  js_set(js, obj, "input", string);
  if (intl_state_int(js, state, "granularity") == 1) js_set(js, obj, "isWordLike", js_arr_get(js, bounds, base + 4));
  GC_ROOT_RESTORE(js, mark);
  return obj;
}

static ant_value_t segments_containing(ant_params_t) {
  ant_value_t state = intl_state(call_this, BRAND_INTL_SEGMENTS);
  if (!is_object_type(state)) return intl_incompatible(js, "%Segments.prototype%.containing");

  double position = 0;
  ant_value_t status = string_to_integer_or_infinity(js, nargs > 0 ? args[0] : Ant_Value_Undefined, &position);
  if (is_err(status)) return status;

  ant_value_t bounds = js_get(js, state, "bounds");
  ant_offset_t count = js_arr_len(js, bounds) / 5;
  if (position < 0 || count == 0) return Ant_Value_Undefined;

  ant_offset_t low = 0, high = count;
  while (low < high) {
    ant_offset_t mid = low + (high - low) / 2;
    double end = Ant_Value_AsNumberUnchecked(js_arr_get(js, bounds, mid * 5 + 1));
    if (position < end) high = mid;
    else low = mid + 1;
  }
  return low < count ? segments_data(js, state, low) : Ant_Value_Undefined;
}

static ant_value_t segments_iterator(ant_params_t) {
  ant_value_t state = intl_state(call_this, BRAND_INTL_SEGMENTS);
  if (!is_object_type(state)) return intl_incompatible(js, "%Segments.prototype%[@@iterator]");

  ant_value_t iterator = intl_new_object(js, js->builtins.intl_segment_iterator_proto, Ant_Value_Undefined, BRAND_INTL_SEGMENT_ITERATOR);
  if (is_err(iterator)) return iterator;
  ant_value_t iterator_state = intl_state(iterator, BRAND_INTL_SEGMENT_ITERATOR);
  js_set(js, iterator_state, "segments", state);
  intl_state_set_int(js, iterator_state, "next", 0);
  return iterator;
}

static ant_value_t segment_iterator_next(ant_params_t) {
  ant_value_t state = intl_state(call_this, BRAND_INTL_SEGMENT_ITERATOR);
  if (!is_object_type(state)) return intl_incompatible(js, "%SegmentIterator.prototype%.next");

  ant_value_t segments = js_get(js, state, "segments");
  ant_offset_t index = (ant_offset_t)intl_state_int(js, state, "next");
  ant_offset_t count = js_arr_len(js, js_get(js, segments, "bounds")) / 5;
  if (index >= count) return js_iter_result(js, false, Ant_Value_Undefined);

  intl_state_set_int(js, state, "next", (int)index + 1);
  return js_iter_result(js, true, segments_data(js, segments, index));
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
