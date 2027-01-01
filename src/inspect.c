#include <compat.h> // IWYU pragma: keep

#include "inspect.h"
#include "cfunc.h"
#include "errors.h"
#include "gc/roots.h"
#include "internal.h"
#include "props.h"
#include "silver/engine.h"

#include <stddefer.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static constexpr int INSPECT_BREAK_LENGTH = 80;
static constexpr int INSPECT_COMPACT      = 3;

static const struct {
  const char *name;
  ant_inspect_color_t color;
} inspect_colors[] = {
  {"reset", {0, 0}},
  {"bold", {1, 22}},
  {"dim", {2, 22}},
  {"italic", {3, 23}},
  {"underline", {4, 24}},
  {"blink", {5, 25}},
  {"inverse", {7, 27}},
  {"hidden", {8, 28}},
  {"strikethrough", {9, 29}},
  {"doubleunderline", {21, 24}},
  {"black", {30, 39}},
  {"red", {31, 39}},
  {"green", {32, 39}},
  {"yellow", {33, 39}},
  {"blue", {34, 39}},
  {"magenta", {35, 39}},
  {"cyan", {36, 39}},
  {"white", {37, 39}},
  {"bgBlack", {40, 49}},
  {"bgRed", {41, 49}},
  {"bgGreen", {42, 49}},
  {"bgYellow", {43, 49}},
  {"bgBlue", {44, 49}},
  {"bgMagenta", {45, 49}},
  {"bgCyan", {46, 49}},
  {"bgWhite", {47, 49}},
  {"framed", {51, 54}},
  {"overlined", {53, 55}},
  {"gray", {90, 39}},
  {"grey", {90, 39}},
  {"redBright", {91, 39}},
  {"greenBright", {92, 39}},
  {"yellowBright", {93, 39}},
  {"blueBright", {94, 39}},
  {"magentaBright", {95, 39}},
  {"cyanBright", {96, 39}},
  {"whiteBright", {97, 39}},
  {"bgGray", {100, 49}},
  {"bgGrey", {100, 49}},
  {"bgRedBright", {101, 49}},
  {"bgGreenBright", {102, 49}},
  {"bgYellowBright", {103, 49}},
  {"bgBlueBright", {104, 49}},
  {"bgMagentaBright", {105, 49}},
  {"bgCyanBright", {106, 49}},
  {"bgWhiteBright", {107, 49}},
};

static const struct {
  const char *name;
  const char *color;
  ant_inspect_color_t code;
} inspect_styles[INSPECT_STYLE_COUNT] = {
  [INSPECT_STYLE_SPECIAL]   = {"special", "cyan", {36, 39}},
  [INSPECT_STYLE_NUMBER]    = {"number", "yellow", {33, 39}},
  [INSPECT_STYLE_BIGINT]    = {"bigint", "yellow", {33, 39}},
  [INSPECT_STYLE_BOOLEAN]   = {"boolean", "yellow", {33, 39}},
  [INSPECT_STYLE_UNDEFINED] = {"undefined", "grey", {90, 39}},
  [INSPECT_STYLE_NULL]      = {"null", "bold", {1, 22}},
  [INSPECT_STYLE_STRING]    = {"string", "green", {32, 39}},
  [INSPECT_STYLE_SYMBOL]    = {"symbol", "green", {32, 39}},
  [INSPECT_STYLE_DATE]      = {"date", "magenta", {35, 39}},
  [INSPECT_STYLE_REGEXP]    = {"regexp", "red", {31, 39}},
  [INSPECT_STYLE_MODULE]    = {"module", "underline", {4, 24}},
};

const ant_inspect_color_t *ant_inspect_find_color(const char *name) {
  for (size_t i = 0; i < sizeof(inspect_colors) / sizeof(inspect_colors[0]); i++)
    if (strcmp(name, inspect_colors[i].name) == 0) return &inspect_colors[i].color;
  return NULL;
}

