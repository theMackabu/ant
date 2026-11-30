#ifdef ANT_HAVE_INTL
#include "intl_internal.h"

_Pragma("clang attribute push(__attribute__((minsize)), apply_to = function)")

static const char *const co_usages[] = {
#define INTL_CO_USAGE(name) name,
#include "intl/collator.h"
};
static const char *const co_sensitivities[] = {
#define INTL_CO_SENSITIVITY(name) name,
#include "intl/collator.h"
};
static const char *const co_case_firsts[] = {
#define INTL_CASE_FIRST(name) name,
#include "intl/common.h"
};

static ant_value_t co_init(ant_t *js, ant_value_t obj, ant_value_t locales, ant_value_t options_arg) {
  intl_resolved_t resolved;
  ant_value_t list = intl_resolve(js, locales, &resolved);
  if (is_err(list)) return list;

  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, resolved.locale);
  GC_ROOT_PIN(js, resolved.requested);
  ant_value_t collation = Ant_Value_Undefined;
  GC_ROOT_PIN(js, collation);
  int usage = 0, numeric = INTL_OPTION_UNSET, case_first = INTL_OPTION_UNSET, sensitivity = 3, ignore = INTL_OPTION_UNSET;
  ant_value_t options = intl_coerce_options(js, options_arg);
  ant_value_t status = options;
  if (!is_err(status)) status = intl_option_enum(js, options, "usage", co_usages, 2, 0, &usage);
  if (!is_err(status)) status = intl_locale_matcher(js, options);
  if (!is_err(status)) status = intl_option_string(js, options, "collation", &collation);
  if (!is_err(status) && vtype(collation) == kTypeString) {
    size_t len = 0;
    const char *text = js_getstr(js, collation, &len);
    if (!intl_is_type_sequence(text, len)) status = js_mkerr_typed(js, JS_ERR_RANGE, "Invalid collation");
  }
  if (!is_err(status)) status = intl_option_bool(js, options, "numeric", &numeric);
  if (!is_err(status)) status = intl_option_enum(js, options, "caseFirst", co_case_firsts, 3, INTL_OPTION_UNSET, &case_first);
  if (!is_err(status)) status = intl_option_enum(js, options, "sensitivity", co_sensitivities, 4, 3, &sensitivity);
  if (!is_err(status)) status = intl_option_bool(js, options, "ignorePunctuation", &ignore);
  if (is_err(status)) {
    GC_ROOT_RESTORE(js, mark);
    return status;
  }

  ant_value_t reported = resolved.locale, data = resolved.locale;
  GC_ROOT_PIN(js, reported);
  GC_ROOT_PIN(js, data);

  ant_value_t kn = intl_locale_keyword(js, resolved.requested, ANT_INTL_LOCALE_NUMERIC);
  int ext_numeric = INTL_OPTION_UNSET;
  if (intl_str_is(js, kn, "true") || intl_str_is(js, kn, "")) ext_numeric = 1;
  else if (intl_str_is(js, kn, "false")) ext_numeric = 0;
  if (numeric == INTL_OPTION_UNSET || numeric == ext_numeric) {
    if (ext_numeric != INTL_OPTION_UNSET) {
      numeric = ext_numeric;
      reported = intl_locale_with_keyword(js, reported, ANT_INTL_LOCALE_NUMERIC, intl_str(js, numeric ? "true" : "false"));
    }
  }
  if (numeric == INTL_OPTION_UNSET) numeric = 0;

  ant_value_t kf = intl_locale_keyword(js, resolved.requested, ANT_INTL_LOCALE_CASE_FIRST);
  int ext_case = INTL_OPTION_UNSET;
  for (int i = 0; i < 3; i++) if (intl_str_is(js, kf, co_case_firsts[i])) ext_case = i;
  if (case_first == INTL_OPTION_UNSET || case_first == ext_case) {
    if (ext_case != INTL_OPTION_UNSET) {
      case_first = ext_case;
      reported = intl_locale_with_keyword(js, reported, ANT_INTL_LOCALE_CASE_FIRST, intl_str(js, co_case_firsts[case_first]));
    }
  }
  if (case_first == INTL_OPTION_UNSET) case_first = 2;

  ant_value_t co = intl_locale_keyword(js, resolved.requested, ANT_INTL_LOCALE_COLLATION);
  bool co_supported = intl_str_is(js, co, "emoji") || intl_str_is(js, co, "eor");
  bool option_supported = intl_str_is(js, collation, "emoji") || intl_str_is(js, collation, "eor");
  ant_value_t resolved_collation = Ant_Value_Undefined;
  if (co_supported) {
    resolved_collation = co;
    if (!option_supported || intl_str_is(js, collation, intl_str_is(js, co, "emoji") ? "emoji" : "eor"))
      reported = intl_locale_with_keyword(js, reported, ANT_INTL_LOCALE_COLLATION, co);
  }
  if (option_supported) resolved_collation = collation;
  if (vtype(resolved_collation) == kTypeString)
    data = intl_locale_with_keyword(js, data, ANT_INTL_LOCALE_COLLATION, resolved_collation);

  if (numeric) data = intl_locale_with_keyword(js, data, ANT_INTL_LOCALE_NUMERIC, intl_str(js, "true"));
  if (case_first != 2) data = intl_locale_with_keyword(js, data, ANT_INTL_LOCALE_CASE_FIRST, intl_str(js, co_case_firsts[case_first]));

  ant_value_t state = intl_state(obj, BRAND_INTL_COLLATOR);
  js_set(js, state, "locale", reported);
  js_set(js, state, "data", data);
  js_set(js, state, "collation", vtype(resolved_collation) == kTypeString ? resolved_collation : intl_str(js, "default"));
  intl_state_set_int(js, state, "usage", usage);
  intl_state_set_int(js, state, "sensitivity", sensitivity);
  intl_state_set_int(js, state, "ignore", ignore == 1);
  intl_state_set_int(js, state, "numeric", numeric);
  intl_state_set_int(js, state, "caseFirst", case_first);
  bool plain = sensitivity == 3 && ignore != 1 && !numeric && case_first == 2 && vtype(resolved_collation) != kTypeString;
  js_set_slot(state, SLOT_DATA, Ant_Value_FromBool(plain));
  GC_ROOT_RESTORE(js, mark);
  return obj;
}

