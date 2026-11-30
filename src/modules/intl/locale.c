#ifdef ANT_HAVE_INTL
#include "intl_internal.h"

_Pragma("clang attribute push(__attribute__((minsize)), apply_to = function)")

static ant_value_t locale_tag(ant_t *js, ant_value_t self, const char *method) {
  ant_value_t state = intl_state(self, BRAND_INTL_LOCALE);
  if (!is_object_type(state)) return intl_incompatible(js, method);
  return js_get(js, state, "locale");
}

static ant_value_t locale_apply(ant_t *js, ant_value_t tag, ant_value_t options, const char *key, uint8_t field, bool subtag) {
  ant_value_t value;
  ant_value_t status = intl_option_string(js, options, key, &value);
  if (is_err(status)) return status;
  if (vtype(value) == kTypeUndefined) return tag;

  size_t len = 0, tag_len = 0;
  const char *text = js_getstr(js, value, &len);
  if (!subtag && !intl_is_type_sequence(text, len))
    return js_mkerr_typed(js, JS_ERR_RANGE, "Invalid value for Intl.Locale option %s", key);

  const char *tag_text = js_getstr(js, tag, &tag_len);
  ant_intl_out_t *out = ant_intl_locale_set(tag_text, tag_len, field, text, len, !subtag);
  if (!out) return js_mkerr_typed(js, JS_ERR_RANGE, "Invalid value for Intl.Locale option %s", key);
  return intl_out_take(js, out);
}

static ant_value_t locale_check_subtag(ant_t *js, ant_value_t value, uint8_t field, const char *key) {
  if (vtype(value) != kTypeString) return Ant_Value_Undefined;
  size_t len = 0;
  const char *text = js_getstr(js, value, &len);
  ant_intl_out_t *out = ant_intl_locale_set("und", 3, field, text, len, false);
  if (!out) return js_mkerr_typed(js, JS_ERR_RANGE, "Invalid value for Intl.Locale option %s", key);
  ant_intl_out_free(out);
  return Ant_Value_Undefined;
}

static ant_value_t locale_set_subtag(ant_t *js, ant_value_t tag, uint8_t field, ant_value_t value) {
  if (vtype(value) != kTypeString) return tag;
  size_t len = 0, tag_len = 0;
  const char *text = js_getstr(js, value, &len);
  const char *tag_text = js_getstr(js, tag, &tag_len);
  ant_intl_out_t *out = ant_intl_locale_set(tag_text, tag_len, field, text, len, false);
  return out ? intl_out_take(js, out) : js_mkerr_typed(js, JS_ERR_RANGE, "Incorrect locale information provided");
}

static ant_value_t locale_set_keyword(ant_t *js, ant_value_t tag, uint8_t field, const char *value) {
  size_t tag_len = 0;
  const char *tag_text = js_getstr(js, tag, &tag_len);
  ant_intl_out_t *out = ant_intl_locale_set(tag_text, tag_len, field, value, strlen(value), true);
  return out ? intl_out_take(js, out) : tag;
}

