#ifdef ANT_HAVE_INTL
#include "intl_internal.h"

#include "modules/symbol.h"
#include "operators.h"

_Pragma("clang attribute push(__attribute__((minsize)), apply_to = function)")

static const char *const intl_part_names[ANT_INTL_PART_COUNT] = {
#define INTL_PART(id, name) [ANT_INTL_PART_##id] = name,
#include "intl/parts.h"
};

const char *intl_part_name(uint8_t kind) {
  return kind < ANT_INTL_PART_COUNT ? intl_part_names[kind] : "literal";
}

ant_value_t intl_str(ant_t *js, const char *text) {
  return js_mkstr(js, text, strlen(text));
}

ant_value_t intl_to_string(ant_t *js, ant_value_t value) {
  if (vtype(value) == kTypeSymbol)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Cannot convert a Symbol value to a string");
  return js_tostring_val(js, value);
}

bool intl_str_is(ant_t *js, ant_value_t value, const char *text) {
  if (vtype(value) != kTypeString) return false;
  size_t len = 0;
  const char *ptr = js_getstr(js, value, &len);
  return len == strlen(text) && memcmp(ptr, text, len) == 0;
}

ant_value_t intl_out_take(ant_t *js, ant_intl_out_t *out) {
  if (!out) return Ant_Value_Undefined;
  size_t len = 0;
  const char *text = ant_intl_out_text(out, &len);
  ant_value_t result = js_mkstr(js, text, len);
  ant_intl_out_free(out);
  return result;
}

ant_value_t intl_make_part(ant_t *js, const char *type, ant_value_t value) {
  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, value);
  ant_value_t part = Ant_Object_Create(js);
  GC_ROOT_PIN(js, part);
  js_set(js, part, "type", intl_str(js, type));
  js_set(js, part, "value", value);
  GC_ROOT_RESTORE(js, mark);
  return part;
}

ant_value_t intl_canonicalize_tag(ant_t *js, ant_value_t tag) {
  size_t len = 0;
  const char *text = js_getstr(js, tag, &len);
  ant_intl_out_t *out = ant_intl_locale_canonicalize(text, len);
  if (!out) return js_mkerr_typed(js, JS_ERR_RANGE, "Invalid language tag: %.*s", (int)len, text);
  return intl_out_take(js, out);
}

static bool intl_list_has(ant_t *js, ant_value_t list, ant_value_t tag) {
  size_t tag_len = 0;
  const char *tag_str = js_getstr(js, tag, &tag_len);
  ant_offset_t count = js_arr_len(js, list);

  for (ant_offset_t i = 0; i < count; i++) {
    size_t len = 0;
    const char *item = js_getstr(js, js_arr_get(js, list, i), &len);
    if (len == tag_len && memcmp(item, tag_str, len) == 0) return true;
  }

  return false;
}

static ant_value_t intl_locale_entry(ant_t *js, ant_value_t entry) {
  if (vtype(entry) != kTypeString && !is_object_type(entry))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Language ID should be string or object.");

  ant_value_t state = intl_state(entry, BRAND_INTL_LOCALE);
  if (is_object_type(state)) return js_get(js, state, "locale");

  ant_value_t tag = intl_to_string(js, entry);
  if (is_err(tag)) return tag;
  return intl_canonicalize_tag(js, tag);
}

static ant_value_t intl_locale_list_fill(ant_t *js, ant_value_t out, ant_value_t locales) {
  ant_value_t state = intl_state(locales, BRAND_INTL_LOCALE);
  if (vtype(locales) == kTypeString || is_object_type(state)) {
    ant_value_t tag = intl_locale_entry(js, locales);
    if (is_err(tag)) return tag;
    js_arr_push(js, out, tag);
    return out;
  }
  if (!is_object_type(locales)) locales = js_normalize_sloppy_this(js, locales);
  if (!is_object_type(locales)) return out;

  ant_value_t len_val = js_get(js, locales, "length");
  if (is_err(len_val)) return len_val;

  ant_value_t len_num = vtype(len_val) == kTypeUndefined ? Ant_Value_FromNumber(0) : js_to_numeric(js, len_val);
  if (is_err(len_num)) return len_num;
  if (vtype(len_num) == kTypeBigInt)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Cannot convert a BigInt value to a number");

  double len = Ant_Value_AsNumberUnchecked(len_num);
  len = len != len || len <= 0 ? 0 : len > 9007199254740991.0 ? 9007199254740991.0 : (double)(uint64_t)len;
  for (double k = 0; k < len; k++) {
    ant_value_t present = do_in(js, Ant_Value_FromNumber(k), locales);
    if (is_err(present)) return present;
    if (present != Ant_Value_True) continue;

    char idx[32];
    snprintf(idx, sizeof(idx), "%.0f", k);
    ant_value_t entry = js_get(js, locales, idx);
    if (is_err(entry)) return entry;

    ant_value_t tag = intl_locale_entry(js, entry);
    if (is_err(tag)) return tag;
    if (!intl_list_has(js, out, tag)) js_arr_push(js, out, tag);
  }

  return out;
}