static ant_inspect_color_t inspect_style_color(ant_t *js, ant_inspect_style_t style) {
  ant_value_t styles = js->builtins.inspect_styles, colors = js->builtins.inspect_colors;
  if (!is_object_type(styles) && !is_object_type(colors)) return inspect_styles[style].code;

  const char *name = inspect_styles[style].color;
  if (is_object_type(styles)) {
    ant_value_t chosen = js_get(js, styles, inspect_styles[style].name);
    name = vtype(chosen) == kTypeString ? js_getstr(js, chosen, NULL) : NULL;
  }
  if (!name) return (ant_inspect_color_t){0};

  if (!is_object_type(colors)) {
    const ant_inspect_color_t *known = ant_inspect_find_color(name);
    return known ? *known : (ant_inspect_color_t){0};
  }

  ant_value_t codes = js_get(js, colors, name);
  if (vtype(codes) != kTypeArray) return (ant_inspect_color_t){0};
  return (ant_inspect_color_t){
    .open = (uint8_t)js_to_int32(js_to_number(js, js_arr_get(js, codes, 0))),
    .close = (uint8_t)js_to_int32(js_to_number(js, js_arr_get(js, codes, 1))),
  };
}

static uint8_t inspect_depth(ant_value_t depth) {
  if (vtype(depth) == kTypeNull) return MAX_STRINGIFY_DEPTH;
  if (vtype(depth) != kTypeNumber) return ANT_INSPECT_MAX_DEPTH;
  
  double d = Ant_Value_AsNumberUnchecked(depth);
  if (!(d >= 0)) return ANT_INSPECT_MAX_DEPTH;
  
  return d >= MAX_STRINGIFY_DEPTH ? MAX_STRINGIFY_DEPTH : (uint8_t)d;
}

static uint32_t inspect_limit(ant_value_t limit, uint32_t fallback) {
  if (vtype(limit) == kTypeNull) return ANT_INSPECT_UNLIMITED;
  if (vtype(limit) != kTypeNumber) return fallback;
  
  double value = Ant_Value_AsNumberUnchecked(limit);
  if (!(value < ANT_INSPECT_UNLIMITED)) return ANT_INSPECT_UNLIMITED;
  
  return value > 0 ? (uint32_t)value : 0;
}

static void inspect_set_flag(ant_inspect_options_t *out, int flag, bool on) {
  out->flags = (uint16_t)(on ? out->flags | flag : out->flags & ~flag);
}

static void inspect_set_getters(ant_t *js, ant_inspect_options_t *out, ant_value_t value) {
  size_t len = 0;
  const char *kind = vtype(value) == kTypeString ? js_getstr(js, value, &len) : "";
  bool all = value == Ant_Value_True;
  
  inspect_set_flag(out, ANT_INSPECT_GETTERS, all || streq(kind, len, "get", 3));
  inspect_set_flag(out, ANT_INSPECT_GETTER_PAIRS, all || streq(kind, len, "set", 3));
}

static void inspect_apply_option(ant_t *js, ant_inspect_options_t *out, const char *key, size_t len, ant_value_t value) {
  static const struct {
    const char *name;
    size_t len;
    int flag;
  } switches[] = {
    {"showHidden", 10, ANT_INSPECT_SHOW_HIDDEN},
    {"showProxy", 9, ANT_INSPECT_SHOW_PROXY},
    {"colors", 6, ANT_INSPECT_COLORS},
    {"sorted", 6, ANT_INSPECT_SORTED},
    {"numericSeparator", 16, ANT_INSPECT_SEPARATORS},
  };
  
  if (vtype(value) == kTypeUndefined) return;
  for (size_t i = 0; i < sizeof(switches) / sizeof(switches[0]); i++)
    if (streq(key, len, switches[i].name, switches[i].len)) return inspect_set_flag(out, switches[i].flag, js_truthy(js, value));
  
  if (streq(key, len, "depth", 5)) out->max_depth = inspect_depth(value);
  else if (streq(key, len, "maxArrayLength", 14)) out->max_entries = inspect_limit(value, out->max_entries);
  else if (streq(key, len, "maxStringLength", 15)) out->max_string = inspect_limit(value, out->max_string);
  else if (streq(key, len, "customInspect", 13)) inspect_set_flag(out, ANT_INSPECT_NO_CUSTOM, !js_truthy(js, value));
  else if (streq(key, len, "compact", 7)) inspect_set_flag(out, ANT_INSPECT_EXPAND, value == Ant_Value_False);
  else if (streq(key, len, "breakLength", 11)) inspect_set_flag(out, ANT_INSPECT_INLINE, value == Ant_Value_FromNumber(ANT_INFINITY));
  else if (streq(key, len, "getters", 7)) inspect_set_getters(js, out, value);
}