static ant_value_t locale_constructor(ant_params_t) {
  if (vtype(call_new_target) == kTypeUndefined)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Constructor Intl.Locale requires 'new'");

  ant_value_t obj = intl_new_object(js, js->builtins.intl_locale_proto, call_new_target, BRAND_INTL_LOCALE);
  if (is_err(obj)) return obj;

  ant_value_t input = nargs > 0 ? args[0] : Ant_Value_Undefined;
  if (vtype(input) != kTypeString && !is_object_type(input))
    return js_mkerr_typed(js, JS_ERR_TYPE, "First argument to Intl.Locale constructor can't be empty or missing");

  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, obj);
  ant_value_t other = intl_state(input, BRAND_INTL_LOCALE);
  ant_value_t tag = is_object_type(other) ? js_get(js, other, "locale") : intl_to_string(js, input);
  GC_ROOT_PIN(js, tag);

  ant_value_t options = Ant_Value_Undefined;
  if (!is_err(tag)) options = intl_coerce_options(js, nargs > 1 ? args[1] : Ant_Value_Undefined);
  if (!is_err(tag) && is_err(options)) tag = options;

  if (!is_err(tag)) {
    size_t len = 0;
    const char *text = js_getstr(js, tag, &len);
    ant_intl_out_t *valid = ant_intl_locale_canonicalize(text, len);
    if (!valid) tag = js_mkerr_typed(js, JS_ERR_RANGE, "Incorrect locale information provided");
    else ant_intl_out_free(valid);
  }

  ant_value_t language = Ant_Value_Undefined, script = Ant_Value_Undefined, region = Ant_Value_Undefined, variants = Ant_Value_Undefined;
  if (!is_err(tag)) {
    ant_value_t status = intl_option_string(js, options, "language", &language);
    GC_ROOT_PIN(js, language);
    if (!is_err(status)) status = locale_check_subtag(js, language, ANT_INTL_LOCALE_LANGUAGE, "language");
    if (!is_err(status)) status = intl_option_string(js, options, "script", &script);
    GC_ROOT_PIN(js, script);
    if (!is_err(status)) status = locale_check_subtag(js, script, ANT_INTL_LOCALE_SCRIPT, "script");
    if (!is_err(status)) status = intl_option_string(js, options, "region", &region);
    GC_ROOT_PIN(js, region);
    if (!is_err(status)) status = locale_check_subtag(js, region, ANT_INTL_LOCALE_REGION, "region");
    if (!is_err(status)) status = intl_option_string(js, options, "variants", &variants);
    GC_ROOT_PIN(js, variants);
    if (!is_err(status)) status = locale_check_subtag(js, variants, ANT_INTL_LOCALE_VARIANTS, "variants");
    if (is_err(status)) tag = status;
  }
  if (!is_err(tag)) tag = intl_canonicalize_tag(js, tag);
  if (!is_err(tag)) tag = locale_set_subtag(js, tag, ANT_INTL_LOCALE_LANGUAGE, language);
  if (!is_err(tag)) tag = locale_set_subtag(js, tag, ANT_INTL_LOCALE_SCRIPT, script);
  if (!is_err(tag)) tag = locale_set_subtag(js, tag, ANT_INTL_LOCALE_REGION, region);
  if (!is_err(tag)) tag = locale_set_subtag(js, tag, ANT_INTL_LOCALE_VARIANTS, variants);

  if (!is_err(tag)) tag = intl_canonicalize_tag(js, tag);
  if (!is_err(tag)) tag = locale_apply(js, tag, options, "calendar", ANT_INTL_LOCALE_CALENDAR, false);
  if (!is_err(tag)) tag = locale_apply(js, tag, options, "collation", ANT_INTL_LOCALE_COLLATION, false);

  if (!is_err(tag)) {
    ant_value_t first;
    ant_value_t status = intl_option_string(js, options, "firstDayOfWeek", &first);
    if (is_err(status)) tag = status;
    else if (vtype(first) == kTypeString) {
      static const char *const days[] = {
#define INTL_WEEKDAY_KEYWORD(name) name,
#include "intl/common.h"
      };
      size_t len = 0;
      const char *text = js_getstr(js, first, &len);
      if (len == 1 && text[0] >= '0' && text[0] <= '7') tag = locale_set_keyword(js, tag, ANT_INTL_LOCALE_FIRST_DAY_OF_WEEK, days[text[0] - '0']);
      else if (!intl_is_type_sequence(text, len)) tag = js_mkerr_typed(js, JS_ERR_RANGE, "Invalid value for Intl.Locale option firstDayOfWeek");
      else {
        size_t tag_len = 0;
        const char *tag_text = js_getstr(js, tag, &tag_len);
        ant_intl_out_t *out = ant_intl_locale_set(tag_text, tag_len, ANT_INTL_LOCALE_FIRST_DAY_OF_WEEK, text, len, true);
        tag = out ? intl_out_take(js, out) : js_mkerr_typed(js, JS_ERR_RANGE, "Invalid value for Intl.Locale option firstDayOfWeek");
      }
    }
  }

  static const char *const hour_cycles[] = {
#define INTL_HOUR_CYCLE(name) name,
#include "intl/common.h"
  };
  static const char *const case_firsts[] = {
#define INTL_CASE_FIRST(name) name,
#include "intl/common.h"
  };
  int choice = INTL_OPTION_UNSET;
  if (!is_err(tag)) {
    ant_value_t status = intl_option_enum(js, options, "hourCycle", hour_cycles, 4, INTL_OPTION_UNSET, &choice);
    if (is_err(status)) tag = status;
    else if (choice != INTL_OPTION_UNSET) tag = locale_set_keyword(js, tag, ANT_INTL_LOCALE_HOUR_CYCLE, hour_cycles[choice]);
  }
  if (!is_err(tag)) {
    ant_value_t status = intl_option_enum(js, options, "caseFirst", case_firsts, 3, INTL_OPTION_UNSET, &choice);
    if (is_err(status)) tag = status;
    else if (choice != INTL_OPTION_UNSET) tag = locale_set_keyword(js, tag, ANT_INTL_LOCALE_CASE_FIRST, case_firsts[choice]);
  }
  if (!is_err(tag)) {
    ant_value_t status = intl_option_bool(js, options, "numeric", &choice);
    if (is_err(status)) tag = status;
    else if (choice != INTL_OPTION_UNSET) tag = locale_set_keyword(js, tag, ANT_INTL_LOCALE_NUMERIC, choice ? "true" : "false");
  }
  if (!is_err(tag)) tag = locale_apply(js, tag, options, "numberingSystem", ANT_INTL_LOCALE_NUMBERING_SYSTEM, false);

  if (is_err(tag)) {
    GC_ROOT_RESTORE(js, mark);
    return tag;
  }

  js_set(js, intl_state(obj, BRAND_INTL_LOCALE), "locale", tag);
  GC_ROOT_RESTORE(js, mark);
  return obj;
}

