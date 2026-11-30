#ifdef ANT_HAVE_INTL
#include "intl_internal.h"

#include <math.h>

#ifdef ANT_HAVE_TEMPORAL
#include "../temporal/temporal_internal.h"
#endif

_Pragma("clang attribute push(__attribute__((minsize)), apply_to = function)")

enum {
#define INTL_DU_UNIT_STYLE(id, name) DU_##id,
#include "intl/duration.h"
  DU_FRACTIONAL,
};
enum {
#define INTL_DU_BASE_STYLE(id, name) DU_BASE_##id,
#include "intl/duration.h"
};

static const char *const du_base_styles[] = {
#define INTL_DU_BASE_STYLE(id, name) name,
#include "intl/duration.h"
};
static const char *const du_unit_styles[] = {
#define INTL_DU_UNIT_STYLE(id, name) name,
#include "intl/duration.h"
};
static const char *const du_displays[] = {
#define INTL_DU_DISPLAY(name) name,
#include "intl/duration.h"
};
enum {
#define INTL_DU_UNIT(id, plural, display, singular) DU_UNIT_##id,
#include "intl/duration.h"
};

static const char *const du_units[] = {
#define INTL_DU_UNIT(id, plural, display, singular) plural,
#include "intl/duration.h"
};
static const char *const du_display_keys[] = {
#define INTL_DU_UNIT(id, plural, display, singular) display,
#include "intl/duration.h"
};
static const char *const du_singular[] = {
#define INTL_DU_UNIT(id, plural, display, singular) singular,
#include "intl/duration.h"
};
static const int du_read_order[] = {
#define INTL_DU_READ_ORDER(id) DU_UNIT_##id,
#include "intl/duration.h"
};

static ant_value_t du_unit_options(ant_t *js, ant_value_t options, int unit, int base, int previous, int *style_out, int *display_out) {
  int style_count = unit < 4 ? 3 : unit < 7 ? 5 : 4;
  int style = INTL_OPTION_UNSET;
  ant_value_t status = intl_option_enum(js, options, du_units[unit], du_unit_styles, style_count, INTL_OPTION_UNSET, &style);
  if (is_err(status)) return status;

  bool previous_numeric = previous == DU_NUMERIC || previous == DU_TWO_DIGIT || previous == DU_FRACTIONAL;
  int display_default = 1;
  if (style == INTL_OPTION_UNSET) {
    if (base == DU_BASE_DIGITAL) {
      style = unit < 4 ? DU_SHORT : DU_NUMERIC;
      if (unit != 4 && unit != 5 && unit != 6) display_default = 0;
    } else if (previous_numeric) {
      style = DU_NUMERIC;
      if (unit != 5 && unit != 6) display_default = 0;
    } else {
      style = base;
      display_default = 0;
    }
  }
  if (style == DU_NUMERIC && unit >= 7) {
    style = DU_FRACTIONAL;
    display_default = 0;
  }

  int display = display_default;
  status = intl_option_enum(js, options, du_display_keys[unit], du_displays, 2, display_default, &display);
  if (is_err(status)) return status;

  if (display == 1 && style == DU_FRACTIONAL)
    return js_mkerr_typed(js, JS_ERR_RANGE, "%s cannot always be displayed with numeric style", du_units[unit]);
  if (previous == DU_FRACTIONAL && style != DU_FRACTIONAL)
    return js_mkerr_typed(js, JS_ERR_RANGE, "%s must use numeric style after a numeric unit", du_units[unit]);
  if ((previous == DU_NUMERIC || previous == DU_TWO_DIGIT) && style != DU_FRACTIONAL && style != DU_NUMERIC && style != DU_TWO_DIGIT)
    return js_mkerr_typed(js, JS_ERR_RANGE, "%s must use numeric style after a numeric unit", du_units[unit]);

  if ((unit == 5 || unit == 6) && (previous == DU_NUMERIC || previous == DU_TWO_DIGIT)) style = DU_TWO_DIGIT;
  *style_out = style;
  *display_out = display;
  return Ant_Value_Undefined;
}