ant_value_t intl_canonical_locale_list(ant_t *js, ant_value_t locales) {
  if (vtype(locales) == kTypeNull)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Cannot convert undefined or null to object");

  ant_value_t out = Ant_Array_Create(js);
  if (is_err(out) || vtype(locales) == kTypeUndefined) return out;

  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, out);
  ant_value_t result = intl_locale_list_fill(js, out, locales);
  GC_ROOT_RESTORE(js, mark);

  return is_err(result) ? result : out;
}

static bool intl_is_region(const char *text, size_t len) {
  if (len == 2) return text[0] >= 'A' && text[0] <= 'Z' && text[1] >= 'A' && text[1] <= 'Z';
  return len == 3 && text[0] >= '0' && text[0] <= '9' && text[1] >= '0' && text[1] <= '9' && text[2] >= '0' && text[2] <= '9';
}

static size_t intl_best_available(const char *base, size_t len) {
  while (len > 0) {
    if (len == 2 && memcmp(base, "en", 2) == 0) return len;
    if (len > 3 && memcmp(base, "en-", 3) == 0 && intl_is_region(base + 3, len - 3)) return len;

    size_t cut = len;
    while (cut > 0 && base[cut - 1] != '-') cut--;
    if (cut == 0) return 0;
    len = cut - 1;
    if (len >= 2 && base[len - 2] == '-') len -= 2;
  }
  return 0;
}

static ant_value_t intl_supported_base(ant_t *js, ant_value_t tag) {
  size_t len = 0;
  const char *text = js_getstr(js, tag, &len);
  ant_intl_out_t *out = ant_intl_locale_get(text, len, ANT_INTL_LOCALE_BASE_NAME);
  if (!out) return Ant_Value_Undefined;

  size_t base_len = 0;
  const char *base = ant_intl_out_text(out, &base_len);
  size_t found = intl_best_available(base, base_len);
  ant_value_t result = found ? js_mkstr(js, base, found) : Ant_Value_Undefined;
  ant_intl_out_free(out);
  return result;
}

ant_value_t intl_resolve(ant_t *js, ant_value_t locales, intl_resolved_t *out) {
  out->locale = Ant_Value_Undefined;
  out->requested = Ant_Value_Undefined;
  if (vtype(locales) == kTypeUndefined) {
    out->locale = js_mkstr(js, "en-US", 5);
    return Ant_Value_Undefined;
  }

  ant_value_t list = intl_canonical_locale_list(js, locales);
  if (is_err(list)) return list;

  ant_offset_t count = js_arr_len(js, list);
  for (ant_offset_t i = 0; i < count; i++) {
    ant_value_t tag = js_arr_get(js, list, i);
    ant_value_t base = intl_supported_base(js, tag);
    if (vtype(base) != kTypeString) continue;
    out->locale = base;
    out->requested = tag;
    return list;
  }

  out->locale = js_mkstr(js, "en-US", 5);
  return list;
}

ant_value_t intl_locale_keyword(ant_t *js, ant_value_t tag, uint8_t field) {
  if (vtype(tag) != kTypeString) return Ant_Value_Undefined;
  size_t len = 0;
  const char *text = js_getstr(js, tag, &len);
  return intl_out_take(js, ant_intl_locale_get(text, len, field));
}

ant_value_t intl_locale_with_keyword(ant_t *js, ant_value_t tag, uint8_t field, ant_value_t value) {
  size_t len = 0, value_len = 0;
  const char *text = js_getstr(js, tag, &len);
  const char *value_text = js_getstr(js, value, &value_len);
  ant_intl_out_t *out = ant_intl_locale_set(text, len, field, value_text, value_len, true);
  return out ? intl_out_take(js, out) : tag;
}

ant_value_t intl_get_options_object(ant_t *js, ant_value_t options) {
  if (vtype(options) == kTypeUndefined) return options;
  if (is_object_type(options)) return options;
  return js_mkerr_typed(js, JS_ERR_TYPE, "Options must be an object");
}

ant_value_t intl_coerce_options(ant_t *js, ant_value_t options) {
  if (vtype(options) == kTypeNull)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Cannot convert undefined or null to object");
  return options;
}