static void inspect_apply(ant_t *js, ant_inspect_options_t *out, ant_value_t options) {
  GC_ROOT_SCOPE(mark, js);
  GC_ROOT_PIN(js, options);
  
  if (is_proxy(options) || js_obj_ptr(js_as_obj(options))->flags.is_exotic) {
    ant_value_t copy = Ant_Object_CreateBare(js);
    GC_ROOT_PIN(js, copy);
    (void)js_copy_data_props(js, copy, options, NULL, 0);
    options = copy;
  }

  ant_object_t *ptr = js_obj_ptr(js_as_obj(options));
  for (uint32_t i = 0; ptr->shape && i < ant_shape_count(ptr->shape); i++) {
    const ant_shape_prop_t *prop = ant_shape_prop_at(ptr->shape, i);
    if (!prop || prop->type != ANT_SHAPE_KEY_STRING || !(prop->attrs & ANT_PROP_ATTR_ENUMERABLE)) continue;
    
    const char *key = prop->key.interned;
    ant_value_t value = prop->has_getter || prop->has_setter ? js_get(js, options, key)
      : i < ptr->prop_count ? ant_object_prop_get_unchecked(ptr, i) : Ant_Value_Undefined;
    inspect_apply_option(js, out, key, intern_length(key), value);
  }
}

static void inspect_load_palette(ant_t *js, ant_inspect_options_t *out) {
  if (!(out->flags & ANT_INSPECT_COLORS)) return;
  for (int i = 0; i < INSPECT_STYLE_MODULE; i++) out->palette[i] = inspect_style_color(js, (ant_inspect_style_t)i);
}

ant_inspect_options_t ant_inspect_options(ant_t *js, ant_value_t options) {
  ant_inspect_options_t out = ANT_INSPECT_DEFAULTS;
  out.flags = ANT_INSPECT_THROWS;
  
  if (is_object_type(js->builtins.inspect_defaults)) inspect_apply(js, &out, js->builtins.inspect_defaults);
  if (is_object_type(options)) {
    inspect_apply(js, &out, options);
    out.source = options;
  }
  
  if (out.flags & ANT_INSPECT_EXPAND) inspect_set_flag(&out, ANT_INSPECT_INLINE, false);
  inspect_load_palette(js, &out);
  
  return out;
}

ant_inspect_options_t ant_inspect_options_detailed(const ant_inspect_options_t *options) {
  ant_inspect_options_t out = *options;
  out.source = Ant_Value_Undefined;
  out.max_depth = 4;
  out.flags |= ANT_INSPECT_SHOW_HIDDEN | ANT_INSPECT_SHOW_PROXY;
  return out;
}

static ant_value_t inspect_limit_value(uint32_t limit) {
  return limit == ANT_INSPECT_UNLIMITED ? Ant_Value_FromNumber(ANT_INFINITY) : Ant_Value_FromNumber((double)limit);
}

