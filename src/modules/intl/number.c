#ifdef ANT_HAVE_INTL
#include "intl_internal.h"
#include "numbers.h"

#include <math.h>

#include "modules/bigint.h"
#include "modules/number.h"

_Pragma("clang attribute push(__attribute__((minsize)), apply_to = function)")

enum { ROUND_FRACTION = 0, ROUND_SIGNIFICANT, ROUND_MORE, ROUND_LESS };
enum {
#define INTL_NF_STYLE(id, name) STYLE_##id,
#include "intl/number.h"
};
enum {
#define INTL_NF_NOTATION(id, name) NOTATION_##id,
#include "intl/number.h"
};
enum {
#define INTL_NF_GROUPING(id, name) GROUPING_##id,
#include "intl/number.h"
};

typedef struct {
  int min_int, min_frac, max_frac, min_sig, max_sig;
  int rounding_type, rounding_mode, increment, strip;
  int grouping, sign_display, notation, compact_long;
  int style, currency_display, accounting, unit_display;
} intl_number_t;

static const char *const nf_styles[] = {
#define INTL_NF_STYLE(id, name) name,
#include "intl/number.h"
};
static const char *const nf_currency_displays[] = {
#define INTL_NF_CURRENCY_DISPLAY(name) name,
#include "intl/number.h"
};
static const char *const nf_currency_signs[] = {
#define INTL_NF_CURRENCY_SIGN(name) name,
#include "intl/number.h"
};
static const char *const nf_unit_displays[] = {
#define INTL_NF_UNIT_DISPLAY(name) name,
#include "intl/number.h"
};
static const char *const nf_notations[] = {
#define INTL_NF_NOTATION(id, name) name,
#include "intl/number.h"
};
static const char *const nf_compact_displays[] = {
#define INTL_NF_COMPACT_DISPLAY(name) name,
#include "intl/number.h"
};
static const char *const nf_sign_displays[] = {
#define INTL_NF_SIGN_DISPLAY(name) name,
#include "intl/number.h"
};
static const char *const nf_groupings[] = {
#define INTL_NF_GROUPING(id, name) name,
#include "intl/number.h"
};
static const char *const nf_rounding_modes[] = {
#define INTL_NF_ROUNDING_MODE(name) name,
#include "intl/number.h"
};
static const char *const nf_priorities[] = {
#define INTL_NF_ROUNDING_PRIORITY(name) name,
#include "intl/number.h"
};
static const char *const nf_trailing[] = {
#define INTL_NF_TRAILING_ZERO(name) name,
#include "intl/number.h"
};
static const int nf_increments[] = {
#define INTL_NF_ROUNDING_INCREMENT(step) step,
#include "intl/number.h"
};

static const char *const nf_units[] = {
#define INTL_NF_UNIT(name) name,
#include "intl/number.h"
};

static const char *const nf_numbering_systems[] = {
#define INTL_NF_NUMBERING_SYSTEM(name) name,
#include "intl/number.h"
};

const char *const *intl_sanctioned_units(size_t *count) {
  *count = sizeof(nf_units) / sizeof(nf_units[0]);
  return nf_units;
}

const char *const *intl_numbering_systems(size_t *count) {
  *count = sizeof(nf_numbering_systems) / sizeof(nf_numbering_systems[0]);
  return nf_numbering_systems;
}

bool intl_is_numbering_system(const char *text, size_t len) {
  for (size_t i = 0; i < sizeof(nf_numbering_systems) / sizeof(nf_numbering_systems[0]); i++)
    if (strlen(nf_numbering_systems[i]) == len && memcmp(nf_numbering_systems[i], text, len) == 0) return true;
  return false;
}

static bool nf_is_simple_unit(const char *text, size_t len) {
  for (size_t i = 0; i < sizeof(nf_units) / sizeof(nf_units[0]); i++)
    if (strlen(nf_units[i]) == len && memcmp(nf_units[i], text, len) == 0) return true;
  return false;
}

static bool nf_is_unit(const char *text, size_t len) {
  if (nf_is_simple_unit(text, len)) return true;
  for (size_t i = 0; i + 5 <= len; i++) {
    if (memcmp(text + i, "-per-", 5) != 0) continue;
    if (nf_is_simple_unit(text, i) && nf_is_simple_unit(text + i + 5, len - i - 5)) return true;
  }
  return false;
}

static int nf_currency_digits(const char *code) {
  static const char zero[] = "BIF CLP DJF GNF ISK JPY KMF KRW PYG RWF UGX UYI VND VUV XAF XOF XPF ";
  static const char three[] = "BHD IQD JOD KWD LYD OMR TND ";
  static const char four[] = "CLF UYW ";
  char key[5] = { code[0], code[1], code[2], ' ', 0 };
  if (strstr(zero, key)) return 0;
  if (strstr(three, key)) return 3;
  if (strstr(four, key)) return 4;
  return 2;
}

static uint64_t nf_pack(const intl_number_t *n) {
  return (uint64_t)n->min_int | (uint64_t)n->min_frac << 5 | (uint64_t)n->max_frac << 12 |
    (uint64_t)n->min_sig << 19 | (uint64_t)n->max_sig << 24 | (uint64_t)n->rounding_type << 29 |
    (uint64_t)n->rounding_mode << 31 | (uint64_t)n->increment << 35 | (uint64_t)n->strip << 39 |
    (uint64_t)n->grouping << 40 | (uint64_t)n->sign_display << 42 | (uint64_t)n->notation << 45 |
    (uint64_t)n->compact_long << 47 | (uint64_t)n->style << 48 | (uint64_t)n->currency_display << 50 |
    (uint64_t)n->accounting << 52 | (uint64_t)n->unit_display << 53;
}

