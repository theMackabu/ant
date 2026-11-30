#ifdef ANT_HAVE_INTL
#include "intl_internal.h"

_Pragma("clang attribute push(__attribute__((minsize)), apply_to = function)")

enum {
#define INTL_DN_TYPE(id, name) DN_##id,
#include "intl/displaynames.h"
};

static const char *const dn_styles[] = {
#define INTL_DN_STYLE(name) name,
#include "intl/displaynames.h"
};
static const char *const dn_types[] = {
#define INTL_DN_TYPE(id, name) name,
#include "intl/displaynames.h"
};
static const char *const dn_fallbacks[] = {
#define INTL_DN_FALLBACK(name) name,
#include "intl/displaynames.h"
};
static const char *const dn_language_displays[] = {
#define INTL_DN_LANGUAGE_DISPLAY(name) name,
#include "intl/displaynames.h"
};

static const char *const dn_calendars[][2] = {
#define INTL_DN_CALENDAR(id, name) { id, name },
#include "intl/displaynames.h"
};

static const char *const dn_fields[][4] = {
#define INTL_DN_FIELD(code, narrow, abbreviated, wide) { code, narrow, abbreviated, wide },
#include "intl/displaynames.h"
};

static bool dn_alpha(const char *text, size_t len) {
  for (size_t i = 0; i < len; i++) {
    char c = (char)(text[i] | 0x20);
    if (c < 'a' || c > 'z') return false;
  }
  return len > 0;
}

static ant_value_t displaynames_constructor(ant_params_t) {
  if (vtype(call_new_target) == kTypeUndefined)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Constructor Intl.DisplayNames requires 'new'");

  ant_value_t obj = intl_new_object(js, js->builtins.intl_displaynames_proto, call_new_target, BRAND_INTL_DISPLAYNAMES);
  if (is_err(obj)) return obj;

  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, obj);
  intl_resolved_t resolved;
  ant_value_t status = intl_resolve(js, nargs > 0 ? args[0] : Ant_Value_Undefined, &resolved);
  GC_ROOT_PIN(js, resolved.locale);

  ant_value_t options = nargs > 1 ? args[1] : Ant_Value_Undefined;
  int style = 2, type = INTL_OPTION_UNSET, fallback = 0, display = 0;
  if (!is_err(status) && !is_object_type(options)) status = js_mkerr_typed(js, JS_ERR_TYPE, "Options must be an object");
  if (!is_err(status)) status = intl_locale_matcher(js, options);
  if (!is_err(status)) status = intl_option_enum(js, options, "style", dn_styles, 3, 2, &style);
  if (!is_err(status)) status = intl_option_enum(js, options, "type", dn_types, 6, INTL_OPTION_UNSET, &type);
  if (!is_err(status) && type == INTL_OPTION_UNSET) status = js_mkerr_typed(js, JS_ERR_TYPE, "Required option \"type\" must be provided");
  if (!is_err(status)) status = intl_option_enum(js, options, "fallback", dn_fallbacks, 2, 0, &fallback);
  if (!is_err(status)) status = intl_option_enum(js, options, "languageDisplay", dn_language_displays, 2, 0, &display);
  if (is_err(status)) {
    GC_ROOT_RESTORE(js, mark);
    return status;
  }

  ant_value_t state = intl_state(obj, BRAND_INTL_DISPLAYNAMES);
  js_set(js, state, "locale", resolved.locale);
  intl_state_set_int(js, state, "style", style);
  intl_state_set_int(js, state, "type", type);
  intl_state_set_int(js, state, "fallback", fallback);
  intl_state_set_int(js, state, "display", display);
  GC_ROOT_RESTORE(js, mark);
  return obj;
}