static bool co_compare_ascii(const char *x, size_t x_len, const char *y, size_t y_len, int *result);

static ant_value_t co_compare(ant_t *js, ant_value_t state, ant_value_t left, ant_value_t right) {
  ant_value_t x = left, y = right;
  GC_ROOT_SAVE(mark, js);
  if (vtype(x) != kTypeString || vtype(y) != kTypeString) {
    x = intl_to_string(js, left);
    if (is_err(x)) return x;
    GC_ROOT_PIN(js, x);
    y = intl_to_string(js, right);
    GC_ROOT_PIN(js, y);
    if (is_err(y)) {
      GC_ROOT_RESTORE(js, mark);
      return y;
    }
  }

  size_t locale_len = 0, x_len = 0, y_len = 0;
  const char *x_text = js_getstr(js, x, &x_len);
  const char *y_text = js_getstr(js, y, &y_len);
  int result = 0;
  if (js_get_slot(state, SLOT_DATA) != Ant_Value_True || !co_compare_ascii(x_text, x_len, y_text, y_len, &result)) {
    const char *locale = js_getstr(js, js_get(js, state, "data"), &locale_len);
    uint32_t opts = (uint32_t)intl_state_int(js, state, "sensitivity") | (intl_state_int(js, state, "ignore") ? 4u : 0u);
    result = ant_intl_collator_compare(locale, locale_len, opts, x_text, x_len, y_text, y_len);
  }
  GC_ROOT_RESTORE(js, mark);
  return Ant_Value_FromNumber(result);
}

static ant_value_t collator_constructor(ant_params_t) {
  ant_value_t new_target = vtype(call_new_target) == kTypeUndefined ? call_func : call_new_target;
  ant_value_t obj = intl_new_object(js, js->builtins.intl_collator_proto, new_target, BRAND_INTL_COLLATOR);
  if (is_err(obj)) return obj;

  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, obj);
  ant_value_t result = co_init(js, obj, nargs > 0 ? args[0] : Ant_Value_Undefined, nargs > 1 ? args[1] : Ant_Value_Undefined);
  GC_ROOT_RESTORE(js, mark);
  return result;
}

static ant_value_t collator_bound_compare(ant_params_t) {
  ant_value_t state = js_func_data(call_func);
  if (!is_object_type(state)) return intl_incompatible(js, "compare");
  return co_compare(js, state, nargs > 0 ? args[0] : Ant_Value_Undefined, nargs > 1 ? args[1] : Ant_Value_Undefined);
}

static ant_value_t collator_get_compare(ant_params_t) {
  ant_value_t state = intl_state(call_this, BRAND_INTL_COLLATOR);
  if (!is_object_type(state)) return intl_incompatible(js, "get Intl.Collator.prototype.compare");

  ant_value_t bound = js_get(js, state, "bound");
  if (vtype(bound) != kTypeUndefined) return bound;

  bound = Ant_Function_CreateWithData(js, collator_bound_compare, "", 2, state);
  if (is_err(bound)) return bound;
  js_set(js, state, "bound", bound);
  return bound;
}