static void nf_unpack(uint64_t bits, intl_number_t *n) {
  #define FIELD(shift, width) (int)((bits >> (shift)) & ((UINT64_C(1) << (width)) - 1))
  n->min_int = FIELD(0, 5);
  n->min_frac = FIELD(5, 7);
  n->max_frac = FIELD(12, 7);
  n->min_sig = FIELD(19, 5);
  n->max_sig = FIELD(24, 5);
  n->rounding_type = FIELD(29, 2);
  n->rounding_mode = FIELD(31, 4);
  n->increment = FIELD(35, 4);
  n->strip = FIELD(39, 1);
  n->grouping = FIELD(40, 2);
  n->sign_display = FIELD(42, 3);
  n->notation = FIELD(45, 2);
  n->compact_long = FIELD(47, 1);
  n->style = FIELD(48, 2);
  n->currency_display = FIELD(50, 2);
  n->accounting = FIELD(52, 1);
  n->unit_display = FIELD(53, 2);
  #undef FIELD
}

static void nf_store(ant_t *js, ant_value_t state, const intl_number_t *n) {
  uint64_t bits = nf_pack(n);
  js_set(js, state, "lo", Ant_Value_FromNumber((double)(uint32_t)bits));
  js_set(js, state, "hi", Ant_Value_FromNumber((double)(uint32_t)(bits >> 32)));
}

static uint64_t nf_load(ant_t *js, ant_value_t state, intl_number_t *n) {
  uint64_t lo = (uint64_t)Ant_Value_AsNumberUnchecked(js_get(js, state, "lo"));
  uint64_t hi = (uint64_t)Ant_Value_AsNumberUnchecked(js_get(js, state, "hi"));
  uint64_t bits = lo | hi << 32;
  if (n) nf_unpack(bits, n);
  return bits;
}

ant_value_t intl_read_digit_options(ant_t *js, ant_value_t options, int mnfd_default, int mxfd_default, bool compact, intl_number_t *n) {
  ant_value_t status = intl_option_number(js, options, "minimumIntegerDigits", 1, 21, 1, &n->min_int);
  if (is_err(status)) return status;

  ant_value_t mnfd = intl_option(js, options, "minimumFractionDigits");
  if (is_err(mnfd)) return mnfd;
  ant_value_t mxfd = intl_option(js, options, "maximumFractionDigits");
  if (is_err(mxfd)) return mxfd;
  ant_value_t mnsd = intl_option(js, options, "minimumSignificantDigits");
  if (is_err(mnsd)) return mnsd;
  ant_value_t mxsd = intl_option(js, options, "maximumSignificantDigits");
  if (is_err(mxsd)) return mxsd;

  int increment, priority;
  status = intl_option_number(js, options, "roundingIncrement", 1, 5000, 1, &increment);
  if (is_err(status)) return status;

  n->increment = -1;
  for (int i = 0; i < (int)(sizeof(nf_increments) / sizeof(nf_increments[0])); i++)
    if (nf_increments[i] == increment) n->increment = i;
  if (n->increment < 0) return js_mkerr_typed(js, JS_ERR_RANGE, "roundingIncrement value is out of range");

  status = intl_option_enum(js, options, "roundingMode", nf_rounding_modes, 9, 6, &n->rounding_mode);
  if (is_err(status)) return status;
  status = intl_option_enum(js, options, "roundingPriority", nf_priorities, 3, 0, &priority);
  if (is_err(status)) return status;
  status = intl_option_enum(js, options, "trailingZeroDisplay", nf_trailing, 2, 0, &n->strip);
  if (is_err(status)) return status;

  if (increment != 1) mxfd_default = mnfd_default;

  bool has_sd = vtype(mnsd) != kTypeUndefined || vtype(mxsd) != kTypeUndefined;
  bool has_fd = vtype(mnfd) != kTypeUndefined || vtype(mxfd) != kTypeUndefined;
  bool need_sd = true, need_fd = true;
  if (priority == 0) {
    need_sd = has_sd;
    if (need_sd || (!has_fd && compact)) need_fd = false;
  }

  n->min_sig = 1;
  n->max_sig = 21;
  n->min_frac = mnfd_default;
  n->max_frac = mxfd_default;

  if (need_sd && has_sd) {
    status = intl_default_number(js, mnsd, 1, 21, 1, &n->min_sig);
    if (is_err(status)) return status;
    status = intl_default_number(js, mxsd, n->min_sig, 21, 21, &n->max_sig);
    if (is_err(status)) return status;
  }

  if (need_fd && has_fd) {
    int min_frac, max_frac;
    status = intl_default_number(js, mnfd, 0, 100, INTL_OPTION_UNSET, &min_frac);
    if (is_err(status)) return status;
    status = intl_default_number(js, mxfd, 0, 100, INTL_OPTION_UNSET, &max_frac);
    if (is_err(status)) return status;

    if (min_frac == INTL_OPTION_UNSET) min_frac = mnfd_default < max_frac ? mnfd_default : max_frac;
    else if (max_frac == INTL_OPTION_UNSET) max_frac = mxfd_default > min_frac ? mxfd_default : min_frac;
    else if (min_frac > max_frac) return js_mkerr_typed(js, JS_ERR_RANGE, "maximumFractionDigits value is out of range");

    n->min_frac = min_frac;
    n->max_frac = max_frac;
  }

  if (!need_sd && !need_fd) {
    n->min_frac = 0;
    n->max_frac = 0;
    n->min_sig = 1;
    n->max_sig = 2;
    n->rounding_type = ROUND_MORE;
  } else if (priority == 1) n->rounding_type = ROUND_MORE;
  else if (priority == 2) n->rounding_type = ROUND_LESS;
  else n->rounding_type = has_sd ? ROUND_SIGNIFICANT : ROUND_FRACTION;

  if (increment != 1) {
    if (n->rounding_type != ROUND_FRACTION)
      return js_mkerr_typed(js, JS_ERR_TYPE, "roundingIncrement requires fraction digit rounding");
    if (n->max_frac != n->min_frac)
      return js_mkerr_typed(js, JS_ERR_RANGE, "roundingIncrement requires equal fraction digits");
  }

  return Ant_Value_Undefined;
}