static ant_value_t inspect_describe(ant_t *js, const ant_inspect_options_t *options) {
  int flags = options->flags;
  bool getters = flags & ANT_INSPECT_GETTERS, pairs = flags & ANT_INSPECT_GETTER_PAIRS;
  ant_value_t out = Ant_Object_Create(js);
  
  GC_ROOT_SCOPE(mark, js);
  GC_ROOT_PIN(js, out);

  js_set(js, out, "showHidden", Ant_Value_FromBool(flags & ANT_INSPECT_SHOW_HIDDEN));
  js_set(js, out, "depth", Ant_Value_FromNumber(options->max_depth == MAX_STRINGIFY_DEPTH ? ANT_INFINITY : options->max_depth));
  js_set(js, out, "colors", Ant_Value_FromBool(flags & (ANT_INSPECT_COLORS | ANT_INSPECT_STYLIZE)));
  js_set(js, out, "customInspect", Ant_Value_FromBool(!(flags & ANT_INSPECT_NO_CUSTOM)));
  js_set(js, out, "showProxy", Ant_Value_FromBool(flags & ANT_INSPECT_SHOW_PROXY));
  js_set(js, out, "maxArrayLength", inspect_limit_value(options->max_entries));
  js_set(js, out, "maxStringLength", inspect_limit_value(options->max_string));
  js_set(js, out, "breakLength", Ant_Value_FromNumber(flags & ANT_INSPECT_INLINE ? ANT_INFINITY : INSPECT_BREAK_LENGTH));
  js_set(js, out, "compact", flags & ANT_INSPECT_EXPAND ? Ant_Value_False : Ant_Value_FromNumber(INSPECT_COMPACT));
  js_set(js, out, "sorted", Ant_Value_FromBool(flags & ANT_INSPECT_SORTED));
  js_set(js, out, "getters", getters == pairs ? Ant_Value_FromBool(getters) : js_mkstr(js, getters ? "get" : "set", 3));
  js_set(js, out, "numericSeparator", Ant_Value_FromBool(flags & ANT_INSPECT_SEPARATORS));
  
  return out;
}

static ant_value_t inspect_stylize(ant_params_t) {
  ant_value_t text = coerce_to_str(js, nargs > 0 ? args[0] : Ant_Value_Undefined);
  if (is_err(text) || nargs < 2 || vtype(args[1]) != kTypeString) return text;
  
  const char *name = js_getstr(js, args[1], NULL);
  for (int i = 0; i < INSPECT_STYLE_COUNT; i++) {
    if (strcmp(name, inspect_styles[i].name) != 0) continue;
    
    ant_inspect_color_t color = inspect_style_color(js, (ant_inspect_style_t)i);
    size_t len = 0;
    const char *bytes = js_getstr(js, text, &len);
    
    char *styled = malloc(len + 16);
    if (!styled) return js_mkerr(js, "oom");
    defer free(styled);
    
    size_t n = (size_t)sprintf(styled, "\x1b[%dm", color.open);
    memcpy(styled + n, bytes, len);
    n += len;
    n += (size_t)sprintf(styled + n, "\x1b[%dm", color.close);
    return js_mkstr(js, styled, n);
  }
  
  return text;
}

static ant_value_t inspect_stylize_plain(ant_params_t) {
  return coerce_to_str(js, nargs > 0 ? args[0] : Ant_Value_Undefined);
}

ant_value_t ant_inspect_user_options(ant_t *js, const ant_inspect_options_t *options) {
  ant_value_t out = inspect_describe(js, options);
  GC_ROOT_SCOPE(mark, js);
  GC_ROOT_PIN(js, out);
  
  if (is_object_type(options->source)) (void)js_copy_data_props(js, out, options->source, NULL, 0);
  bool colors = options->flags & (ANT_INSPECT_COLORS | ANT_INSPECT_STYLIZE);
  js_set(js, out, "stylize", colors ? Ant_Function_Create(inspect_stylize) : Ant_Function_Create(inspect_stylize_plain));
  
  return out;
}

static ant_value_t inspect_call(ant_params_t) {
  if (nargs < 1) return js_mkstr(js, "undefined", 9);
  
  ant_inspect_options_t options = ant_inspect_options(js, nargs > 1 ? args[1] : Ant_Value_Undefined);
  if (nargs > 1 && args[1] == Ant_Value_True) options.flags |= ANT_INSPECT_SHOW_HIDDEN;
  if (nargs > 2 && !is_object_type(args[1])) options.max_depth = inspect_depth(args[2]);
  if (nargs > 3 && args[3] == Ant_Value_True && !is_object_type(args[1])) {
    options.flags |= ANT_INSPECT_COLORS;
    inspect_load_palette(js, &options);
  }
  
  char cbuf[512];
  js_cstr_t cstr = js_inspect_cstr_opts(js, args[0], cbuf, sizeof(cbuf), &options);
  ant_value_t out = Ant_Exception_Pending(js) ? Ant_Exception_Current(js) : js_mkstr(js, cstr.ptr, cstr.len);
  if (cstr.needs_free) free((void *)cstr.ptr);
  
  return out;
}