static ant_value_t locale_field(ant_t *js, ant_value_t self, uint8_t field, const char *method) {
  ant_value_t tag = locale_tag(js, self, method);
  if (is_err(tag)) return tag;
  return intl_locale_keyword(js, tag, field);
}

#define LOCALE_GETTER(name, field, label) \
  static ant_value_t locale_get_##name(ant_params_t) { return locale_field(js, call_this, field, "get Intl.Locale.prototype." label); }

LOCALE_GETTER(base_name, ANT_INTL_LOCALE_BASE_NAME, "baseName")
LOCALE_GETTER(calendar, ANT_INTL_LOCALE_CALENDAR, "calendar")
LOCALE_GETTER(case_first, ANT_INTL_LOCALE_CASE_FIRST, "caseFirst")
LOCALE_GETTER(collation, ANT_INTL_LOCALE_COLLATION, "collation")
LOCALE_GETTER(first_day_of_week, ANT_INTL_LOCALE_FIRST_DAY_OF_WEEK, "firstDayOfWeek")
LOCALE_GETTER(hour_cycle, ANT_INTL_LOCALE_HOUR_CYCLE, "hourCycle")
LOCALE_GETTER(language, ANT_INTL_LOCALE_LANGUAGE, "language")
LOCALE_GETTER(numbering_system, ANT_INTL_LOCALE_NUMBERING_SYSTEM, "numberingSystem")
LOCALE_GETTER(region, ANT_INTL_LOCALE_REGION, "region")
LOCALE_GETTER(script, ANT_INTL_LOCALE_SCRIPT, "script")
LOCALE_GETTER(variants, ANT_INTL_LOCALE_VARIANTS, "variants")

static ant_value_t locale_get_numeric(ant_params_t) {
  ant_value_t value = locale_field(js, call_this, ANT_INTL_LOCALE_NUMERIC, "get Intl.Locale.prototype.numeric");
  if (is_err(value)) return value;
  if (vtype(value) != kTypeString) return Ant_Value_False;
  return Ant_Value_FromBool(intl_str_is(js, value, "true") || intl_str_is(js, value, ""));
}

static ant_value_t locale_to_string(ant_params_t) {
  return locale_tag(js, call_this, "Intl.Locale.prototype.toString");
}