static void nf_resolved_digits(ant_t *js, ant_value_t obj, const intl_number_t *n) {
  js_set(js, obj, "minimumIntegerDigits", Ant_Value_FromNumber(n->min_int));
  if (n->rounding_type != ROUND_SIGNIFICANT) {
    js_set(js, obj, "minimumFractionDigits", Ant_Value_FromNumber(n->min_frac));
    js_set(js, obj, "maximumFractionDigits", Ant_Value_FromNumber(n->max_frac));
  }
  if (n->rounding_type != ROUND_FRACTION) {
    js_set(js, obj, "minimumSignificantDigits", Ant_Value_FromNumber(n->min_sig));
    js_set(js, obj, "maximumSignificantDigits", Ant_Value_FromNumber(n->max_sig));
  }
}

static void nf_resolved_rounding(ant_t *js, ant_value_t obj, const intl_number_t *n) {
  int priority = n->rounding_type == ROUND_MORE ? 1 : n->rounding_type == ROUND_LESS ? 2 : 0;
  js_set(js, obj, "roundingIncrement", Ant_Value_FromNumber(nf_increments[n->increment]));
  js_set(js, obj, "roundingMode", intl_str(js, nf_rounding_modes[n->rounding_mode]));
  js_set(js, obj, "roundingPriority", intl_str(js, nf_priorities[priority]));
  js_set(js, obj, "trailingZeroDisplay", intl_str(js, nf_trailing[n->strip]));
}

ant_value_t intl_resolve_numbering(ant_t *js, ant_value_t options, intl_resolved_t *resolved, ant_value_t *data_locale, ant_value_t *numbering) {
  ant_value_t requested;
  ant_value_t status = intl_option_string(js, options, "numberingSystem", &requested);
  if (is_err(status)) return status;

  if (vtype(requested) == kTypeString) {
    size_t len = 0;
    const char *text = js_getstr(js, requested, &len);
    if (!intl_is_type_sequence(text, len))
      return js_mkerr_typed(js, JS_ERR_RANGE, "Invalid numberingSystem");
    if (!intl_is_numbering_system(text, len)) requested = Ant_Value_Undefined;
  }

  ant_value_t extension = intl_locale_keyword(js, resolved->requested, ANT_INTL_LOCALE_NUMBERING_SYSTEM);
  if (vtype(extension) == kTypeString) {
    size_t len = 0;
    const char *text = js_getstr(js, extension, &len);
    if (!intl_is_numbering_system(text, len)) extension = Ant_Value_Undefined;
  }

  *numbering = js_mkstr(js, "latn", 4);
  *data_locale = resolved->locale;
  bool from_extension = false;
  if (vtype(extension) == kTypeString) {
    *numbering = extension;
    from_extension = true;
  }
  if (vtype(requested) == kTypeString) {
    size_t a_len = 0, b_len = 0;
    const char *a = js_getstr(js, requested, &a_len);
    const char *b = js_getstr(js, *numbering, &b_len);
    if (!from_extension || a_len != b_len || memcmp(a, b, a_len) != 0) from_extension = false;
    *numbering = requested;
  }

  if (!intl_str_is(js, *numbering, "latn") || from_extension)
    *data_locale = intl_locale_with_keyword(js, resolved->locale, ANT_INTL_LOCALE_NUMBERING_SYSTEM, *numbering);
  if (from_extension) resolved->locale = *data_locale;
  return Ant_Value_Undefined;
}

typedef struct {
  intl_number_t n;
  ant_value_t data, unit;
  uint32_t currency;
  bool simple;
} nf_once_t;