static ant_value_t durationformat_constructor(ant_params_t) {
  if (vtype(call_new_target) == kTypeUndefined)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Constructor Intl.DurationFormat requires 'new'");

  ant_value_t obj = intl_new_object(js, js->builtins.intl_durationformat_proto, call_new_target, BRAND_INTL_DURATIONFORMAT);
  if (is_err(obj)) return obj;

  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, obj);
  intl_resolved_t resolved;
  ant_value_t status = intl_resolve(js, nargs > 0 ? args[0] : Ant_Value_Undefined, &resolved);
  GC_ROOT_PIN(js, resolved.locale);
  GC_ROOT_PIN(js, resolved.requested);

  ant_value_t options = Ant_Value_Undefined, data_locale = Ant_Value_Undefined, numbering = Ant_Value_Undefined;
  int base = DU_SHORT, fraction = INTL_OPTION_UNSET;
  int styles[10] = {0}, displays[10] = {0};
  if (!is_err(status)) status = options = intl_get_options_object(js, nargs > 1 ? args[1] : Ant_Value_Undefined);
  if (!is_err(status)) status = intl_locale_matcher(js, options);
  if (!is_err(status)) status = intl_resolve_numbering(js, options, &resolved, &data_locale, &numbering);
  GC_ROOT_PIN(js, data_locale);
  GC_ROOT_PIN(js, numbering);
  if (!is_err(status)) status = intl_option_enum(js, options, "style", du_base_styles, 4, DU_SHORT, &base);

  int previous = INTL_OPTION_UNSET;
  for (int unit = 0; unit < 10 && !is_err(status); unit++) {
    status = du_unit_options(js, options, unit, base, previous, &styles[unit], &displays[unit]);
    previous = styles[unit];
  }
  if (!is_err(status)) status = intl_option_number(js, options, "fractionalDigits", 0, 9, INTL_OPTION_UNSET, &fraction);
  if (is_err(status)) {
    GC_ROOT_RESTORE(js, mark);
    return status;
  }

  ant_value_t state = intl_state(obj, BRAND_INTL_DURATIONFORMAT);
  js_set(js, state, "locale", resolved.locale);
  js_set(js, state, "data", data_locale);
  js_set(js, state, "nu", numbering);
  intl_state_set_int(js, state, "style", base);
  intl_state_set_int(js, state, "fraction", fraction);
  for (int unit = 0; unit < 10; unit++) {
    intl_state_set_int(js, state, du_units[unit], styles[unit]);
    intl_state_set_int(js, state, du_display_keys[unit], displays[unit]);
  }
  GC_ROOT_RESTORE(js, mark);
  return obj;
}

#ifdef ANT_HAVE_TEMPORAL
static void du_from_temporal(const Duration *duration, double values[10]) {
  values[0] = (double)temporal_rs_Duration_years(duration);
  values[1] = (double)temporal_rs_Duration_months(duration);
  values[2] = (double)temporal_rs_Duration_weeks(duration);
  values[3] = (double)temporal_rs_Duration_days(duration);
  values[4] = (double)temporal_rs_Duration_hours(duration);
  values[5] = (double)temporal_rs_Duration_minutes(duration);
  values[6] = (double)temporal_rs_Duration_seconds(duration);
  values[7] = (double)temporal_rs_Duration_milliseconds(duration);
  values[8] = temporal_rs_Duration_microseconds(duration);
  values[9] = temporal_rs_Duration_nanoseconds(duration);
}
#endif