static ant_value_t collator_resolved_options(ant_params_t) {
  ant_value_t state = intl_state(call_this, BRAND_INTL_COLLATOR);
  if (!is_object_type(state)) return intl_incompatible(js, "Intl.Collator.prototype.resolvedOptions");

  ant_value_t obj = Ant_Object_Create(js);
  js_set(js, obj, "locale", js_get(js, state, "locale"));
  js_set(js, obj, "usage", intl_str(js, co_usages[intl_state_int(js, state, "usage")]));
  js_set(js, obj, "sensitivity", intl_str(js, co_sensitivities[intl_state_int(js, state, "sensitivity")]));
  js_set(js, obj, "ignorePunctuation", Ant_Value_FromBool(intl_state_int(js, state, "ignore")));
  js_set(js, obj, "collation", js_get(js, state, "collation"));
  js_set(js, obj, "numeric", Ant_Value_FromBool(intl_state_int(js, state, "numeric")));
  js_set(js, obj, "caseFirst", intl_str(js, co_case_firsts[intl_state_int(js, state, "caseFirst")]));
  return obj;
}

static const uint8_t *co_ascii_ranks(void) {
  static _Thread_local uint8_t ranks[128];
  static _Thread_local int state;
  if (state == 0) state = ant_intl_collator_ascii_ranks(ranks) ? 1 : -1;
  return state == 1 ? ranks : NULL;
}

static bool co_compare_ascii(const char *x, size_t x_len, const char *y, size_t y_len, int *result) {
  const uint8_t *ranks = co_ascii_ranks();
  if (!ranks) return false;

  size_t shared = x_len < y_len ? x_len : y_len;
  int primary = 0;
  unsigned seen = 0;
  for (size_t i = 0; i < shared; i++) {
    unsigned char a = (unsigned char)x[i], b = (unsigned char)y[i];
    seen |= a | b;
    uint8_t ra = ranks[a & 127], rb = ranks[b & 127];
    if (!ra || !rb) return false;
    if (!primary && ra != rb) primary = ra < rb ? -1 : 1;
  }
  for (size_t i = shared; i < x_len; i++) {
    seen |= (unsigned char)x[i];
    if (!ranks[x[i] & 127]) return false;
  }
  for (size_t i = shared; i < y_len; i++) {
    seen |= (unsigned char)y[i];
    if (!ranks[y[i] & 127]) return false;
  }
  if (seen & 0x80) return false;

  if (primary) *result = primary;
  else if (x_len != y_len) *result = x_len < y_len ? -1 : 1;
  else {
    *result = 0;
    for (size_t i = 0; i < shared; i++) {
      if (x[i] == y[i]) continue;
      *result = (unsigned char)x[i] > (unsigned char)y[i] ? -1 : 1;
      break;
    }
  }
  return true;
}

ant_value_t Ant_Intl_Compare(ant_t *js, ant_value_t left, ant_value_t right, ant_value_t locales, ant_value_t options) {
  if (vtype(locales) == kTypeUndefined && vtype(options) == kTypeUndefined) {
    size_t x_len = 0, y_len = 0;
    const char *x = js_getstr(js, left, &x_len);
    const char *y = js_getstr(js, right, &y_len);
    int result = 0;
    if (co_compare_ascii(x, x_len, y, y_len, &result)) return Ant_Value_FromNumber(result);
    return Ant_Value_FromNumber(ant_intl_collator_compare("en-US", 5, 3, x, x_len, y, y_len));
  }

  GC_ROOT_SAVE(mark, js);
  ant_value_t obj = intl_new_object(js, js->builtins.intl_collator_proto, Ant_Value_Undefined, BRAND_INTL_COLLATOR);
  GC_ROOT_PIN(js, obj);
  ant_value_t result = is_err(obj) ? obj : co_init(js, obj, locales, options);
  if (!is_err(result)) result = co_compare(js, intl_state(obj, BRAND_INTL_COLLATOR), left, right);
  GC_ROOT_RESTORE(js, mark);
  return result;
}

void intl_init_collator(ant_t *js, ant_value_t intl) {
  ant_value_t proto = js->builtins.intl_collator_proto = Ant_Object_Create(js);
  js_set_getter_desc(js, proto, "compare", 7, Ant_Function_CreateWithMeta(collator_get_compare, "get compare", 0, 0), JS_DESC_C);
  defmethod(js, proto, "resolvedOptions", 15, Ant_Function_Create(collator_resolved_options));
  ant_value_t ctor = Ant_Function_CreateIntrinsicConstructor(js, collator_constructor, proto, "Collator", 0);
  intl_define_class(js, intl, "Collator", ctor, proto, "Intl.Collator", true);
}

#pragma clang attribute pop
#endif