static ant_value_t nf_init(ant_t *js, ant_value_t obj, ant_value_t locales, ant_value_t options_arg, nf_once_t *once) {
  intl_resolved_t resolved;
  ant_value_t list = intl_resolve(js, locales, &resolved);
  if (is_err(list)) return list;

  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, resolved.locale);
  GC_ROOT_PIN(js, resolved.requested);
  ant_value_t data_locale = Ant_Value_Undefined, numbering = Ant_Value_Undefined;
  ant_value_t currency = Ant_Value_Undefined, unit = Ant_Value_Undefined;
  intl_number_t n = {0};

  ant_value_t options = intl_coerce_options(js, options_arg);
  ant_value_t status = options;
  if (!is_err(status)) status = intl_locale_matcher(js, options);
  if (!is_err(status)) status = intl_resolve_numbering(js, options, &resolved, &data_locale, &numbering);
  GC_ROOT_PIN(js, data_locale);
  GC_ROOT_PIN(js, numbering);

  if (!is_err(status)) status = intl_option_enum(js, options, "style", nf_styles, 4, 0, &n.style);
  if (!is_err(status)) status = intl_option_string(js, options, "currency", &currency);
  GC_ROOT_PIN(js, currency);
  char code[4] = "XXX";
  if (!is_err(status) && vtype(currency) == kTypeString) {
    size_t len = 0;
    const char *text = js_getstr(js, currency, &len);
    bool valid = len == 3;
    for (size_t i = 0; valid && i < 3; i++) {
      char c = text[i];
      if (c >= 'a' && c <= 'z') c = (char)(c - 32);
      valid = c >= 'A' && c <= 'Z';
      code[i] = c;
    }
    if (!valid) status = js_mkerr_typed(js, JS_ERR_RANGE, "Invalid currency code");
  } else if (!is_err(status) && n.style == STYLE_CURRENCY)
    status = js_mkerr_typed(js, JS_ERR_TYPE, "Currency code is required with currency style");

  if (!is_err(status)) status = intl_option_enum(js, options, "currencyDisplay", nf_currency_displays, 4, 0, &n.currency_display);
  if (!is_err(status)) status = intl_option_enum(js, options, "currencySign", nf_currency_signs, 2, 0, &n.accounting);
  if (!is_err(status)) status = intl_option_string(js, options, "unit", &unit);
  GC_ROOT_PIN(js, unit);
  if (!is_err(status) && vtype(unit) == kTypeString) {
    size_t len = 0;
    const char *text = js_getstr(js, unit, &len);
    if (!nf_is_unit(text, len)) status = js_mkerr_typed(js, JS_ERR_RANGE, "Invalid unit argument");
  } else if (!is_err(status) && n.style == STYLE_UNIT)
    status = js_mkerr_typed(js, JS_ERR_TYPE, "Unit is required with unit style");
  if (!is_err(status)) status = intl_option_enum(js, options, "unitDisplay", nf_unit_displays, 3, 0, &n.unit_display);
  if (!is_err(status)) status = intl_option_enum(js, options, "notation", nf_notations, 4, 0, &n.notation);

  int mnfd_default = 0, mxfd_default = n.style == STYLE_PERCENT ? 0 : 3;
  if (n.style == STYLE_CURRENCY && n.notation == NOTATION_STANDARD) mnfd_default = mxfd_default = nf_currency_digits(code);
  if (!is_err(status)) status = intl_read_digit_options(js, options, mnfd_default, mxfd_default, n.notation == NOTATION_COMPACT, &n);
  if (!is_err(status)) status = intl_option_enum(js, options, "compactDisplay", nf_compact_displays, 2, 0, &n.compact_long);
  if (n.notation != NOTATION_COMPACT) n.compact_long = 0;

  n.grouping = n.notation == NOTATION_COMPACT ? GROUPING_MIN2 : GROUPING_AUTO;
  if (!is_err(status)) {
    ant_value_t grouping = intl_option(js, options, "useGrouping");
    if (is_err(grouping)) status = grouping;
    else if (vtype(grouping) == kTypeBool) n.grouping = grouping == Ant_Value_True ? GROUPING_ALWAYS : GROUPING_FALSE;
    else if (vtype(grouping) != kTypeUndefined) {
      if (!js_truthy(js, grouping)) n.grouping = GROUPING_FALSE;
      else {
        ant_value_t text = intl_to_string(js, grouping);
        if (is_err(text)) status = text;
        else if (intl_str_is(js, text, "min2")) n.grouping = GROUPING_MIN2;
        else if (intl_str_is(js, text, "auto")) n.grouping = GROUPING_AUTO;
        else if (intl_str_is(js, text, "always")) n.grouping = GROUPING_ALWAYS;
        else if (!intl_str_is(js, text, "true") && !intl_str_is(js, text, "false"))
          status = js_mkerr_typed(js, JS_ERR_RANGE, "Invalid useGrouping value");
      }
    }
  }
  if (!is_err(status)) status = intl_option_enum(js, options, "signDisplay", nf_sign_displays, 5, 0, &n.sign_display);

  if (is_err(status)) {
    GC_ROOT_RESTORE(js, mark);
    return status;
  }

  bool simple = n.style == STYLE_DECIMAL && n.notation == NOTATION_STANDARD && n.rounding_type == ROUND_FRACTION &&
    n.rounding_mode == 6 && n.increment == 0 && !n.strip && n.sign_display == 0 &&
    (n.grouping == GROUPING_AUTO || n.grouping == GROUPING_FALSE) &&
    (intl_str_is(js, data_locale, "en") || intl_str_is(js, data_locale, "en-US"));
  if (once) {
    once->n = n;
    once->data = data_locale;
    once->unit = n.style == STYLE_UNIT ? unit : Ant_Value_Undefined;
    once->currency = n.style == STYLE_CURRENCY
      ? (uint32_t)(unsigned char)code[0] << 16 | (uint32_t)(unsigned char)code[1] << 8 | (unsigned char)code[2] : 0;
    once->simple = simple;
    GC_ROOT_RESTORE(js, mark);
    return Ant_Value_Undefined;
  }

  ant_value_t state = intl_state(obj, BRAND_INTL_NUMBERFORMAT);
  js_set(js, state, "locale", resolved.locale);
  js_set(js, state, "data", data_locale);
  js_set(js, state, "nu", numbering);
  if (n.style == STYLE_CURRENCY) js_set(js, state, "currency", js_mkstr(js, code, 3));
  if (n.style == STYLE_UNIT) js_set(js, state, "unit", unit);
  nf_store(js, state, &n);

  double fast = 0;
  if (simple) fast = 1 + n.min_int * 2.0 + n.min_frac * 64.0 + n.max_frac * 8192.0 + (n.grouping == GROUPING_FALSE ? 1048576.0 : 0);
  js_set_slot(state, SLOT_DATA, Ant_Value_FromNumber(fast));

  GC_ROOT_RESTORE(js, mark);
  return obj;
}

static ant_value_t nf_text(ant_t *js, ant_value_t value) {
  ant_value_t prim = js_to_primitive(js, value, 2);
  if (is_err(prim)) return prim;

  uint8_t type = vtype(prim);
  if (type == kTypeBigInt) return js_tostring_val(js, prim);
  if (type == kTypeString) {
    size_t len = 0;
    const char *text = js_getstr(js, prim, &len);
    size_t start = 0, end = len, trimmed;
    while (start < end && (trimmed = ant_js_trim_prefix_len(text + start, end - start))) start += trimmed;
    while (end > start && (trimmed = ant_js_trim_suffix_len(text + start, end - start))) end -= trimmed;

    bool decimal = end > start, digits = false;
    size_t i = start;
    if (i < end && (text[i] == '+' || text[i] == '-')) i++;
    for (; decimal && i < end; i++) {
      char c = text[i];
      if (c >= '0' && c <= '9') digits = true;
      else if (c != '.' && c != 'e' && c != 'E' && c != '+' && c != '-') decimal = false;
    }
    if (decimal && digits) {
      ant_value_t number = js_to_numeric(js, prim);
      if (is_err(number)) return number;
      double parsed = Ant_Value_AsNumberUnchecked(number);
      if (parsed == parsed && isfinite(parsed)) return js_mkstr(js, text + start, end - start);
    }

    char radix = end - start > 2 && text[start] == '0' ? (char)(text[start + 1] | 0x20) : 0;
    if (radix == 'x' || radix == 'o' || radix == 'b') {
      ant_value_t exact = bigint_from_string_literal(js, prim);
      if (vtype(exact) == kTypeBigInt) return js_tostring_val(js, exact);
    }
  }

  ant_value_t number = js_to_numeric(js, prim);
  if (is_err(number)) return number;
  if (vtype(number) == kTypeBigInt) return js_tostring_val(js, number);

  double d = Ant_Value_AsNumberUnchecked(number);
  if (d == 0 && signbit(d)) return js_mkstr(js, "-0", 2);

  char buf[64];
  size_t len = js_number_to_chars(number, buf, sizeof(buf));
  return js_mkstr(js, buf, len);
}