static ant_value_t locale_expand(ant_t *js, ant_value_t self, bool minimize, const char *method) {
  ant_value_t tag = locale_tag(js, self, method);
  if (is_err(tag)) return tag;

  size_t len = 0;
  const char *text = js_getstr(js, tag, &len);
  ant_value_t expanded = intl_out_take(js, ant_intl_locale_maximize(text, len, minimize));
  if (vtype(expanded) != kTypeString) expanded = tag;

  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, expanded);
  ant_value_t obj = intl_new_object(js, js->builtins.intl_locale_proto, Ant_Value_Undefined, BRAND_INTL_LOCALE);
  if (!is_err(obj)) js_set(js, intl_state(obj, BRAND_INTL_LOCALE), "locale", expanded);
  GC_ROOT_RESTORE(js, mark);
  return obj;
}

static ant_value_t locale_maximize(ant_params_t) {
  return locale_expand(js, call_this, false, "Intl.Locale.prototype.maximize");
}

static ant_value_t locale_minimize(ant_params_t) {
  return locale_expand(js, call_this, true, "Intl.Locale.prototype.minimize");
}

static ant_value_t locale_list(ant_t *js, ant_value_t self, uint8_t field, const char *fallback, const char *method) {
  ant_value_t value = locale_field(js, self, field, method);
  if (is_err(value)) return value;

  GC_ROOT_SAVE(mark, js);
  ant_value_t list = Ant_Array_Create(js);
  GC_ROOT_PIN(js, list);
  if (vtype(value) == kTypeString) js_arr_push(js, list, value);
  else for (const char *item = fallback; *item; item += strlen(item) + 1) js_arr_push(js, list, intl_str(js, item));
  GC_ROOT_RESTORE(js, mark);
  return list;
}

static ant_value_t locale_get_calendars(ant_params_t) {
  return locale_list(js, call_this, ANT_INTL_LOCALE_CALENDAR, "gregory\0", "Intl.Locale.prototype.getCalendars");
}

static ant_value_t locale_get_collations(ant_params_t) {
  return locale_list(js, call_this, ANT_INTL_LOCALE_COLLATION, "emoji\0eor\0", "Intl.Locale.prototype.getCollations");
}

static ant_value_t locale_get_numbering_systems(ant_params_t) {
  return locale_list(js, call_this, ANT_INTL_LOCALE_NUMBERING_SYSTEM, "latn\0", "Intl.Locale.prototype.getNumberingSystems");
}

static ant_value_t locale_get_hour_cycles(ant_params_t) {
  ant_value_t region = locale_field(js, call_this, ANT_INTL_LOCALE_EFFECTIVE_REGION, "Intl.Locale.prototype.getHourCycles");
  if (is_err(region)) return region;

  static const char twelve[] = "US CA AU NZ IN PH PK BD MY SG HK ";
  const char *fallback = "h12\0";
  if (vtype(region) == kTypeString) {
    size_t len = 0;
    const char *text = js_getstr(js, region, &len);
    char key[4] = { text[0], len > 1 ? text[1] : ' ', ' ', 0 };
    if (len != 2 || !strstr(twelve, key)) fallback = "h23\0";
  }
  return locale_list(js, call_this, ANT_INTL_LOCALE_HOUR_CYCLE, fallback, "Intl.Locale.prototype.getHourCycles");
}

static ant_value_t locale_get_time_zones(ant_params_t) {
  ant_value_t region = locale_field(js, call_this, ANT_INTL_LOCALE_REGION, "Intl.Locale.prototype.getTimeZones");
  if (is_err(region) || vtype(region) != kTypeString) return region;

  size_t len = 0;
  const char *text = js_getstr(js, region, &len);
  GC_ROOT_SAVE(mark, js);
  ant_value_t zones = Ant_Array_Create(js);
  GC_ROOT_PIN(js, zones);
  intl_push_lines(js, zones, ant_intl_region_time_zones(text, len));
  GC_ROOT_RESTORE(js, mark);
  return zones;
}

