#ifdef ANT_HAVE_INTL
#include "intl_internal.h"

_Pragma("clang attribute push(__attribute__((minsize)), apply_to = function)")

static const char *const lf_types[] = {
#define INTL_LF_TYPE(name) name,
#include "intl/listformat.h"
};
static const char *const lf_styles[] = {
#define INTL_LF_STYLE(name) name,
#include "intl/listformat.h"
};

static ant_value_t listformat_constructor(ant_params_t) {
  if (vtype(call_new_target) == kTypeUndefined)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Constructor Intl.ListFormat requires 'new'");

  ant_value_t obj = intl_new_object(js, js->builtins.intl_listformat_proto, call_new_target, BRAND_INTL_LISTFORMAT);
  if (is_err(obj)) return obj;

  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, obj);
  intl_resolved_t resolved;
  ant_value_t status = intl_resolve(js, nargs > 0 ? args[0] : Ant_Value_Undefined, &resolved);
  GC_ROOT_PIN(js, resolved.locale);

  ant_value_t options = Ant_Value_Undefined;
  int type = 0, style = 0;
  if (!is_err(status)) status = options = intl_get_options_object(js, nargs > 1 ? args[1] : Ant_Value_Undefined);
  if (!is_err(status)) status = intl_locale_matcher(js, options);
  if (!is_err(status)) status = intl_option_enum(js, options, "type", lf_types, 3, 0, &type);
  if (!is_err(status)) status = intl_option_enum(js, options, "style", lf_styles, 3, 0, &style);
  if (is_err(status)) {
    GC_ROOT_RESTORE(js, mark);
    return status;
  }

  ant_value_t state = intl_state(obj, BRAND_INTL_LISTFORMAT);
  js_set(js, state, "locale", resolved.locale);
  intl_state_set_int(js, state, "type", type);
  intl_state_set_int(js, state, "style", style);
  GC_ROOT_RESTORE(js, mark);
  return obj;
}

static iter_action_t listformat_collect(ant_t *js, ant_value_t value, void *ctx, ant_value_t *out) {
  if (vtype(value) != kTypeString) {
    *out = js_mkerr_typed(js, JS_ERR_TYPE, "Iterable yielded a value which is not a string");
    return ITER_ERROR;
  }
  js_arr_push(js, *(ant_value_t *)ctx, value);
  return ITER_CONTINUE;
}

ant_value_t intl_string_list(ant_t *js, ant_value_t list) {
  ant_value_t items = Ant_Array_Create(js);
  if (is_err(items) || vtype(list) == kTypeUndefined) return items;

  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, items);
  ant_value_t result = js_iter_foreach(js, list, listformat_collect, &items);
  GC_ROOT_RESTORE(js, mark);
  return is_err(result) ? result : items;
}

ant_value_t intl_list_format(ant_t *js, ant_value_t locale, int type, int style, ant_value_t items, bool parts) {
  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, items);
  size_t count = (size_t)js_arr_len(js, items);
  const char **ptrs = calloc(count + 1, sizeof(*ptrs));
  size_t *lens = calloc(count + 1, sizeof(*lens));
  if (!ptrs || !lens) {
    free(ptrs);
    free(lens);
    GC_ROOT_RESTORE(js, mark);
    return js_mkerr(js, "oom");
  }
  for (size_t i = 0; i < count; i++) ptrs[i] = js_getstr(js, js_arr_get(js, items, (ant_offset_t)i), &lens[i]);

  size_t locale_len = 0;
  const char *locale_text = js_getstr(js, locale, &locale_len);
  ant_intl_out_t *out = ant_intl_list_format(locale_text, locale_len, (uint8_t)type, (uint8_t)style, ptrs, lens, count);
  free(ptrs);
  if (!out) {
    free(lens);
    GC_ROOT_RESTORE(js, mark);
    return js_mkerr(js, "list formatting failed");
  }

  size_t text_len = 0;
  const char *text = ant_intl_out_text(out, &text_len);
  ant_value_t result;
  if (!parts) result = js_mkstr(js, text, text_len);
  else {
    result = Ant_Array_Create(js);
    GC_ROOT_PIN(js, result);
    size_t part_count = ant_intl_out_part_count(out), element = 0;
    for (size_t i = 0; i < part_count; i++) {
      uint32_t start, end;
      uint8_t source;
      bool is_element = ant_intl_out_part(out, i, &start, &end, &source) == ANT_INTL_PART_ELEMENT;
      while (is_element && element < count && lens[element] == 0) element++;
      ant_value_t value = is_element ? js_arr_get(js, items, (ant_offset_t)element++) : js_mkstr(js, text + start, end - start);
      js_arr_push(js, result, intl_make_part(js, is_element ? "element" : "literal", value));
    }
  }

  free(lens);
  ant_intl_out_free(out);
  GC_ROOT_RESTORE(js, mark);
  return result;
}

static ant_value_t listformat_run(ant_t *js, ant_value_t self, ant_value_t list, bool parts, const char *method) {
  ant_value_t state = intl_state(self, BRAND_INTL_LISTFORMAT);
  if (!is_object_type(state)) return intl_incompatible(js, method);

  ant_value_t items = intl_string_list(js, list);
  if (is_err(items)) return items;
  return intl_list_format(js, js_get(js, state, "locale"), intl_state_int(js, state, "type"), intl_state_int(js, state, "style"), items, parts);
}

static ant_value_t listformat_format(ant_params_t) {
  return listformat_run(js, call_this, nargs > 0 ? args[0] : Ant_Value_Undefined, false, "Intl.ListFormat.prototype.format");
}

static ant_value_t listformat_format_to_parts(ant_params_t) {
  return listformat_run(js, call_this, nargs > 0 ? args[0] : Ant_Value_Undefined, true, "Intl.ListFormat.prototype.formatToParts");
}

static ant_value_t listformat_resolved_options(ant_params_t) {
  ant_value_t state = intl_state(call_this, BRAND_INTL_LISTFORMAT);
  if (!is_object_type(state)) return intl_incompatible(js, "Intl.ListFormat.prototype.resolvedOptions");

  ant_value_t obj = Ant_Object_Create(js);
  js_set(js, obj, "locale", js_get(js, state, "locale"));
  js_set(js, obj, "type", intl_str(js, lf_types[intl_state_int(js, state, "type")]));
  js_set(js, obj, "style", intl_str(js, lf_styles[intl_state_int(js, state, "style")]));
  return obj;
}

void intl_init_listformat(ant_t *js, ant_value_t intl) {
  ant_value_t proto = js->builtins.intl_listformat_proto = Ant_Object_Create(js);
  defmethod(js, proto, "format", 6, Ant_Function_CreateWithArity(listformat_format, 1));
  defmethod(js, proto, "formatToParts", 13, Ant_Function_CreateWithArity(listformat_format_to_parts, 1));
  defmethod(js, proto, "resolvedOptions", 15, Ant_Function_Create(listformat_resolved_options));
  ant_value_t ctor = Ant_Function_CreateIntrinsicConstructor(js, listformat_constructor, proto, "ListFormat", 0);
  intl_define_class(js, intl, "ListFormat", ctor, proto, "Intl.ListFormat", true);
}

#pragma clang attribute pop
#endif