static bool nf_text_is_nan(ant_t *js, ant_value_t text) {
  return intl_str_is(js, text, "NaN");
}

static ant_value_t nf_parts_array(ant_t *js, ant_intl_out_t *out, bool with_source, ant_value_t unit) {
  size_t text_len = 0;
  const char *text = ant_intl_out_text(out, &text_len);
  static const char *const sources[] = {
#define INTL_PART_SOURCE(id, name) [ANT_INTL_SOURCE_##id] = name,
#include "intl/parts.h"
  };

  GC_ROOT_SAVE(mark, js);
  ant_value_t result = Ant_Array_Create(js);
  GC_ROOT_PIN(js, result);
  size_t count = ant_intl_out_part_count(out);
  for (size_t i = 0; i < count; i++) {
    uint32_t start, end;
    uint8_t source;
    uint8_t kind = ant_intl_out_part(out, i, &start, &end, &source);
    ant_value_t part = intl_make_part(js, intl_part_name(kind), js_mkstr(js, text + start, end - start));
    js_arr_push(js, result, part);
    if (with_source) js_set(js, part, "source", intl_str(js, sources[source & 3]));
    if (vtype(unit) == kTypeString && kind != ANT_INTL_PART_LITERAL) js_set(js, part, "unit", unit);
  }
  GC_ROOT_RESTORE(js, mark);
  return result;
}

ant_value_t intl_out_parts(ant_t *js, ant_intl_out_t *out, bool with_source, ant_value_t unit) {
  ant_value_t result = nf_parts_array(js, out, with_source, unit);
  ant_intl_out_free(out);
  return result;
}

static uint32_t nf_currency_code(ant_t *js, ant_value_t state) {
  ant_value_t currency = js_get(js, state, "currency");
  if (vtype(currency) != kTypeString) return 0;
  const char *code = js_getstr(js, currency, NULL);
  return (uint32_t)(unsigned char)code[0] << 16 | (uint32_t)(unsigned char)code[1] << 8 | (unsigned char)code[2];
}

static ant_intl_out_t *nf_call(ant_t *js, ant_value_t state, ant_value_t text, ant_value_t end_text) {
  size_t locale_len = 0, unit_len = 0, text_len = 0, end_len = 0;
  const char *locale = js_getstr(js, js_get(js, state, "data"), &locale_len);
  ant_value_t unit_value = js_get(js, state, "unit");
  const char *unit = vtype(unit_value) == kTypeString ? js_getstr(js, unit_value, &unit_len) : NULL;
  const char *value = js_getstr(js, text, &text_len);
  uint64_t bits = nf_load(js, state, NULL);
  uint32_t currency = nf_currency_code(js, state);

  if (vtype(end_text) != kTypeString)
    return ant_intl_number_format(locale, locale_len, bits, currency, unit, unit_len, value, text_len);
  const char *end = js_getstr(js, end_text, &end_len);
  return ant_intl_number_format_range(locale, locale_len, bits, currency, unit, unit_len, value, text_len, end, end_len);
}

static ant_value_t nf_format_value(ant_t *js, ant_value_t state, ant_value_t value, bool parts) {
  ant_value_t fast_value = js_get_slot(state, SLOT_DATA);
  uint32_t fast = vtype(fast_value) == kTypeNumber ? (uint32_t)Ant_Value_AsNumberUnchecked(fast_value) : 0;
  if (!parts && vtype(value) == kTypeNumber && (fast & 1)) {
    ant_number_locale_t format = {
      .min_integer = (uint8_t)((fast >> 1) & 31), .min_fraction = (uint8_t)((fast >> 6) & 127),
      .max_fraction = (uint8_t)((fast >> 13) & 127), .ungrouped = (fast >> 20) & 1,
    };
    char buf[ANT_NUMBER_LOCALE_CHARS];
    size_t len = Ant_Number_FormatLocale(Ant_Value_AsNumberUnchecked(value), &format, buf, sizeof(buf));
    if (len) return js_mkstr(js, buf, len);
  }

  ant_value_t text = nf_text(js, value);
  if (is_err(text)) return text;

  ant_intl_out_t *out = nf_call(js, state, text, Ant_Value_Undefined);
  if (!out) return js_mkerr(js, "number formatting failed");
  return parts ? intl_out_parts(js, out, false, Ant_Value_Undefined) : intl_out_take(js, out);
}

uint64_t intl_default_number_bits(void) {
  intl_number_t n = { .min_int = 1, .max_frac = 3, .min_sig = 1, .max_sig = 21, .rounding_mode = 6, .grouping = GROUPING_AUTO };
  return nf_pack(&n);
}

ant_value_t intl_number_format_default(ant_t *js, ant_value_t locale, ant_value_t value, bool parts, ant_value_t unit) {
  intl_number_t n = { .min_int = 1, .max_frac = 3, .min_sig = 1, .max_sig = 21, .rounding_mode = 6, .grouping = GROUPING_AUTO };
  ant_value_t text = nf_text(js, value);
  if (is_err(text)) return text;

  size_t locale_len = 0, text_len = 0;
  const char *locale_text = js_getstr(js, locale, &locale_len);
  const char *value_text = js_getstr(js, text, &text_len);
  ant_intl_out_t *out = ant_intl_number_format(locale_text, locale_len, nf_pack(&n), 0, NULL, 0, value_text, text_len);
  if (!out) return js_mkerr(js, "number formatting failed");
  return parts ? intl_out_parts(js, out, false, unit) : intl_out_take(js, out);
}