static ant_value_t du_record(ant_t *js, ant_value_t input, double values[10]) {
#ifdef ANT_HAVE_TEMPORAL
  if (vtype(input) == kTypeString) {
    size_t len = 0;
    const char *text = js_getstr(js, input, &len);
    temporal_rs_Duration_from_utf8_result parsed = temporal_rs_Duration_from_utf8((DiplomatStringView){ text, len });
    if (!parsed.is_ok) return js_mkerr_typed(js, JS_ERR_RANGE, "Invalid duration");
    du_from_temporal(parsed.ok, values);
    temporal_rs_Duration_destroy(parsed.ok);
    return Ant_Value_Undefined;
  }
  if (is_object_type(input)) {
    Duration *duration = js_get_native(input, TEMPORAL_DURATION_TAG);
    if (duration) {
      du_from_temporal(duration, values);
      return Ant_Value_Undefined;
    }
  }
#endif
  if (!is_object_type(input)) {
    if (vtype(input) == kTypeString) return js_mkerr_typed(js, JS_ERR_RANGE, "Invalid duration");
    return js_mkerr_typed(js, JS_ERR_TYPE, "Duration must be an object");
  }

  bool any = false;
  for (int i = 0; i < 10; i++) {
    int unit = du_read_order[i];
    values[unit] = 0;
    ant_value_t value = js_get(js, input, du_units[unit]);
    if (is_err(value)) return value;
    if (vtype(value) == kTypeUndefined) continue;

    ant_value_t number = js_to_numeric(js, value);
    if (is_err(number)) return number;
    if (vtype(number) == kTypeBigInt) return js_mkerr_typed(js, JS_ERR_TYPE, "Cannot convert a BigInt value to a number");
    double d = Ant_Value_AsNumberUnchecked(number);
    if (!isfinite(d) || d != trunc(d)) return js_mkerr_typed(js, JS_ERR_RANGE, "Duration fields must be integers");
    values[unit] = d + 0.0;
    any = true;
  }
  if (!any) return js_mkerr_typed(js, JS_ERR_TYPE, "Duration must have at least one field");

  int sign = 0;
  for (int unit = 0; unit < 10; unit++) {
    if (values[unit] == 0) continue;
    int unit_sign = values[unit] < 0 ? -1 : 1;
    if (sign && sign != unit_sign) return js_mkerr_typed(js, JS_ERR_RANGE, "Duration fields must share a sign");
    sign = unit_sign;
  }
  for (int unit = 0; unit < 3; unit++)
    if (fabs(values[unit]) >= 4294967296.0) return js_mkerr_typed(js, JS_ERR_RANGE, "Duration field is out of range");

  static const double per_unit[] = {
#define INTL_DU_TIME_UNIT_NANOSECONDS(nanoseconds) nanoseconds,
#include "intl/duration.h"
  };
  __int128 total = 0;
  for (int unit = 3; unit < 10; unit++) {
    if (fabs(values[unit]) > 1e30) return js_mkerr_typed(js, JS_ERR_RANGE, "Duration field is out of range");
    total += (__int128)values[unit] * (__int128)per_unit[unit - 3];
  }
  if (total < 0) total = -total;
  if (total >= (__int128)9007199254740992 * 1000000000) return js_mkerr_typed(js, JS_ERR_RANGE, "Duration is out of range");
  return Ant_Value_Undefined;
}

static ant_value_t du_format(ant_t *js, ant_value_t self, ant_value_t input, bool parts, const char *method) {
  ant_value_t state = intl_state(self, BRAND_INTL_DURATIONFORMAT);
  if (!is_object_type(state)) return intl_incompatible(js, method);

  double values[10];
  ant_value_t status = du_record(js, input, values);
  if (is_err(status)) return status;

  uint8_t styles[10], always[10];
  for (int unit = 0; unit < 10; unit++) {
    styles[unit] = (uint8_t)intl_state_int(js, state, du_units[unit]);
    always[unit] = (uint8_t)intl_state_int(js, state, du_display_keys[unit]);
  }

  size_t locale_len = 0;
  const char *locale = js_getstr(js, js_get(js, state, "data"), &locale_len);
  ant_intl_out_t *out = ant_intl_duration_format(
    locale, locale_len, (uint8_t)intl_state_int(js, state, "style"), styles, always,
    (int8_t)intl_state_int(js, state, "fraction"), values
  );
  if (!out) return js_mkerr(js, "duration formatting failed");
  if (!parts) return intl_out_take(js, out);

  size_t text_len = 0;
  const char *text = ant_intl_out_text(out, &text_len);
  GC_ROOT_SAVE(mark, js);
  ant_value_t result = Ant_Array_Create(js);
  GC_ROOT_PIN(js, result);
  size_t count = ant_intl_out_part_count(out);
  for (size_t i = 0; i < count; i++) {
    uint32_t start, end;
    uint8_t unit;
    uint8_t kind = ant_intl_out_part(out, i, &start, &end, &unit);
    ant_value_t part = intl_make_part(js, intl_part_name(kind), js_mkstr(js, text + start, end - start));
    js_arr_push(js, result, part);
    if (unit >= 1 && unit <= 10) js_set(js, part, "unit", intl_str(js, du_singular[unit - 1]));
  }
  ant_intl_out_free(out);
  GC_ROOT_RESTORE(js, mark);
  return result;
}