static ant_value_t inspect_get_defaults(ant_params_t) {
  if (!is_object_type(js->builtins.inspect_defaults)) js->builtins.inspect_defaults = inspect_describe(js, &ANT_INSPECT_DEFAULTS);
  return js->builtins.inspect_defaults;
}

static ant_value_t inspect_set_defaults(ant_params_t) {
  ant_value_t options = nargs > 0 ? args[0] : Ant_Value_Undefined;
  if (!is_object_type(options)) return Ant_Error_CreateInvalidArgType(js, "options", "of type object", options);
  return js_copy_data_props(js, inspect_get_defaults(js, NULL, 0, Ant_Value_Undefined, call_this, call_func), options, NULL, 0);
}

static ant_value_t inspect_get_custom(ant_params_t) {
  return js_mksym_for(js, "nodejs.util.inspect.custom");
}

static ant_value_t inspect_get_colors(ant_params_t) {
  if (is_object_type(js->builtins.inspect_colors)) return js->builtins.inspect_colors;
  
  ant_value_t colors = Ant_Object_CreateBare(js);
  GC_ROOT_SCOPE(mark, js);
  GC_ROOT_PIN(js, colors);
  
  for (size_t i = 0; i < sizeof(inspect_colors) / sizeof(inspect_colors[0]); i++) {
    ant_value_t codes = Ant_Array_Create(js);
    js_set(js, colors, inspect_colors[i].name, codes);
    js_arr_push(js, codes, Ant_Value_FromNumber(inspect_colors[i].color.open));
    js_arr_push(js, codes, Ant_Value_FromNumber(inspect_colors[i].color.close));
  }
  
  return js->builtins.inspect_colors = colors;
}

static ant_value_t inspect_get_styles(ant_params_t) {
  if (is_object_type(js->builtins.inspect_styles)) return js->builtins.inspect_styles;
  
  ant_value_t styles = Ant_Object_CreateBare(js);
  GC_ROOT_SCOPE(mark, js);
  GC_ROOT_PIN(js, styles);
  
  for (int i = 0; i < INSPECT_STYLE_COUNT; i++)
    js_set(js, styles, inspect_styles[i].name, js_mkstr(js, inspect_styles[i].color, strlen(inspect_styles[i].color)));
  
  return js->builtins.inspect_styles = styles;
}

ant_value_t ant_inspect_function(ant_t *js) {
  if (vtype(js->builtins.inspect) == kTypeFunction) return js->builtins.inspect;
  
  ant_value_t inspect = Ant_Function_CreateWithData(js, inspect_call, "inspect", 2, Ant_Value_Undefined);
  GC_ROOT_SCOPE(mark, js);
  GC_ROOT_PIN(js, inspect);
  
  js_set_getter_desc(js, js_func_obj(inspect), "custom", 6, Ant_Function_Create(inspect_get_custom), JS_DESC_E | JS_DESC_C);
  js_set_accessor_desc(js, js_func_obj(inspect), "defaultOptions", 14, Ant_Function_Create(inspect_get_defaults), Ant_Function_Create(inspect_set_defaults), JS_DESC_C);
  js_set_getter_desc(js, js_func_obj(inspect), "colors", 6, Ant_Function_Create(inspect_get_colors), JS_DESC_E | JS_DESC_C);
  js_set_getter_desc(js, js_func_obj(inspect), "styles", 6, Ant_Function_Create(inspect_get_styles), JS_DESC_E | JS_DESC_C);
  
  return js->builtins.inspect = inspect;
}
