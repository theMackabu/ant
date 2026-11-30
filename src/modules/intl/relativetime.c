#ifdef ANT_HAVE_INTL
#include "intl_internal.h"

#include <math.h>

_Pragma("clang attribute push(__attribute__((minsize)), apply_to = function)")

static const char *const rtf_styles[] = {
#define INTL_RTF_STYLE(name) name,
#include "intl/relativetime.h"
};
static const char *const rtf_numerics[] = {
#define INTL_RTF_NUMERIC(name) name,
#include "intl/relativetime.h"
};
static const char *const rtf_units[] = {
#define INTL_RTF_UNIT(name) name,
#include "intl/relativetime.h"
};

static ant_value_t relativetime_constructor(ant_params_t) {
  if (vtype(call_new_target) == kTypeUndefined)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Constructor Intl.RelativeTimeFormat requires 'new'");

  ant_value_t obj = intl_new_object(js, js->builtins.intl_relativetimeformat_proto, call_new_target, BRAND_INTL_RELATIVETIMEFORMAT);
  if (is_err(obj)) return obj;

  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, obj);
  intl_resolved_t resolved;
  ant_value_t status = intl_resolve(js, nargs > 0 ? args[0] : Ant_Value_Undefined, &resolved);
  GC_ROOT_PIN(js, resolved.locale);
  GC_ROOT_PIN(js, resolved.requested);

  ant_value_t options = Ant_Value_Undefined, data_locale = Ant_Value_Undefined, numbering = Ant_Value_Undefined;
  int style = 0, numeric = 0;
  if (!is_err(status)) status = options = intl_coerce_options(js, nargs > 1 ? args[1] : Ant_Value_Undefined);
  if (!is_err(status)) status = intl_locale_matcher(js, options);
  if (!is_err(status)) status = intl_resolve_numbering(js, options, &resolved, &data_locale, &numbering);
  GC_ROOT_PIN(js, data_locale);
  GC_ROOT_PIN(js, numbering);
  if (!is_err(status)) status = intl_option_enum(js, options, "style", rtf_styles, 3, 0, &style);
  if (!is_err(status)) status = intl_option_enum(js, options, "numeric", rtf_numerics, 2, 0, &numeric);
  if (is_err(status)) {
    GC_ROOT_RESTORE(js, mark);
    return status;
  }

  ant_value_t state = intl_state(obj, BRAND_INTL_RELATIVETIMEFORMAT);
  js_set(js, state, "locale", resolved.locale);
  js_set(js, state, "data", data_locale);
  js_set(js, state, "nu", numbering);
  intl_state_set_int(js, state, "style", style);
  intl_state_set_int(js, state, "numeric", numeric);
  GC_ROOT_RESTORE(js, mark);
  return obj;
}

static int relativetime_unit(ant_t *js, ant_value_t unit) {
  size_t len = 0;
  const char *text = js_getstr(js, unit, &len);
  if (len > 1 && text[len - 1] == 's') len--;
  for (int i = 0; i < 8; i++)
    if (strlen(rtf_units[i]) == len && memcmp(rtf_units[i], text, len) == 0) return i;
  return -1;
}

static ant_value_t relativetime_run(ant_t *js, ant_value_t self, ant_args_t, bool parts, const char *method) {
  ant_value_t state = intl_state(self, BRAND_INTL_RELATIVETIMEFORMAT);
  if (!is_object_type(state)) return intl_incompatible(js, method);

  ant_value_t number = js_to_numeric(js, nargs > 0 ? args[0] : Ant_Value_Undefined);
  if (is_err(number)) return number;
  if (vtype(number) == kTypeBigInt)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Cannot convert a BigInt value to a number");

  ant_value_t unit_text = intl_to_string(js, nargs > 1 ? args[1] : Ant_Value_Undefined);
  if (is_err(unit_text)) return unit_text;

  int unit = relativetime_unit(js, unit_text);
  if (unit < 0) return js_mkerr_typed(js, JS_ERR_RANGE, "Invalid unit argument for format()");

  double value = Ant_Value_AsNumberUnchecked(number);
  if (!isfinite(value)) return js_mkerr_typed(js, JS_ERR_RANGE, "Invalid time value");

  char buf[64];
  size_t len = 2;
  if (value == 0 && signbit(value)) memcpy(buf, "-0", 3);
  else len = js_number_to_chars(number, buf, sizeof(buf));

  size_t locale_len = 0;
  const char *locale = js_getstr(js, js_get(js, state, "data"), &locale_len);
  ant_intl_out_t *out = ant_intl_relative_format(
    locale, locale_len, intl_default_number_bits(), (uint8_t)intl_state_int(js, state, "style"),
    intl_state_int(js, state, "numeric") == 1, (uint8_t)unit, buf, len
  );
  if (!out) return js_mkerr(js, "relative time formatting failed");
  return parts ? intl_out_parts(js, out, false, intl_str(js, rtf_units[unit])) : intl_out_take(js, out);
}

static ant_value_t relativetime_format(ant_params_t) {
  return relativetime_run(js, call_this, args, nargs, false, "Intl.RelativeTimeFormat.prototype.format");
}

static ant_value_t relativetime_format_to_parts(ant_params_t) {
  return relativetime_run(js, call_this, args, nargs, true, "Intl.RelativeTimeFormat.prototype.formatToParts");
}

static ant_value_t relativetime_resolved_options(ant_params_t) {
  ant_value_t state = intl_state(call_this, BRAND_INTL_RELATIVETIMEFORMAT);
  if (!is_object_type(state)) return intl_incompatible(js, "Intl.RelativeTimeFormat.prototype.resolvedOptions");

  ant_value_t obj = Ant_Object_Create(js);
  js_set(js, obj, "locale", js_get(js, state, "locale"));
  js_set(js, obj, "style", intl_str(js, rtf_styles[intl_state_int(js, state, "style")]));
  js_set(js, obj, "numeric", intl_str(js, rtf_numerics[intl_state_int(js, state, "numeric")]));
  js_set(js, obj, "numberingSystem", js_get(js, state, "nu"));
  return obj;
}

void intl_init_relativetime(ant_t *js, ant_value_t intl) {
  ant_value_t proto = js->builtins.intl_relativetimeformat_proto = Ant_Object_Create(js);
  defmethod(js, proto, "format", 6, Ant_Function_CreateWithArity(relativetime_format, 2));
  defmethod(js, proto, "formatToParts", 13, Ant_Function_CreateWithArity(relativetime_format_to_parts, 2));
  defmethod(js, proto, "resolvedOptions", 15, Ant_Function_Create(relativetime_resolved_options));
  ant_value_t ctor = Ant_Function_CreateIntrinsicConstructor(js, relativetime_constructor, proto, "RelativeTimeFormat", 0);
  intl_define_class(js, intl, "RelativeTimeFormat", ctor, proto, "Intl.RelativeTimeFormat", true);
}

#pragma clang attribute pop
#endif