static bool intl_option_absent(ant_t *js, ant_value_t options, const char *key) {
  if (vtype(options) != kTypeObject || is_proxy(options)) return false;
  ant_object_t *ptr = js_obj_ptr(options);
  if (!ptr || !ptr->shape || ptr->flags.is_exotic) return false;

  ant_value_t proto = ant_object_proto(ptr);
  bool bare = vtype(proto) == kTypeNull;
  if (!bare && proto != js->sym.object_proto) return false;

  const char *interned = intern_find(js, key, strlen(key));
  if (!interned) return true;
  if (lkp_interned(options, interned).obj) return false;
  if (bare) return true;

  ant_object_t *proto_ptr = js_obj_ptr(proto);
  if (!proto_ptr || !proto_ptr->shape || proto_ptr->flags.is_exotic) return false;
  return !lkp_interned(proto, interned).obj;
}

ant_value_t intl_option(ant_t *js, ant_value_t options, const char *key) {
  if (vtype(options) == kTypeUndefined) return Ant_Value_Undefined;
  if (intl_option_absent(js, options, key)) return Ant_Value_Undefined;
  return js_get(js, options, key);
}

ant_value_t intl_option_string(ant_t *js, ant_value_t options, const char *key, ant_value_t *out) {
  *out = Ant_Value_Undefined;
  ant_value_t value = intl_option(js, options, key);
  if (is_err(value)) return value;
  if (vtype(value) == kTypeUndefined) return Ant_Value_Undefined;

  ant_value_t str = intl_to_string(js, value);
  if (is_err(str)) return str;
  *out = str;
  return Ant_Value_Undefined;
}

ant_value_t intl_option_enum(
  ant_t *js, ant_value_t options, const char *key,
  const char *const *allowed, int count, int fallback, int *out
) {
  *out = fallback;
  ant_value_t str;
  ant_value_t status = intl_option_string(js, options, key, &str);
  if (is_err(status)) return status;
  if (vtype(str) == kTypeUndefined) return Ant_Value_Undefined;

  size_t len = 0;
  const char *ptr = js_getstr(js, str, &len);
  for (int i = 0; i < count; i++) {
    if (strlen(allowed[i]) != len || memcmp(allowed[i], ptr, len) != 0) continue;
    *out = i;
    return Ant_Value_Undefined;
  }

  return js_mkerr_typed(js, JS_ERR_RANGE, "Value %.*s out of range for Intl options property %s", (int)len, ptr, key);
}

ant_value_t intl_option_bool(ant_t *js, ant_value_t options, const char *key, int *out) {
  *out = INTL_OPTION_UNSET;
  ant_value_t value = intl_option(js, options, key);
  if (is_err(value)) return value;
  if (vtype(value) != kTypeUndefined) *out = js_truthy(js, value) ? 1 : 0;
  return Ant_Value_Undefined;
}

ant_value_t intl_default_number(ant_t *js, ant_value_t value, int min, int max, int fallback, int *out) {
  *out = fallback;
  if (vtype(value) == kTypeUndefined) return Ant_Value_Undefined;

  ant_value_t num = js_to_numeric(js, value);
  if (is_err(num)) return num;
  if (vtype(num) == kTypeBigInt)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Cannot convert a BigInt value to a number");

  double number = Ant_Value_AsNumberUnchecked(num);
  if (number != number || number < min || number > max)
    return js_mkerr_typed(js, JS_ERR_RANGE, "Value out of range for Intl number option");

  *out = (int)number;
  return Ant_Value_Undefined;
}

ant_value_t intl_option_number(ant_t *js, ant_value_t options, const char *key, int min, int max, int fallback, int *out) {
  *out = fallback;
  ant_value_t value = intl_option(js, options, key);
  if (is_err(value)) return value;
  return intl_default_number(js, value, min, max, fallback, out);
}

ant_value_t intl_locale_matcher(ant_t *js, ant_value_t options) {
  static const char *const matchers[] = {
#define INTL_LOCALE_MATCHER(name) name,
#include "intl/common.h"
  };
  int matcher;
  return intl_option_enum(js, options, "localeMatcher", matchers, 2, 1, &matcher);
}

bool intl_is_type_sequence(const char *text, size_t len) {
  size_t run = 0;
  for (size_t i = 0; i <= len; i++) {
    if (i == len || text[i] == '-') {
      if (run < 3 || run > 8) return false;
      run = 0;
      continue;
    }
    char c = text[i];
    bool alnum = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    if (!alnum) return false;
    run++;
  }
  return len > 0;
}