static ant_value_t durationformat_format(ant_params_t) {
  return du_format(js, call_this, nargs > 0 ? args[0] : Ant_Value_Undefined, false, "Intl.DurationFormat.prototype.format");
}

static ant_value_t durationformat_format_to_parts(ant_params_t) {
  return du_format(js, call_this, nargs > 0 ? args[0] : Ant_Value_Undefined, true, "Intl.DurationFormat.prototype.formatToParts");
}

static ant_value_t durationformat_resolved_options(ant_params_t) {
  ant_value_t state = intl_state(call_this, BRAND_INTL_DURATIONFORMAT);
  if (!is_object_type(state)) return intl_incompatible(js, "Intl.DurationFormat.prototype.resolvedOptions");

  GC_ROOT_SAVE(mark, js);
  ant_value_t obj = Ant_Object_Create(js);
  GC_ROOT_PIN(js, obj);
  js_set(js, obj, "locale", js_get(js, state, "locale"));
  js_set(js, obj, "numberingSystem", js_get(js, state, "nu"));
  js_set(js, obj, "style", intl_str(js, du_base_styles[intl_state_int(js, state, "style")]));
  for (int unit = 0; unit < 10; unit++) {
    int style = intl_state_int(js, state, du_units[unit]);
    if (style == DU_FRACTIONAL) style = DU_NUMERIC;
    js_set(js, obj, du_units[unit], intl_str(js, du_unit_styles[style]));
    js_set(js, obj, du_display_keys[unit], intl_str(js, du_displays[intl_state_int(js, state, du_display_keys[unit])]));
  }
  int fraction = intl_state_int(js, state, "fraction");
  if (fraction != INTL_OPTION_UNSET) js_set(js, obj, "fractionalDigits", Ant_Value_FromNumber(fraction));
  GC_ROOT_RESTORE(js, mark);
  return obj;
}

ant_value_t Ant_Intl_DurationToLocaleString(ant_t *js, ant_value_t value, ant_value_t locales, ant_value_t options) {
  ant_value_t ctor = js_get(js, js->builtins.intl_durationformat_proto, "constructor");
  ant_value_t ctor_args[2] = { locales, options };
  GC_ROOT_SAVE(mark, js);
  ant_value_t formatter = durationformat_constructor(js, ctor_args, 2, ctor, Ant_Value_Undefined, ctor);
  GC_ROOT_PIN(js, formatter);
  ant_value_t result = is_err(formatter) ? formatter : du_format(js, formatter, value, false, "Temporal.Duration.prototype.toLocaleString");
  GC_ROOT_RESTORE(js, mark);
  return result;
}

void intl_init_duration(ant_t *js, ant_value_t intl) {
  ant_value_t proto = js->builtins.intl_durationformat_proto = Ant_Object_Create(js);
  defmethod(js, proto, "format", 6, Ant_Function_CreateWithArity(durationformat_format, 1));
  defmethod(js, proto, "formatToParts", 13, Ant_Function_CreateWithArity(durationformat_format_to_parts, 1));
  defmethod(js, proto, "resolvedOptions", 15, Ant_Function_Create(durationformat_resolved_options));
  ant_value_t ctor = Ant_Function_CreateIntrinsicConstructor(js, durationformat_constructor, proto, "DurationFormat", 0);
  intl_define_class(js, intl, "DurationFormat", ctor, proto, "Intl.DurationFormat", true);
}

#pragma clang attribute pop
#endif