static ant_value_t numberformat_constructor(ant_params_t) {
  ant_value_t new_target = vtype(call_new_target) == kTypeUndefined ? call_func : call_new_target;
  ant_value_t obj = intl_new_object(js, js->builtins.intl_numberformat_proto, new_target, BRAND_INTL_NUMBERFORMAT);
  if (is_err(obj)) return obj;

  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, obj);
  ant_value_t result = nf_init(js, obj, nargs > 0 ? args[0] : Ant_Value_Undefined, nargs > 1 ? args[1] : Ant_Value_Undefined, NULL);
  if (!is_err(result)) result = intl_chain(js, call_this, obj, call_new_target, js->builtins.intl_numberformat_proto);
  GC_ROOT_RESTORE(js, mark);
  return result;
}

static ant_value_t numberformat_bound_format(ant_params_t) {
  ant_value_t state = js_func_data(call_func);
  if (!is_object_type(state)) return intl_incompatible(js, "format");
  return nf_format_value(js, state, nargs > 0 ? args[0] : Ant_Value_Undefined, false);
}

static ant_value_t numberformat_get_format(ant_params_t) {
  if (is_object_type(call_this)) {
    ant_value_t cached = js_get_slot(call_this, SLOT_AUX);
    if (vtype(cached) == kTypeFunction && js_check_brand(call_this, BRAND_INTL_NUMBERFORMAT)) return cached;
  }

  ant_value_t state = intl_unwrap(js, call_this, BRAND_INTL_NUMBERFORMAT, js->builtins.intl_numberformat_proto);
  if (!is_object_type(state)) return intl_incompatible(js, "get Intl.NumberFormat.prototype.format");

  ant_value_t bound = js_get(js, state, "bound");
  if (vtype(bound) != kTypeUndefined) return bound;

  bound = Ant_Function_CreateWithData(js, numberformat_bound_format, "", 1, state);
  if (is_err(bound)) return bound;
  js_set(js, state, "bound", bound);
  if (js_check_brand(call_this, BRAND_INTL_NUMBERFORMAT)) js_set_slot_wb(js, call_this, SLOT_AUX, bound);
  return bound;
}

static ant_value_t numberformat_format_to_parts(ant_params_t) {
  ant_value_t state = intl_state(call_this, BRAND_INTL_NUMBERFORMAT);
  if (!is_object_type(state)) return intl_incompatible(js, "Intl.NumberFormat.prototype.formatToParts");
  return nf_format_value(js, state, nargs > 0 ? args[0] : Ant_Value_Undefined, true);
}

static ant_value_t nf_range(ant_t *js, ant_value_t self, ant_args_t, bool parts, const char *method) {
  ant_value_t state = intl_state(self, BRAND_INTL_NUMBERFORMAT);
  if (!is_object_type(state)) return intl_incompatible(js, method);
  if (nargs < 2 || vtype(args[0]) == kTypeUndefined || vtype(args[1]) == kTypeUndefined)
    return js_mkerr_typed(js, JS_ERR_TYPE, "%s requires a start and an end", method);

  ant_value_t start = nf_text(js, args[0]);
  if (is_err(start)) return start;
  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, start);
  ant_value_t end = nf_text(js, args[1]);
  GC_ROOT_PIN(js, end);

  ant_value_t result;
  if (is_err(end)) result = end;
  else if (nf_text_is_nan(js, start) || nf_text_is_nan(js, end))
    result = js_mkerr_typed(js, JS_ERR_RANGE, "Invalid number range");
  else {
    ant_intl_out_t *out = nf_call(js, state, start, end);
    if (!out) result = js_mkerr(js, "number formatting failed");
    else result = parts ? intl_out_parts(js, out, true, Ant_Value_Undefined) : intl_out_take(js, out);
  }
  GC_ROOT_RESTORE(js, mark);
  return result;
}

static ant_value_t numberformat_format_range(ant_params_t) {
  return nf_range(js, call_this, args, nargs, false, "Intl.NumberFormat.prototype.formatRange");
}

static ant_value_t numberformat_format_range_to_parts(ant_params_t) {
  return nf_range(js, call_this, args, nargs, true, "Intl.NumberFormat.prototype.formatRangeToParts");
}

static ant_value_t numberformat_resolved_options(ant_params_t) {
  ant_value_t state = intl_unwrap(js, call_this, BRAND_INTL_NUMBERFORMAT, js->builtins.intl_numberformat_proto);
  if (!is_object_type(state)) return intl_incompatible(js, "Intl.NumberFormat.prototype.resolvedOptions");

  intl_number_t n;
  nf_load(js, state, &n);
  GC_ROOT_SAVE(mark, js);
  ant_value_t obj = Ant_Object_Create(js);
  GC_ROOT_PIN(js, obj);
  js_set(js, obj, "locale", js_get(js, state, "locale"));
  js_set(js, obj, "numberingSystem", js_get(js, state, "nu"));
  js_set(js, obj, "style", intl_str(js, nf_styles[n.style]));
  if (n.style == STYLE_CURRENCY) {
    js_set(js, obj, "currency", js_get(js, state, "currency"));
    js_set(js, obj, "currencyDisplay", intl_str(js, nf_currency_displays[n.currency_display]));
    js_set(js, obj, "currencySign", intl_str(js, nf_currency_signs[n.accounting]));
  }
  if (n.style == STYLE_UNIT) {
    js_set(js, obj, "unit", js_get(js, state, "unit"));
    js_set(js, obj, "unitDisplay", intl_str(js, nf_unit_displays[n.unit_display]));
  }
  nf_resolved_digits(js, obj, &n);
  js_set(js, obj, "useGrouping", n.grouping == GROUPING_FALSE ? Ant_Value_False : intl_str(js, nf_groupings[n.grouping]));
  js_set(js, obj, "notation", intl_str(js, nf_notations[n.notation]));
  if (n.notation == NOTATION_COMPACT) js_set(js, obj, "compactDisplay", intl_str(js, nf_compact_displays[n.compact_long]));
  js_set(js, obj, "signDisplay", intl_str(js, nf_sign_displays[n.sign_display]));
  nf_resolved_rounding(js, obj, &n);
  GC_ROOT_RESTORE(js, mark);
  return obj;
}