ant_value_t intl_new_object(ant_t *js, ant_value_t fallback_proto, ant_value_t new_target, int brand) {
  ant_value_t proto = js_instance_proto_from_new_target(js, fallback_proto, new_target);
  if (is_err(proto)) return proto;

  GC_ROOT_SAVE(mark, js);
  ant_value_t obj = Ant_Object_CreateBare(js);
  GC_ROOT_PIN(js, obj);
  if (is_object_type(proto)) js_set_proto_init(obj, proto);

  ant_value_t state = Ant_Object_CreateBare(js);
  js_set_slot(obj, SLOT_BRAND, Ant_Value_FromNumber(brand));
  js_set_slot_wb(js, obj, SLOT_DATA, state);
  GC_ROOT_RESTORE(js, mark);
  return obj;
}

ant_value_t intl_state(ant_value_t obj, int brand) {
  if (!is_object_type(obj) || !js_check_brand(obj, brand)) return Ant_Value_Undefined;
  return js_get_slot(obj, SLOT_DATA);
}

bool intl_has_proto(ant_t *js, ant_value_t obj, ant_value_t proto) {
  if (!is_object_type(obj)) return false;
  ant_value_t ctor = js_get(js, proto, "constructor");
  return is_callable(ctor) && ordinary_has_instance(js, obj, ctor) == Ant_Value_True;
}

ant_value_t intl_unwrap(ant_t *js, ant_value_t self, int brand, ant_value_t proto) {
  ant_value_t state = intl_state(self, brand);
  if (is_object_type(state) || !intl_has_proto(js, self, proto)) return state;
  return intl_state(js_get_sym(js, self, js->builtins.intl_fallback_symbol), brand);
}

ant_value_t intl_chain(ant_t *js, ant_value_t self, ant_value_t instance, ant_value_t new_target, ant_value_t proto) {
  if (vtype(new_target) != kTypeUndefined || !intl_has_proto(js, self, proto)) return instance;
  ant_value_t defined = mkprop(js, self, js->builtins.intl_fallback_symbol, instance, 0);
  if (is_err(defined)) return defined;
  js_set_sym_descriptor(js, self, js->builtins.intl_fallback_symbol, 0);
  return self;
}

ant_value_t intl_incompatible(ant_t *js, const char *method) {
  return js_mkerr_typed(js, JS_ERR_TYPE, "Method %s called on incompatible receiver", method);
}

int intl_state_int(ant_t *js, ant_value_t state, const char *key) {
  ant_value_t value = js_get(js, state, key);
  return vtype(value) == kTypeNumber ? (int)Ant_Value_AsNumberUnchecked(value) : 0;
}

void intl_state_set_int(ant_t *js, ant_value_t state, const char *key, int value) {
  js_set(js, state, key, Ant_Value_FromNumber(value));
}

ant_value_t intl_supported_locales_of(ant_params_t) {
  ant_value_t list = intl_canonical_locale_list(js, nargs > 0 ? args[0] : Ant_Value_Undefined);
  if (is_err(list)) return list;

  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, list);
  ant_value_t options = intl_coerce_options(js, nargs > 1 ? args[1] : Ant_Value_Undefined);
  ant_value_t status = is_err(options) ? options : intl_locale_matcher(js, options);
  if (is_err(status)) {
    GC_ROOT_RESTORE(js, mark);
    return status;
  }

  ant_value_t result = Ant_Array_Create(js);
  GC_ROOT_PIN(js, result);
  ant_offset_t count = js_arr_len(js, list);
  for (ant_offset_t i = 0; i < count; i++) {
    ant_value_t tag = js_arr_get(js, list, i);
    if (vtype(intl_supported_base(js, tag)) == kTypeString) js_arr_push(js, result, tag);
  }

  GC_ROOT_RESTORE(js, mark);
  return result;
}

static ant_value_t intl_get_canonical_locales(ant_params_t) {
  return intl_canonical_locale_list(js, nargs > 0 ? args[0] : Ant_Value_Undefined);
}

static const char intl_calendars[] = "gregory\0iso8601\0";


static void intl_push_list(ant_t *js, ant_value_t list, const char *items) {
  for (const char *item = items; *item; item += strlen(item) + 1) js_arr_push(js, list, intl_str(js, item));
}

static void intl_push_lines(ant_t *js, ant_value_t list, ant_intl_out_t *out) {
  if (!out) return;
  size_t len = 0;
  const char *text = ant_intl_out_text(out, &len);
  for (size_t start = 0; start < len;) {
    size_t end = start;
    while (end < len && text[end] != '\n') end++;
    js_arr_push(js, list, js_mkstr(js, text + start, end - start));
    start = end + 1;
  }
  ant_intl_out_free(out);
}