static ant_value_t locale_get_text_info(ant_params_t) {
  ant_value_t tag = locale_tag(js, call_this, "Intl.Locale.prototype.getTextInfo");
  if (is_err(tag)) return tag;

  size_t len = 0;
  const char *text = js_getstr(js, tag, &len);
  uint8_t direction = ant_intl_locale_direction(text, len);
  ant_value_t info = Ant_Object_Create(js);
  js_set(js, info, "direction", direction == 2 ? Ant_Value_Undefined : intl_str(js, direction ? "rtl" : "ltr"));
  return info;
}

static ant_value_t locale_get_week_info(ant_params_t) {
  ant_value_t tag = locale_tag(js, call_this, "Intl.Locale.prototype.getWeekInfo");
  if (is_err(tag)) return tag;

  size_t len = 0;
  const char *text = js_getstr(js, tag, &len);
  uint8_t weekend_mask = 0;
  uint8_t first = ant_intl_locale_week(text, len, &weekend_mask);

  GC_ROOT_SAVE(mark, js);
  ant_value_t info = Ant_Object_Create(js);
  GC_ROOT_PIN(js, info);
  ant_value_t weekend = Ant_Array_Create(js);
  GC_ROOT_PIN(js, weekend);
  for (int day = 1; day <= 7; day++)
    if (weekend_mask & (1 << (day - 1))) js_arr_push(js, weekend, Ant_Value_FromNumber(day));
  js_set(js, info, "firstDay", Ant_Value_FromNumber(first));
  js_set(js, info, "weekend", weekend);
  GC_ROOT_RESTORE(js, mark);
  return info;
}

#define LOCALE_ACCESSOR(key, name) \
  js_set_getter_desc(js, proto, key, sizeof(key) - 1, Ant_Function_CreateWithMeta(locale_get_##name, "get " key, 0, 0), JS_DESC_C)

void intl_init_locale(ant_t *js, ant_value_t intl) {
  ant_value_t proto = js->builtins.intl_locale_proto = Ant_Object_Create(js);
  LOCALE_ACCESSOR("baseName", base_name);
  LOCALE_ACCESSOR("calendar", calendar);
  LOCALE_ACCESSOR("caseFirst", case_first);
  LOCALE_ACCESSOR("collation", collation);
  LOCALE_ACCESSOR("firstDayOfWeek", first_day_of_week);
  LOCALE_ACCESSOR("hourCycle", hour_cycle);
  LOCALE_ACCESSOR("language", language);
  LOCALE_ACCESSOR("numberingSystem", numbering_system);
  LOCALE_ACCESSOR("numeric", numeric);
  LOCALE_ACCESSOR("region", region);
  LOCALE_ACCESSOR("script", script);
  LOCALE_ACCESSOR("variants", variants);

  defmethod(js, proto, "maximize", 8, Ant_Function_Create(locale_maximize));
  defmethod(js, proto, "minimize", 8, Ant_Function_Create(locale_minimize));
  defmethod(js, proto, "toString", 8, Ant_Function_Create(locale_to_string));
  defmethod(js, proto, "getCalendars", 12, Ant_Function_Create(locale_get_calendars));
  defmethod(js, proto, "getCollations", 13, Ant_Function_Create(locale_get_collations));
  defmethod(js, proto, "getHourCycles", 13, Ant_Function_Create(locale_get_hour_cycles));
  defmethod(js, proto, "getNumberingSystems", 19, Ant_Function_Create(locale_get_numbering_systems));
  defmethod(js, proto, "getTimeZones", 12, Ant_Function_Create(locale_get_time_zones));
  defmethod(js, proto, "getTextInfo", 11, Ant_Function_Create(locale_get_text_info));
  defmethod(js, proto, "getWeekInfo", 11, Ant_Function_Create(locale_get_week_info));

  ant_value_t ctor = Ant_Function_CreateIntrinsicConstructor(js, locale_constructor, proto, "Locale", 1);
  intl_define_class(js, intl, "Locale", ctor, proto, "Intl.Locale", false);
}

#pragma clang attribute pop
#endif