bool Ant_Intl_NumberFormatIsDefault(ant_t *js, ant_value_t locales, ant_value_t options) {
  static _Thread_local struct {
    char tag[24];
    uint8_t len;
    bool plain;
  } memo;

  if (vtype(options) != kTypeUndefined) return false;
  if (vtype(locales) == kTypeUndefined) return true;
  if (vtype(locales) != kTypeString) return false;
  size_t len = 0;
  const char *text = js_getstr(js, locales, &len);
  if (len == 0 || len >= sizeof(memo.tag)) return false;
  if (memo.len == len && memcmp(memo.tag, text, len) == 0) return memo.plain;

  intl_resolved_t resolved;
  ant_value_t list = intl_resolve(js, locales, &resolved);
  if (is_err(list)) return false;
  bool plain = (intl_str_is(js, resolved.locale, "en") || intl_str_is(js, resolved.locale, "en-US")) &&
    vtype(intl_locale_keyword(js, resolved.requested, ANT_INTL_LOCALE_NUMBERING_SYSTEM)) != kTypeString;

  text = js_getstr(js, locales, &len);
  memcpy(memo.tag, text, len);
  memo.len = (uint8_t)len;
  memo.plain = plain;
  return plain;
}

ant_value_t Ant_Intl_NumberToLocaleString(ant_t *js, ant_value_t value, ant_value_t locales, ant_value_t options) {
  nf_once_t once;
  ant_value_t status = nf_init(js, Ant_Value_Undefined, locales, options, &once);
  if (is_err(status)) return status;

  if (once.simple && vtype(value) == kTypeNumber) {
    ant_number_locale_t format = {
      .min_integer = (uint8_t)once.n.min_int, .min_fraction = (uint8_t)once.n.min_frac,
      .max_fraction = (uint8_t)once.n.max_frac, .ungrouped = once.n.grouping == GROUPING_FALSE,
    };
    char buf[ANT_NUMBER_LOCALE_CHARS];
    size_t len = Ant_Number_FormatLocale(Ant_Value_AsNumberUnchecked(value), &format, buf, sizeof(buf));
    if (len) return js_mkstr(js, buf, len);
  }

  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, once.data);
  GC_ROOT_PIN(js, once.unit);
  ant_value_t text = nf_text(js, value);
  ant_value_t result = text;
  if (!is_err(text)) {
    size_t locale_len = 0, unit_len = 0, text_len = 0;
    const char *locale = js_getstr(js, once.data, &locale_len);
    const char *unit = vtype(once.unit) == kTypeString ? js_getstr(js, once.unit, &unit_len) : NULL;
    const char *number = js_getstr(js, text, &text_len);
    ant_intl_out_t *out = ant_intl_number_format(locale, locale_len, nf_pack(&once.n), once.currency, unit, unit_len, number, text_len);
    result = out ? intl_out_take(js, out) : js_mkerr(js, "number formatting failed");
  }
  GC_ROOT_RESTORE(js, mark);
  return result;
}

static const char *const pr_types[] = {
#define INTL_PR_TYPE(name) name,
#include "intl/number.h"
};
static const char *const pr_categories[] = {
#define INTL_PR_CATEGORY(name) name,
#include "intl/number.h"
};

static ant_value_t pluralrules_constructor(ant_params_t) {
  if (vtype(call_new_target) == kTypeUndefined)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Constructor Intl.PluralRules requires 'new'");

  ant_value_t obj = intl_new_object(js, js->builtins.intl_pluralrules_proto, call_new_target, BRAND_INTL_PLURALRULES);
  if (is_err(obj)) return obj;

  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, obj);
  intl_resolved_t resolved;
  ant_value_t status = intl_resolve(js, nargs > 0 ? args[0] : Ant_Value_Undefined, &resolved);
  GC_ROOT_PIN(js, resolved.locale);

  intl_number_t n = {0};
  int type = 0;
  ant_value_t options = Ant_Value_Undefined;
  if (!is_err(status)) status = options = intl_coerce_options(js, nargs > 1 ? args[1] : Ant_Value_Undefined);
  if (!is_err(status)) status = intl_locale_matcher(js, options);
  if (!is_err(status)) status = intl_option_enum(js, options, "type", pr_types, 2, 0, &type);
  if (!is_err(status)) status = intl_option_enum(js, options, "notation", nf_notations, 4, 0, &n.notation);
  if (!is_err(status)) status = intl_option_enum(js, options, "compactDisplay", nf_compact_displays, 2, 0, &n.compact_long);
  if (!is_err(status)) status = intl_read_digit_options(js, options, 0, 3, n.notation == NOTATION_COMPACT, &n);
  if (is_err(status)) {
    GC_ROOT_RESTORE(js, mark);
    return status;
  }

  if (n.notation != NOTATION_COMPACT) n.compact_long = 0;
  n.grouping = GROUPING_AUTO;
  ant_value_t state = intl_state(obj, BRAND_INTL_PLURALRULES);
  js_set(js, state, "locale", resolved.locale);
  intl_state_set_int(js, state, "type", type);
  nf_store(js, state, &n);
  GC_ROOT_RESTORE(js, mark);
  return obj;
}

static ant_value_t pr_number_text(ant_t *js, ant_value_t value) {
  ant_value_t number = js_to_numeric(js, value);
  if (is_err(number)) return number;
  if (vtype(number) == kTypeBigInt)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Cannot convert a BigInt value to a number");

  double d = Ant_Value_AsNumberUnchecked(number);
  if (d == 0 && signbit(d)) return js_mkstr(js, "-0", 2);
  char buf[64];
  size_t len = js_number_to_chars(number, buf, sizeof(buf));
  return js_mkstr(js, buf, len);
}