ant_value_t Ant_Intl_CaseMap(ant_t *js, ant_value_t str, ant_value_t locales, bool upper, bool *handled) {
  *handled = false;
  ant_value_t list = intl_canonical_locale_list(js, locales);
  if (is_err(list) || js_arr_len(js, list) == 0) return list;

  ant_value_t tag = js_arr_get(js, list, 0);
  size_t tag_len = 0, len = 0;
  const char *tag_text = js_getstr(js, tag, &tag_len);
  bool special = tag_len >= 2 && (tag_len == 2 || tag_text[2] == '-') && (
    memcmp(tag_text, "tr", 2) == 0 || memcmp(tag_text, "az", 2) == 0 || memcmp(tag_text, "lt", 2) == 0 ||
    (upper && memcmp(tag_text, "el", 2) == 0)
  );
  if (!special) return Ant_Value_Undefined;

  const char *text = js_getstr(js, str, &len);
  ant_intl_out_t *out = ant_intl_case_map(tag_text, tag_len, upper, text, len);
  if (!out) return Ant_Value_Undefined;
  *handled = true;
  return intl_out_take(js, out);
}

static ant_value_t intl_supported_values_of(ant_params_t) {
  ant_value_t key = nargs > 0 ? args[0] : Ant_Value_Undefined;
  key = intl_to_string(js, key);
  if (is_err(key)) return key;

  GC_ROOT_SAVE(mark, js);
  ant_value_t list = Ant_Array_Create(js);
  GC_ROOT_PIN(js, list);
  ant_value_t result = list;

  size_t count = 0;
  if (intl_str_is(js, key, "calendar")) intl_push_list(js, list, intl_calendars);
  else if (intl_str_is(js, key, "collation")) intl_push_list(js, list, "emoji\0eor\0");
  else if (intl_str_is(js, key, "currency")) intl_push_lines(js, list, ant_intl_currencies());
  else if (intl_str_is(js, key, "numberingSystem")) {
    const char *const *systems = intl_numbering_systems(&count);
    for (size_t i = 0; i < count; i++) js_arr_push(js, list, intl_str(js, systems[i]));
  } else if (intl_str_is(js, key, "unit")) {
    const char *const *units = intl_sanctioned_units(&count);
    for (size_t i = 0; i < count; i++) js_arr_push(js, list, intl_str(js, units[i]));
  } else if (intl_str_is(js, key, "timeZone")) intl_push_lines(js, list, ant_intl_time_zones());
  else result = js_mkerr_typed(js, JS_ERR_RANGE, "Invalid key for Intl.supportedValuesOf");

  GC_ROOT_RESTORE(js, mark);
  return result;
}


void intl_define_class(ant_t *js, ant_value_t intl, const char *name, ant_value_t ctor, ant_value_t proto, const char *tag, bool locales) {
  js_set_tostringtag(js, proto, intl_str(js, tag));
  defhidden(js, intl, name, strlen(name), ctor);
  if (locales) defmethod(js, ctor, "supportedLocalesOf", 18, Ant_Function_CreateWithArity(intl_supported_locales_of, 1));
}

void init_intl_module(ant_t *js) {
  ant_value_t intl = Ant_Object_CreateBare(js);
  ant_value_t object_proto = js->sym.object_proto;

  if (is_object_type(object_proto)) js_set_proto_init(intl, object_proto);
  js_set_tostringtag(js, intl, js_mkstr(js, "Intl", 4));
  defmethod(js, intl, "getCanonicalLocales", 19, Ant_Function_CreateWithArity(intl_get_canonical_locales, 1));
  defmethod(js, intl, "supportedValuesOf", 17, Ant_Function_CreateWithArity(intl_supported_values_of, 1));

  js->builtins.intl_fallback_symbol = js_mksym(js, "IntlLegacyConstructedSymbol");
  intl_init_locale(js, intl);
  intl_init_collator(js, intl);
  intl_init_segmenter(js, intl);
  intl_init_datetime(js, intl);
  intl_init_listformat(js, intl);
  intl_init_number(js, intl);
  intl_init_relativetime(js, intl);
  intl_init_displaynames(js, intl);
  intl_init_duration(js, intl);

  js_set_global_builtin(js, "Intl", intl);
}

#pragma clang attribute pop
#else
#include "ant.h"
#include "modules/intl.h"

void init_intl_module(ant_t *js) {
  (void)js;
}
#endif