static ant_value_t dn_canonical_code(ant_t *js, int type, ant_value_t code) {
  size_t len = 0;
  const char *text = js_getstr(js, code, &len);
  char buf[64];

  switch (type) {
  case DN_LANGUAGE: {
    bool valid = len > 0 && !(len == 4 && memcmp(text, "root", 4) == 0);
    size_t run = 0, index = 0;
    for (size_t i = 0; valid && i <= len; i++) {
      if (i < len && text[i] != '-') { run++; continue; }
      if (run == 1) valid = false;
      if (index == 0 && (run == 4 || !dn_alpha(text, run))) valid = false;
      run = 0;
      index++;
    }
    if (!valid) break;
    ant_intl_out_t *out = ant_intl_locale_canonicalize(text, len);
    if (!out) break;
    return intl_out_take(js, out);
  }
  case DN_REGION:
    if (len == 2 && dn_alpha(text, 2)) {
      buf[0] = (char)(text[0] & ~0x20);
      buf[1] = (char)(text[1] & ~0x20);
      return js_mkstr(js, buf, 2);
    }
    if (len == 3 && text[0] >= '0' && text[0] <= '9' && text[1] >= '0' && text[1] <= '9' && text[2] >= '0' && text[2] <= '9') return code;
    break;
  case DN_SCRIPT:
    if (len != 4 || !dn_alpha(text, 4)) break;
    buf[0] = (char)(text[0] & ~0x20);
    for (int i = 1; i < 4; i++) buf[i] = (char)(text[i] | 0x20);
    return js_mkstr(js, buf, 4);
  case DN_CURRENCY:
    if (len != 3 || !dn_alpha(text, 3)) break;
    for (int i = 0; i < 3; i++) buf[i] = (char)(text[i] & ~0x20);
    return js_mkstr(js, buf, 3);
  case DN_CALENDAR:
    if (!intl_is_type_sequence(text, len) || len >= sizeof(buf)) break;
    for (size_t i = 0; i < len; i++) buf[i] = text[i] >= 'A' && text[i] <= 'Z' ? (char)(text[i] | 0x20) : text[i];
    return js_mkstr(js, buf, len);
  default:
    for (size_t i = 0; i < sizeof(dn_fields) / sizeof(dn_fields[0]); i++)
      if (intl_str_is(js, code, dn_fields[i][0])) return code;
    break;
  }

  return js_mkerr_typed(js, JS_ERR_RANGE, "Invalid argument to Intl.DisplayNames.prototype.of");
}

static ant_value_t displaynames_of(ant_params_t) {
  ant_value_t state = intl_state(call_this, BRAND_INTL_DISPLAYNAMES);
  if (!is_object_type(state)) return intl_incompatible(js, "Intl.DisplayNames.prototype.of");

  ant_value_t code = intl_to_string(js, nargs > 0 ? args[0] : Ant_Value_Undefined);
  if (is_err(code)) return code;

  int type = intl_state_int(js, state, "type"), style = intl_state_int(js, state, "style");
  code = dn_canonical_code(js, type, code);
  if (is_err(code)) return code;

  ant_value_t name = Ant_Value_Undefined;
  if (type == DN_CALENDAR) {
    for (size_t i = 0; i < sizeof(dn_calendars) / sizeof(dn_calendars[0]); i++)
      if (intl_str_is(js, code, dn_calendars[i][0])) name = intl_str(js, dn_calendars[i][1]);
  } else if (type == DN_DATE_TIME_FIELD) {
    for (size_t i = 0; i < sizeof(dn_fields) / sizeof(dn_fields[0]); i++)
      if (intl_str_is(js, code, dn_fields[i][0])) name = intl_str(js, dn_fields[i][style + 1]);
  } else {
    size_t locale_len = 0, code_len = 0;
    const char *locale = js_getstr(js, js_get(js, state, "locale"), &locale_len);
    const char *text = js_getstr(js, code, &code_len);
    name = intl_out_take(js, ant_intl_display_name(
      locale, locale_len, (uint8_t)type, (uint8_t)style, intl_state_int(js, state, "display") == 0, text, code_len
    ));
  }

  if (vtype(name) == kTypeString) return name;
  return intl_state_int(js, state, "fallback") == 0 ? code : Ant_Value_Undefined;
}

static ant_value_t displaynames_resolved_options(ant_params_t) {
  ant_value_t state = intl_state(call_this, BRAND_INTL_DISPLAYNAMES);
  if (!is_object_type(state)) return intl_incompatible(js, "Intl.DisplayNames.prototype.resolvedOptions");

  int type = intl_state_int(js, state, "type");
  ant_value_t obj = Ant_Object_Create(js);
  js_set(js, obj, "locale", js_get(js, state, "locale"));
  js_set(js, obj, "style", intl_str(js, dn_styles[intl_state_int(js, state, "style")]));
  js_set(js, obj, "type", intl_str(js, dn_types[type]));
  js_set(js, obj, "fallback", intl_str(js, dn_fallbacks[intl_state_int(js, state, "fallback")]));
  if (type == DN_LANGUAGE) js_set(js, obj, "languageDisplay", intl_str(js, dn_language_displays[intl_state_int(js, state, "display")]));
  return obj;
}

void intl_init_displaynames(ant_t *js, ant_value_t intl) {
  ant_value_t proto = js->builtins.intl_displaynames_proto = Ant_Object_Create(js);
  defmethod(js, proto, "of", 2, Ant_Function_CreateWithArity(displaynames_of, 1));
  defmethod(js, proto, "resolvedOptions", 15, Ant_Function_Create(displaynames_resolved_options));
  ant_value_t ctor = Ant_Function_CreateIntrinsicConstructor(js, displaynames_constructor, proto, "DisplayNames", 2);
  intl_define_class(js, intl, "DisplayNames", ctor, proto, "Intl.DisplayNames", true);
}

#pragma clang attribute pop
#endif