static ant_value_t pluralrules_select(ant_params_t) {
  ant_value_t state = intl_state(call_this, BRAND_INTL_PLURALRULES);
  if (!is_object_type(state)) return intl_incompatible(js, "Intl.PluralRules.prototype.select");

  ant_value_t text = pr_number_text(js, nargs > 0 ? args[0] : Ant_Value_Undefined);
  if (is_err(text)) return text;

  size_t locale_len = 0, text_len = 0;
  const char *locale = js_getstr(js, js_get(js, state, "locale"), &locale_len);
  const char *value = js_getstr(js, text, &text_len);
  uint8_t category = ant_intl_plural_select(
    locale, locale_len, nf_load(js, state, NULL), intl_state_int(js, state, "type") == 1, value, text_len
  );
  return intl_str(js, pr_categories[category < 6 ? category : 5]);
}

static ant_value_t pluralrules_select_range(ant_params_t) {
  ant_value_t state = intl_state(call_this, BRAND_INTL_PLURALRULES);
  if (!is_object_type(state)) return intl_incompatible(js, "Intl.PluralRules.prototype.selectRange");
  if (nargs < 2 || vtype(args[0]) == kTypeUndefined || vtype(args[1]) == kTypeUndefined)
    return js_mkerr_typed(js, JS_ERR_TYPE, "selectRange requires a start and an end");

  ant_value_t start = pr_number_text(js, args[0]);
  if (is_err(start)) return start;
  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, start);
  ant_value_t end = pr_number_text(js, args[1]);
  GC_ROOT_PIN(js, end);

  ant_value_t result;
  if (is_err(end)) result = end;
  else if (nf_text_is_nan(js, start) || nf_text_is_nan(js, end))
    result = js_mkerr_typed(js, JS_ERR_RANGE, "Invalid number range");
  else {
    size_t locale_len = 0, start_len = 0, end_len = 0;
    const char *locale = js_getstr(js, js_get(js, state, "locale"), &locale_len);
    const char *start_text = js_getstr(js, start, &start_len);
    const char *end_text = js_getstr(js, end, &end_len);
    uint8_t category = ant_intl_plural_select_range(
      locale, locale_len, nf_load(js, state, NULL), intl_state_int(js, state, "type") == 1,
      start_text, start_len, end_text, end_len
    );
    result = intl_str(js, pr_categories[category < 6 ? category : 5]);
  }
  GC_ROOT_RESTORE(js, mark);
  return result;
}

static ant_value_t pluralrules_resolved_options(ant_params_t) {
  ant_value_t state = intl_state(call_this, BRAND_INTL_PLURALRULES);
  if (!is_object_type(state)) return intl_incompatible(js, "Intl.PluralRules.prototype.resolvedOptions");

  intl_number_t n;
  nf_load(js, state, &n);
  int type = intl_state_int(js, state, "type");

  GC_ROOT_SAVE(mark, js);
  ant_value_t obj = Ant_Object_Create(js);
  GC_ROOT_PIN(js, obj);
  ant_value_t locale = js_get(js, state, "locale");
  js_set(js, obj, "locale", locale);
  js_set(js, obj, "type", intl_str(js, pr_types[type]));
  js_set(js, obj, "notation", intl_str(js, nf_notations[n.notation]));
  if (n.notation == NOTATION_COMPACT) js_set(js, obj, "compactDisplay", intl_str(js, nf_compact_displays[n.compact_long]));
  nf_resolved_digits(js, obj, &n);

  size_t locale_len = 0;
  const char *locale_text = js_getstr(js, locale, &locale_len);
  uint8_t mask = ant_intl_plural_categories(locale_text, locale_len, type == 1);
  ant_value_t categories = Ant_Array_Create(js);
  GC_ROOT_PIN(js, categories);
  for (int i = 0; i < 6; i++)
    if (mask & (1 << i)) js_arr_push(js, categories, intl_str(js, pr_categories[i]));
  js_set(js, obj, "pluralCategories", categories);
  nf_resolved_rounding(js, obj, &n);
  GC_ROOT_RESTORE(js, mark);
  return obj;
}

void intl_init_number(ant_t *js, ant_value_t intl) {
  ant_value_t proto = js->builtins.intl_numberformat_proto = Ant_Object_Create(js);
  js_set_getter_desc(js, proto, "format", 6, Ant_Function_CreateWithMeta(numberformat_get_format, "get format", 0, 0), JS_DESC_C);
  defmethod(js, proto, "formatToParts", 13, Ant_Function_CreateWithArity(numberformat_format_to_parts, 1));
  defmethod(js, proto, "formatRange", 11, Ant_Function_CreateWithArity(numberformat_format_range, 2));
  defmethod(js, proto, "formatRangeToParts", 18, Ant_Function_CreateWithArity(numberformat_format_range_to_parts, 2));
  defmethod(js, proto, "resolvedOptions", 15, Ant_Function_Create(numberformat_resolved_options));
  ant_value_t ctor = Ant_Function_CreateIntrinsicConstructor(js, numberformat_constructor, proto, "NumberFormat", 0);
  intl_define_class(js, intl, "NumberFormat", ctor, proto, "Intl.NumberFormat", true);

  ant_value_t rules_proto = js->builtins.intl_pluralrules_proto = Ant_Object_Create(js);
  defmethod(js, rules_proto, "select", 6, Ant_Function_CreateWithArity(pluralrules_select, 1));
  defmethod(js, rules_proto, "selectRange", 11, Ant_Function_CreateWithArity(pluralrules_select_range, 2));
  defmethod(js, rules_proto, "resolvedOptions", 15, Ant_Function_Create(pluralrules_resolved_options));
  ant_value_t rules_ctor = Ant_Function_CreateIntrinsicConstructor(js, pluralrules_constructor, rules_proto, "PluralRules", 0);
  intl_define_class(js, intl, "PluralRules", rules_ctor, rules_proto, "Intl.PluralRules", true);
}

#pragma clang attribute pop
#endif
