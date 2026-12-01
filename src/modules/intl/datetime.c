#ifdef ANT_HAVE_INTL
#include "intl_internal.h"

#include <math.h>
#include <time.h>

#include "modules/date.h"
#include "modules/process.h"

#ifdef ANT_HAVE_TEMPORAL
#include "../temporal/temporal_internal.h"
#endif

_Pragma("clang attribute push(__attribute__((minsize)), apply_to = function)")

enum { DT_ANY = 0, DT_DATE, DT_TIME, DT_YEAR_MONTH, DT_MONTH_DAY };
enum { DT_HOT_LOCALE = 0, DT_HOT_ZONE, DT_HOT_BITS, DT_HOT_EXPLICIT, DT_HOT_MODE };
enum { DT_ZONE_NAMED = 0, DT_ZONE_UTC, DT_ZONE_SYSTEM, DT_ZONE_FIXED };
enum { DT_DEFAULT_DATE = 0, DT_DEFAULT_TIME, DT_DEFAULT_ALL, DT_DEFAULT_YEAR_MONTH, DT_DEFAULT_MONTH_DAY, DT_DEFAULT_ZONED };

typedef struct {
  int weekday, era, year, month, day, day_period, hour, minute, second, fraction, zone;
  int date_style, time_style;
} intl_datetime_t;

static const char *const dt_text[] = {
#define INTL_DT_TEXT_WIDTH(name) name,
#include "intl/datetime.h"
};
static const char *const dt_numeric[] = {
#define INTL_DT_NUMERIC_WIDTH(name) name,
#include "intl/datetime.h"
};
static const char *const dt_month[] = {
#define INTL_DT_MONTH_WIDTH(name) name,
#include "intl/datetime.h"
};
static const char *const dt_zone_names[] = {
#define INTL_DT_ZONE_NAME(name) name,
#include "intl/datetime.h"
};
static const char *const dt_styles[] = {
#define INTL_DT_STYLE(name) name,
#include "intl/datetime.h"
};
static const char *const dt_hour_cycles[] = {
#define INTL_HOUR_CYCLE(name) name,
#include "intl/common.h"
};
static const char *const dt_matchers[] = {
#define INTL_DT_MATCHER(name) name,
#include "intl/datetime.h"
};

static const char dt_calendars[] = "gregory\0iso8601\0";

static uint64_t dt_pack(const intl_datetime_t *d) {
  return (uint64_t)d->weekday | (uint64_t)d->era << 2 | (uint64_t)d->year << 4 | (uint64_t)d->month << 6 |
    (uint64_t)d->day << 9 | (uint64_t)d->day_period << 11 | (uint64_t)d->hour << 13 | (uint64_t)d->minute << 15 |
    (uint64_t)d->second << 17 | (uint64_t)d->fraction << 19 | (uint64_t)d->zone << 21 |
    (uint64_t)d->date_style << 26 | (uint64_t)d->time_style << 29;
}

static void dt_unpack(uint64_t bits, intl_datetime_t *d) {
  #define FIELD(shift, width) (int)((bits >> (shift)) & ((UINT64_C(1) << (width)) - 1))
  d->weekday = FIELD(0, 2);
  d->era = FIELD(2, 2);
  d->year = FIELD(4, 2);
  d->month = FIELD(6, 3);
  d->day = FIELD(9, 2);
  d->day_period = FIELD(11, 2);
  d->hour = FIELD(13, 2);
  d->minute = FIELD(15, 2);
  d->second = FIELD(17, 2);
  d->fraction = FIELD(19, 2);
  d->zone = FIELD(21, 3);
  d->date_style = FIELD(26, 3);
  d->time_style = FIELD(29, 3);
  #undef FIELD
}

static bool dt_list_has(const char *list, const char *text, size_t len) {
  for (const char *item = list; *item; item += strlen(item) + 1)
    if (strlen(item) == len && memcmp(item, text, len) == 0) return true;
  return false;
}

static bool dt_parse_offset(const char *text, size_t len, int *minutes) {
  if (len < 3 || (text[0] != '+' && text[0] != '-')) return false;
  int digits[4] = {0};
  size_t at = 1, count = 0;
  for (; at < len && count < 4; at++) {
    if (text[at] == ':' && count == 2) continue;
    if (text[at] < '0' || text[at] > '9') return false;
    digits[count++] = text[at] - '0';
  }
  if (at != len || (count != 2 && count != 4)) return false;
  if (count == 4 && len == 6 && text[3] != ':') return false;
  if (count == 4 && len != 5 && len != 6) return false;
  if (count == 2 && len != 3) return false;

  int hours = digits[0] * 10 + digits[1], mins = digits[2] * 10 + digits[3];
  if (hours > 23 || mins > 59) return false;
  *minutes = (hours * 60 + mins) * (text[0] == '-' ? -1 : 1);
  return true;
}

static ant_value_t dt_system_zone(ant_t *js) {
#ifdef ANT_HAVE_TEMPORAL
  static _Thread_local struct {
    char zone[128];
    size_t len;
    uint32_t generation;
    bool valid;
  } cache;

  uint32_t generation = process_env_generation();
  if (cache.valid && cache.generation == generation) return js_mkstr(js, cache.zone, cache.len);

  char name[256];
  size_t len = temporal_system_time_zone(name, sizeof(name));
  ant_intl_out_t *out = ant_intl_time_zone_normalize(name, len, false);
  if (out) {
    size_t zone_len = 0;
    const char *zone = ant_intl_out_text(out, &zone_len);
    cache.valid = zone_len < sizeof(cache.zone);
    if (cache.valid) {
      memcpy(cache.zone, zone, zone_len);
      cache.len = zone_len;
      cache.generation = generation;
    }
    return intl_out_take(js, out);
  }
#endif
  return js_mkstr(js, "UTC", 3);
}

static ant_value_t dt_resolve_zone(ant_t *js, ant_value_t options, ant_value_t state, ant_value_t zone_override) {
  ant_value_t zone = intl_option(js, options, "timeZone");
  if (is_err(zone)) return zone;
  if (vtype(zone_override) == kTypeString) {
    if (vtype(zone) != kTypeUndefined) return js_mkerr_typed(js, JS_ERR_TYPE, "timeZone option is not allowed here");
    zone = zone_override;
  }
  if (vtype(zone) == kTypeUndefined) {
    js_set(js, state, "zone", dt_system_zone(js));
#ifndef ANT_HAVE_TEMPORAL
    js_set(js, state, "system", Ant_Value_True);
#endif
    return Ant_Value_Undefined;
  }

  zone = intl_to_string(js, zone);
  if (is_err(zone)) return zone;

  size_t len = 0;
  const char *text = js_getstr(js, zone, &len);
  int minutes = 0;
  if (dt_parse_offset(text, len, &minutes)) {
    char buf[8];
    int abs_minutes = minutes < 0 ? -minutes : minutes;
    snprintf(buf, sizeof(buf), "%c%02d:%02d", minutes < 0 ? '-' : '+', abs_minutes / 60, abs_minutes % 60);
    js_set(js, state, "zone", js_mkstr(js, buf, 6));
    js_set(js, state, "offset", Ant_Value_FromNumber(minutes));
    return Ant_Value_Undefined;
  }

  ant_intl_out_t *out = ant_intl_time_zone_normalize(text, len, false);
  if (!out) return js_mkerr_typed(js, JS_ERR_RANGE, "Invalid time zone specified: %.*s", (int)len, text);
  ant_value_t normalized = intl_out_take(js, out);
#ifndef ANT_HAVE_TEMPORAL
  if (!intl_str_is(js, normalized, "UTC"))
    return js_mkerr_typed(js, JS_ERR_RANGE, "Time zone %.*s needs a build with Temporal", (int)len, text);
#endif
  js_set(js, state, "zone", normalized);
  return Ant_Value_Undefined;
}

static ant_value_t dt_supported_calendar(ant_t *js, ant_value_t value);

static ant_value_t dt_supported(ant_t *js, ant_value_t value, uint8_t field) {
  if (vtype(value) != kTypeString) return Ant_Value_Undefined;
  if (field == ANT_INTL_LOCALE_CALENDAR) return dt_supported_calendar(js, value);
  size_t len = 0;
  const char *text = js_getstr(js, value, &len);
  return intl_is_numbering_system(text, len) ? value : Ant_Value_Undefined;
}

static ant_value_t dt_keyword(ant_t *js, ant_value_t options, intl_resolved_t *resolved, const char *key, uint8_t field, ant_value_t *out, bool *from_extension) {
  ant_value_t requested;
  ant_value_t status = intl_option_string(js, options, key, &requested);
  if (is_err(status)) return status;
  if (vtype(requested) == kTypeString) {
    size_t len = 0;
    const char *text = js_getstr(js, requested, &len);
    if (!intl_is_type_sequence(text, len)) return js_mkerr_typed(js, JS_ERR_RANGE, "Invalid %s", key);
  }

  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, requested);
  ant_value_t extension = dt_supported(js, intl_locale_keyword(js, resolved->requested, field), field);
  GC_ROOT_PIN(js, extension);
  requested = dt_supported(js, requested, field);
  GC_ROOT_RESTORE(js, mark);

  *out = extension;
  *from_extension = vtype(extension) == kTypeString;
  if (vtype(requested) == kTypeString) {
    size_t a_len = 0, b_len = 0;
    const char *a = js_getstr(js, requested, &a_len);
    const char *b = *from_extension ? js_getstr(js, extension, &b_len) : NULL;
    if (!b || a_len != b_len || memcmp(a, b, a_len) != 0) *from_extension = false;
    *out = requested;
  }
  return Ant_Value_Undefined;
}

static ant_value_t dt_canonical_keyword(ant_t *js, ant_value_t value, uint8_t field) {
  if (vtype(value) != kTypeString) return value;
  size_t len = 0;
  const char *text = js_getstr(js, value, &len);
  ant_intl_out_t *tagged = ant_intl_locale_set("en", 2, field, text, len, true);
  if (!tagged) return Ant_Value_Undefined;

  size_t tag_len = 0;
  const char *tag = ant_intl_out_text(tagged, &tag_len);
  ant_value_t canonical = intl_out_take(js, ant_intl_locale_get(tag, tag_len, field));
  ant_intl_out_free(tagged);
  return canonical;
}

static ant_value_t dt_supported_calendar(ant_t *js, ant_value_t value) {
  ant_value_t calendar = dt_canonical_keyword(js, value, ANT_INTL_LOCALE_CALENDAR);
  if (vtype(calendar) != kTypeString) return Ant_Value_Undefined;

  size_t len = 0;
  const char *text = js_getstr(js, calendar, &len);
  return dt_list_has(dt_calendars, text, len) ? calendar : Ant_Value_Undefined;
}

static ant_value_t dt_init(ant_t *js, ant_value_t obj, ant_value_t locales, ant_value_t options_arg, int required, int defaults, ant_value_t zone_override) {
  intl_resolved_t resolved;
  ant_value_t list = intl_resolve(js, locales, &resolved);
  if (is_err(list)) return list;

  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, resolved.locale);
  GC_ROOT_PIN(js, resolved.requested);
  ant_value_t state = intl_state(obj, BRAND_INTL_DATETIMEFORMAT);
  intl_datetime_t d = {0};
  ant_value_t calendar = Ant_Value_Undefined, numbering = Ant_Value_Undefined;
  GC_ROOT_PIN(js, calendar);
  GC_ROOT_PIN(js, numbering);
  bool calendar_ext = false, numbering_ext = false;
  int hour12 = INTL_OPTION_UNSET, hour_cycle = INTL_OPTION_UNSET, matcher = 0;

  ant_value_t options = intl_coerce_options(js, options_arg);
  ant_value_t status = options;
  if (!is_err(status)) status = intl_locale_matcher(js, options);
  if (!is_err(status)) status = dt_keyword(js, options, &resolved, "calendar", ANT_INTL_LOCALE_CALENDAR, &calendar, &calendar_ext);
  if (!is_err(status)) status = dt_keyword(js, options, &resolved, "numberingSystem", ANT_INTL_LOCALE_NUMBERING_SYSTEM, &numbering, &numbering_ext);
  if (!is_err(status)) status = intl_option_bool(js, options, "hour12", &hour12);
  if (!is_err(status)) status = intl_option_enum(js, options, "hourCycle", dt_hour_cycles, 4, INTL_OPTION_UNSET, &hour_cycle);
  if (!is_err(status)) status = dt_resolve_zone(js, options, state, zone_override);

  bool explicit = false;
  #define COMPONENT(key, field, values, count) \
    if (!is_err(status)) { \
      int choice = INTL_OPTION_UNSET; \
      status = intl_option_enum(js, options, key, values, count, INTL_OPTION_UNSET, &choice); \
      d.field = choice + 1; \
      if (choice != INTL_OPTION_UNSET) explicit = true; \
    }
  COMPONENT("weekday", weekday, dt_text, 3)
  COMPONENT("era", era, dt_text, 3)
  COMPONENT("year", year, dt_numeric, 2)
  COMPONENT("month", month, dt_month, 5)
  COMPONENT("day", day, dt_numeric, 2)
  COMPONENT("dayPeriod", day_period, dt_text, 3)
  COMPONENT("hour", hour, dt_numeric, 2)
  COMPONENT("minute", minute, dt_numeric, 2)
  COMPONENT("second", second, dt_numeric, 2)
  if (!is_err(status)) {
    status = intl_option_number(js, options, "fractionalSecondDigits", 1, 3, 0, &d.fraction);
    if (d.fraction) explicit = true;
  }
  COMPONENT("timeZoneName", zone, dt_zone_names, 6)
  #undef COMPONENT

  if (!is_err(status)) status = intl_option_enum(js, options, "formatMatcher", dt_matchers, 2, 1, &matcher);
  int date_style = INTL_OPTION_UNSET, time_style = INTL_OPTION_UNSET;
  if (!is_err(status)) status = intl_option_enum(js, options, "dateStyle", dt_styles, 4, INTL_OPTION_UNSET, &date_style);
  if (!is_err(status)) status = intl_option_enum(js, options, "timeStyle", dt_styles, 4, INTL_OPTION_UNSET, &time_style);
  d.date_style = date_style + 1;
  d.time_style = time_style + 1;

  intl_datetime_t requested = d;
  if (!is_err(status) && (d.date_style || d.time_style)) {
    if (explicit) status = js_mkerr_typed(js, JS_ERR_TYPE, "Can't set option when dateStyle or timeStyle is used");
    else if (required != DT_ANY && required != DT_TIME && d.time_style) status = js_mkerr_typed(js, JS_ERR_TYPE, "timeStyle is not allowed here");
    else if (required == DT_TIME && d.date_style) status = js_mkerr_typed(js, JS_ERR_TYPE, "dateStyle is not allowed here");
  } else if (!is_err(status)) {
    bool need_defaults = true;
    if ((required == DT_DATE || required == DT_ANY) && (d.weekday || d.year || d.month || d.day)) need_defaults = false;
    if ((required == DT_TIME || required == DT_ANY) && (d.day_period || d.hour || d.minute || d.second || d.fraction)) need_defaults = false;
    if (required == DT_YEAR_MONTH && (d.year || d.month)) need_defaults = false;
    if (required == DT_MONTH_DAY && (d.month || d.day)) need_defaults = false;
    bool all = defaults == DT_DEFAULT_ALL || defaults == DT_DEFAULT_ZONED;
    if (need_defaults && (defaults == DT_DEFAULT_DATE || all)) d.year = d.month = d.day = 1;
    if (need_defaults && (defaults == DT_DEFAULT_TIME || all)) d.hour = d.minute = d.second = 1;
    if (need_defaults && defaults == DT_DEFAULT_YEAR_MONTH) d.year = d.month = 1;
    if (need_defaults && defaults == DT_DEFAULT_MONTH_DAY) d.month = d.day = 1;
    if (need_defaults && defaults == DT_DEFAULT_ZONED && !d.zone) d.zone = 1;
  }

  if (is_err(status)) {
    GC_ROOT_RESTORE(js, mark);
    return status;
  }

  if (vtype(calendar) != kTypeString) {
    calendar = js_mkstr(js, "gregory", 7);
    calendar_ext = false;
  }

  if (vtype(numbering) != kTypeString) {
    numbering = js_mkstr(js, "latn", 4);
    numbering_ext = false;
  }

  size_t base_len = 0;
  const char *base = js_getstr(js, resolved.locale, &base_len);
  int locale_cycle = ant_intl_datetime_hour_cycle(base, base_len);
  bool cycle_ext = false;
  int cycle = locale_cycle;
  if (hour12 != INTL_OPTION_UNSET) {
    if (hour12) cycle = locale_cycle <= 1 ? locale_cycle : 1;
    else cycle = locale_cycle >= 2 ? locale_cycle : 2;
  } else {
    ant_value_t extension = intl_locale_keyword(js, resolved.requested, ANT_INTL_LOCALE_HOUR_CYCLE);
    for (int i = 0; vtype(extension) == kTypeString && i < 4; i++) {
      if (!intl_str_is(js, extension, dt_hour_cycles[i])) continue;
      cycle = i;
      cycle_ext = true;
    }
    if (hour_cycle != INTL_OPTION_UNSET) {
      if (hour_cycle != cycle) cycle_ext = false;
      cycle = hour_cycle;
    }
  }

  ant_value_t reported = resolved.locale, data = resolved.locale;
  GC_ROOT_PIN(js, reported);
  GC_ROOT_PIN(js, data);
  if (calendar_ext) reported = intl_locale_with_keyword(js, reported, ANT_INTL_LOCALE_CALENDAR, calendar);
  if (cycle_ext) reported = intl_locale_with_keyword(js, reported, ANT_INTL_LOCALE_HOUR_CYCLE, intl_str(js, dt_hour_cycles[cycle]));
  if (numbering_ext) reported = intl_locale_with_keyword(js, reported, ANT_INTL_LOCALE_NUMBERING_SYSTEM, numbering);
  data = intl_locale_with_keyword(js, data, ANT_INTL_LOCALE_HOUR_CYCLE, intl_str(js, dt_hour_cycles[cycle]));
  if (!intl_str_is(js, numbering, "latn")) data = intl_locale_with_keyword(js, data, ANT_INTL_LOCALE_NUMBERING_SYSTEM, numbering);

  js_set(js, state, "locale", reported);
  js_set(js, state, "data", data);
  js_set(js, state, "calendar", calendar);
  js_set(js, state, "nu", numbering);
  js_set(js, state, "bits", Ant_Value_FromNumber((double)dt_pack(&d)));
  js_set(js, state, "explicit", Ant_Value_FromNumber((double)dt_pack(&requested)));

  ant_value_t hot = Ant_Array_Create(js);
  js_set_slot_wb(js, state, SLOT_DATA, hot);
  ant_value_t offset = js_get(js, state, "offset");
  js_arr_push(js, hot, data);
  js_arr_push(js, hot, vtype(offset) == kTypeNumber ? Ant_Value_Undefined : js_get(js, state, "zone"));
  js_arr_push(js, hot, Ant_Value_FromNumber((double)dt_pack(&d)));
  js_arr_push(js, hot, Ant_Value_FromNumber((double)dt_pack(&requested)));
  int mode = DT_ZONE_NAMED;
  if (vtype(offset) == kTypeNumber) mode = DT_ZONE_FIXED;
  else if (js_get(js, state, "system") == Ant_Value_True) mode = DT_ZONE_SYSTEM;
  else if (intl_str_is(js, js_get(js, state, "zone"), "UTC")) mode = DT_ZONE_UTC;
  double fixed = vtype(offset) == kTypeNumber ? Ant_Value_AsNumberUnchecked(offset) : 0;
  js_arr_push(js, hot, Ant_Value_FromNumber(mode + (fixed + 1440) * 4));
  intl_state_set_int(js, state, "cycle", cycle);
  GC_ROOT_RESTORE(js, mark);
  return obj;
}

#ifdef ANT_HAVE_TEMPORAL
static bool dt_transition_ms(ant_t *js, int64_t from_ms, TimeZone zone, TransitionDirection direction, double *out) {
  temporal_rs_ZonedDateTime_from_epoch_milliseconds_with_provider_result at =
    temporal_rs_ZonedDateTime_from_epoch_milliseconds_with_provider(from_ms, zone, temporal_provider(js));
  if (!at.is_ok) return false;

  temporal_rs_ZonedDateTime_get_time_zone_transition_with_provider_result found =
    temporal_rs_ZonedDateTime_get_time_zone_transition_with_provider(at.ok, direction, temporal_provider(js));
  temporal_rs_ZonedDateTime_destroy(at.ok);
  if (!found.is_ok) return false;

  *out = direction == TransitionDirection_Next ? HUGE_VAL : -HUGE_VAL;
  if (found.ok) {
    *out = (double)temporal_rs_ZonedDateTime_epoch_milliseconds(found.ok);
    temporal_rs_ZonedDateTime_destroy(found.ok);
  }
  return true;
}

static int32_t dt_named_offset_seconds(ant_t *js, const char *name, size_t len, double ms) {
  static _Thread_local struct {
    char name[64];
    size_t len;
    double since, until;
    int32_t offset;
  } span;

  if (span.len == len && ms >= span.since && ms < span.until && memcmp(span.name, name, len) == 0) return span.offset;

  temporal_rs_TimeZone_try_from_identifier_str_with_provider_result zone =
    temporal_rs_TimeZone_try_from_identifier_str_with_provider((DiplomatStringView){ name, len }, temporal_provider(js));
  if (!zone.is_ok) return 0;

  temporal_rs_ZonedDateTime_from_epoch_milliseconds_with_provider_result zoned =
    temporal_rs_ZonedDateTime_from_epoch_milliseconds_with_provider((int64_t)ms, zone.ok, temporal_provider(js));
  if (!zoned.is_ok) return 0;

  int32_t offset = (int32_t)(temporal_rs_ZonedDateTime_offset_nanoseconds(zoned.ok) / 1000000000);
  temporal_rs_ZonedDateTime_destroy(zoned.ok);

  double since, until;
  bool bounded = len > 0 && len < sizeof(span.name) &&
    dt_transition_ms(js, (int64_t)ms + 1, zone.ok, TransitionDirection_Previous, &since) &&
    dt_transition_ms(js, (int64_t)ms, zone.ok, TransitionDirection_Next, &until);
  span.len = 0;
  if (bounded && since <= ms && ms < until) {
    memcpy(span.name, name, len);
    span.len = len;
    span.since = since;
    span.until = until;
    span.offset = offset;
  }
  return offset;
}
#endif

static int32_t dt_zone_offset_seconds(ant_t *js, ant_value_t hot, double ms) {
  int packed = (int)Ant_Value_AsNumberUnchecked(js_arr_get(js, hot, DT_HOT_MODE));
  int mode = packed & 3;
  if (mode == DT_ZONE_FIXED) return ((packed >> 2) - 1440) * 60;
  if (mode == DT_ZONE_UTC) return 0;
  if (mode == DT_ZONE_SYSTEM) return Ant_Date_LocalOffsetSeconds((int64_t)ms);

#ifdef ANT_HAVE_TEMPORAL
  size_t len = 0;
  const char *name = js_getstr(js, js_arr_get(js, hot, DT_HOT_ZONE), &len);
  return dt_named_offset_seconds(js, name, len, ms);
#else
  return 0;
#endif
}

static void dt_fields(double ms, int32_t offset_seconds, int32_t out[8]) {
  double local = ms + (double)offset_seconds * 1000.0;
  double days = floor(local / 86400000.0);
  double in_day = local - days * 86400000.0;

  int64_t z = (int64_t)days + 719468;
  int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  int64_t doe = z - era * 146097;
  int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  int64_t mp = (5 * doy + 2) / 153;
  int64_t day = doy - (153 * mp + 2) / 5 + 1;
  int64_t month = mp < 10 ? mp + 3 : mp - 9;
  int64_t year = yoe + era * 400 + (month <= 2 ? 1 : 0);

  int64_t millis = (int64_t)in_day;
  out[0] = (int32_t)year;
  out[1] = (int32_t)month;
  out[2] = (int32_t)day;
  out[3] = (int32_t)(millis / 3600000);
  out[4] = (int32_t)(millis / 60000 % 60);
  out[5] = (int32_t)(millis / 1000 % 60);
  out[6] = (int32_t)(millis % 1000);
  out[7] = offset_seconds;
}

static double dt_now(void) {
  struct timespec now = {0};
  timespec_get(&now, TIME_UTC);
  return floor((double)now.tv_sec * 1000.0 + (double)now.tv_nsec / 1e6);
}

enum { DT_KIND_NUMBER = 0, DT_KIND_DATE, DT_KIND_TIME, DT_KIND_DATETIME, DT_KIND_YEARMONTH, DT_KIND_MONTHDAY, DT_KIND_INSTANT, DT_KIND_ZONED };

typedef struct {
  int kind;
  double ms;
  int32_t fields[8];
  char calendar[24];
} dt_value_t;

#ifdef ANT_HAVE_TEMPORAL
static void dt_calendar_name(const Calendar *calendar, char out[24]) {
  DiplomatStringView id = temporal_rs_Calendar_identifier(calendar);
  size_t len = id.len < 23 ? id.len : 23;
  memcpy(out, id.data, len);
  out[len] = 0;
}

static bool dt_temporal(ant_t *js, ant_value_t value, dt_value_t *out, ant_value_t *err) {
  if (!is_object_type(value)) return false;
  int32_t *f = out->fields;
  f[0] = 1970; f[1] = 1; f[2] = 1;
  f[3] = f[4] = f[5] = f[6] = f[7] = 0;

  if (js_get_native(value, TEMPORAL_ZONED_DATETIME_TAG)) {
    out->kind = DT_KIND_ZONED;
    (void)err;
    return true;
  }
  PlainDate *date = js_get_native(value, TEMPORAL_PLAIN_DATE_TAG);
  if (date) {
    out->kind = DT_KIND_DATE;
    f[0] = temporal_rs_PlainDate_year(date);
    f[1] = temporal_rs_PlainDate_month(date);
    f[2] = temporal_rs_PlainDate_day(date);
    f[3] = 12;
    dt_calendar_name(temporal_rs_PlainDate_calendar(date), out->calendar);
    return true;
  }
  PlainDateTime *datetime = js_get_native(value, TEMPORAL_PLAIN_DATETIME_TAG);
  if (datetime) {
    out->kind = DT_KIND_DATETIME;
    f[0] = temporal_rs_PlainDateTime_year(datetime);
    f[1] = temporal_rs_PlainDateTime_month(datetime);
    f[2] = temporal_rs_PlainDateTime_day(datetime);
    f[3] = temporal_rs_PlainDateTime_hour(datetime);
    f[4] = temporal_rs_PlainDateTime_minute(datetime);
    f[5] = temporal_rs_PlainDateTime_second(datetime);
    f[6] = temporal_rs_PlainDateTime_millisecond(datetime);
    dt_calendar_name(temporal_rs_PlainDateTime_calendar(datetime), out->calendar);
    return true;
  }
  PlainTime *time = js_get_native(value, TEMPORAL_PLAIN_TIME_TAG);
  if (time) {
    out->kind = DT_KIND_TIME;
    f[3] = temporal_rs_PlainTime_hour(time);
    f[4] = temporal_rs_PlainTime_minute(time);
    f[5] = temporal_rs_PlainTime_second(time);
    f[6] = temporal_rs_PlainTime_millisecond(time);
    out->calendar[0] = 0;
    return true;
  }
  PlainYearMonth *year_month = js_get_native(value, TEMPORAL_PLAIN_YEARMONTH_TAG);
  if (year_month) {
    out->kind = DT_KIND_YEARMONTH;
    f[0] = temporal_rs_PlainYearMonth_year(year_month);
    f[1] = temporal_rs_PlainYearMonth_month(year_month);
    f[3] = 12;
    dt_calendar_name(temporal_rs_PlainYearMonth_calendar(year_month), out->calendar);
    return true;
  }
  PlainMonthDay *month_day = js_get_native(value, TEMPORAL_PLAIN_MONTHDAY_TAG);
  if (month_day) {
    out->kind = DT_KIND_MONTHDAY;
    DiplomatWrite *code = diplomat_buffer_write_create(8);
    int month = 1;
    if (code) {
      temporal_rs_PlainMonthDay_month_code(month_day, code);
      const char *text = diplomat_buffer_write_get_bytes(code);
      size_t len = diplomat_buffer_write_len(code);
      if (len >= 3) month = (text[1] - '0') * 10 + (text[2] - '0');
      diplomat_buffer_write_destroy(code);
    }
    f[0] = 1972;
    f[1] = month;
    f[2] = temporal_rs_PlainMonthDay_day(month_day);
    f[3] = 12;
    dt_calendar_name(temporal_rs_PlainMonthDay_calendar(month_day), out->calendar);
    return true;
  }
  Instant *instant = js_get_native(value, TEMPORAL_INSTANT_TAG);
  if (instant) {
    out->kind = DT_KIND_INSTANT;
    out->ms = (double)temporal_rs_Instant_epoch_milliseconds(instant);
    return true;
  }
  return false;
}
#endif

static ant_value_t dt_formattable(ant_t *js, ant_value_t value, bool allow_undefined, dt_value_t *out) {
  out->kind = DT_KIND_NUMBER;
  out->ms = 0;
  out->calendar[0] = 0;
#ifdef ANT_HAVE_TEMPORAL
  ant_value_t err = Ant_Value_Undefined;
  if (dt_temporal(js, value, out, &err)) return err;
#endif
  if (vtype(value) == kTypeUndefined && allow_undefined) {
    out->ms = dt_now();
    return Ant_Value_Undefined;
  }

  ant_value_t number = js_to_numeric(js, value);
  if (is_err(number)) return number;
  if (vtype(number) == kTypeBigInt)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Cannot convert a BigInt value to a number");
  out->ms = Ant_Value_AsNumberUnchecked(number);
  return Ant_Value_Undefined;
}

static ant_value_t dt_check(ant_t *js, ant_value_t state, dt_value_t *value) {
  if (value->kind == DT_KIND_ZONED)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Temporal.ZonedDateTime cannot be formatted; use toLocaleString");
  if (value->kind == DT_KIND_NUMBER || value->kind == DT_KIND_INSTANT) {
    if (!isfinite(value->ms) || fabs(value->ms) > 8.64e15) return js_mkerr_typed(js, JS_ERR_RANGE, "Invalid time value");
    value->ms = trunc(value->ms) + 0.0;
    return Ant_Value_Undefined;
  }
  if (value->kind == DT_KIND_TIME) return Ant_Value_Undefined;

  ant_value_t calendar = js_get(js, state, "calendar");
  bool same = intl_str_is(js, calendar, value->calendar);
  bool iso = strcmp(value->calendar, "iso8601") == 0;
  bool lenient = value->kind == DT_KIND_DATE || value->kind == DT_KIND_DATETIME;
  if (same || (iso && lenient)) return Ant_Value_Undefined;
  return js_mkerr_typed(js, JS_ERR_RANGE, "Calendar %s does not match the formatter's calendar", value->calendar);
}

static bool dt_kind_bits(ant_t *js, ant_value_t hot, int kind, uint64_t *bits) {
  intl_datetime_t e, n = {0};
  *bits = (uint64_t)Ant_Value_AsNumberUnchecked(js_arr_get(js, hot, DT_HOT_BITS));
  if (kind == DT_KIND_NUMBER) return true;
  dt_unpack((uint64_t)Ant_Value_AsNumberUnchecked(js_arr_get(js, hot, DT_HOT_EXPLICIT)), &e);

  bool date = kind == DT_KIND_DATE || kind == DT_KIND_DATETIME || kind == DT_KIND_INSTANT;
  bool time = kind == DT_KIND_TIME || kind == DT_KIND_DATETIME || kind == DT_KIND_INSTANT;
  if (e.date_style || e.time_style) {
    if (kind == DT_KIND_INSTANT) return true;
    int time_style = e.time_style && e.time_style <= 2 ? 3 : e.time_style;
    if (kind == DT_KIND_YEARMONTH || kind == DT_KIND_MONTHDAY) {
      if (!e.date_style) return false;
      n.month = e.date_style <= 2 ? 5 : e.date_style == 3 ? 4 : 1;
      if (kind == DT_KIND_YEARMONTH) n.year = e.date_style == 4 ? 2 : 1;
      else n.day = 1;
    } else {
      if (date) n.date_style = e.date_style;
      if (time) n.time_style = time_style;
      if (!n.date_style && !n.time_style) return false;
    }
    *bits = dt_pack(&n);
    return true;
  }

  bool any = e.weekday || e.year || e.month || e.day || e.day_period || e.hour || e.minute || e.second || e.fraction;
  bool year = date || kind == DT_KIND_YEARMONTH, month = year || kind == DT_KIND_MONTHDAY;
  bool day = date || kind == DT_KIND_MONTHDAY;
  if (date) n.weekday = e.weekday;
  if (year) n.year = e.year;
  if (month) n.month = e.month;
  if (day) n.day = e.day;
  if (time) {
    n.day_period = e.day_period;
    n.hour = e.hour;
    n.minute = e.minute;
    n.second = e.second;
    n.fraction = e.fraction;
  }
  bool need_defaults = !(n.weekday || n.year || n.month || n.day || n.day_period || n.hour || n.minute || n.second || n.fraction);
  if (need_defaults) {
    if (any && kind != DT_KIND_INSTANT) return false;
    if (year) n.year = 1;
    if (month) n.month = 1;
    if (day) n.day = 1;
    if (time) n.hour = n.minute = n.second = 1;
  }
  if (year) n.era = e.era;
  if (kind == DT_KIND_INSTANT) n.zone = e.zone;
  *bits = dt_pack(&n);
  return true;
}

static ant_value_t dt_run(ant_t *js, ant_value_t state, dt_value_t *start, dt_value_t *end, bool parts) {
  uint64_t bits = 0;
  ant_value_t hot = js_get_slot(state, SLOT_DATA);
  if (!dt_kind_bits(js, hot, start->kind, &bits))
    return js_mkerr_typed(js, JS_ERR_TYPE, "This Temporal value cannot be formatted with the given options");

  bool wall = start->kind != DT_KIND_NUMBER && start->kind != DT_KIND_INSTANT;
  size_t locale_len = 0, zone_len = 0;
  const char *locale = js_getstr(js, js_arr_get(js, hot, DT_HOT_LOCALE), &locale_len);
  const char *zone = NULL;
  ant_value_t zone_value = js_arr_get(js, hot, DT_HOT_ZONE);
  if (!wall && vtype(zone_value) == kTypeString) zone = js_getstr(js, zone_value, &zone_len);

  if (!wall) dt_fields(start->ms, dt_zone_offset_seconds(js, hot, start->ms), start->fields);
  ant_intl_out_t *out;
  if (!end) out = ant_intl_datetime_format(locale, locale_len, bits, start->fields, zone, zone_len);
  else {
    if (!wall) dt_fields(end->ms, dt_zone_offset_seconds(js, hot, end->ms), end->fields);
    out = ant_intl_datetime_format_range(locale, locale_len, bits, start->fields, end->fields, zone, zone_len);
  }
  if (!out) return js_mkerr(js, "date formatting failed");
  return parts ? intl_out_parts(js, out, end != NULL, Ant_Value_Undefined) : intl_out_take(js, out);
}

static ant_value_t dt_format(ant_t *js, ant_value_t state, ant_value_t value, bool parts) {
  dt_value_t start;
  ant_value_t status = dt_formattable(js, value, true, &start);
  if (!is_err(status)) status = dt_check(js, state, &start);
  if (is_err(status)) return status;
  return dt_run(js, state, &start, NULL, parts);
}

static ant_value_t datetimeformat_constructor(ant_params_t) {
  ant_value_t new_target = vtype(call_new_target) == kTypeUndefined ? call_func : call_new_target;
  ant_value_t obj = intl_new_object(js, js->builtins.intl_datetimeformat_proto, new_target, BRAND_INTL_DATETIMEFORMAT);
  if (is_err(obj)) return obj;

  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, obj);
  ant_value_t result = dt_init(
    js, obj, nargs > 0 ? args[0] : Ant_Value_Undefined, nargs > 1 ? args[1] : Ant_Value_Undefined, DT_ANY, DT_DEFAULT_DATE,
    Ant_Value_Undefined
  );
  if (!is_err(result)) result = intl_chain(js, call_this, obj, call_new_target, js->builtins.intl_datetimeformat_proto);
  GC_ROOT_RESTORE(js, mark);
  return result;
}

static ant_value_t datetimeformat_bound_format(ant_params_t) {
  ant_value_t state = js_func_data(call_func);
  if (!is_object_type(state)) return intl_incompatible(js, "format");
  return dt_format(js, state, nargs > 0 ? args[0] : Ant_Value_Undefined, false);
}

static ant_value_t datetimeformat_get_format(ant_params_t) {
  if (is_object_type(call_this)) {
    ant_value_t cached = js_get_slot(call_this, SLOT_AUX);
    if (vtype(cached) == kTypeFunction && js_check_brand(call_this, BRAND_INTL_DATETIMEFORMAT)) return cached;
  }

  ant_value_t state = intl_unwrap(js, call_this, BRAND_INTL_DATETIMEFORMAT, js->builtins.intl_datetimeformat_proto);
  if (!is_object_type(state)) return intl_incompatible(js, "get Intl.DateTimeFormat.prototype.format");

  ant_value_t bound = js_get(js, state, "bound");
  if (vtype(bound) != kTypeUndefined) return bound;

  bound = Ant_Function_CreateWithData(js, datetimeformat_bound_format, "", 1, state);
  if (is_err(bound)) return bound;
  js_set(js, state, "bound", bound);
  if (js_check_brand(call_this, BRAND_INTL_DATETIMEFORMAT)) js_set_slot_wb(js, call_this, SLOT_AUX, bound);
  return bound;
}

static ant_value_t datetimeformat_format_to_parts(ant_params_t) {
  ant_value_t state = intl_state(call_this, BRAND_INTL_DATETIMEFORMAT);
  if (!is_object_type(state)) return intl_incompatible(js, "Intl.DateTimeFormat.prototype.formatToParts");
  return dt_format(js, state, nargs > 0 ? args[0] : Ant_Value_Undefined, true);
}

static ant_value_t dt_range(ant_t *js, ant_value_t self, ant_args_t, bool parts, const char *method) {
  ant_value_t state = intl_state(self, BRAND_INTL_DATETIMEFORMAT);
  if (!is_object_type(state)) return intl_incompatible(js, method);
  if (nargs < 2 || vtype(args[0]) == kTypeUndefined || vtype(args[1]) == kTypeUndefined)
    return js_mkerr_typed(js, JS_ERR_TYPE, "%s requires a start and an end", method);

  dt_value_t start, end;
  ant_value_t status = dt_formattable(js, args[0], false, &start);
  if (is_err(status)) return status;
  status = dt_formattable(js, args[1], false, &end);
  if (is_err(status)) return status;
  if (start.kind != end.kind)
    return js_mkerr_typed(js, JS_ERR_TYPE, "%s requires two values of the same kind", method);

  status = dt_check(js, state, &start);
  if (!is_err(status)) status = dt_check(js, state, &end);
  if (is_err(status)) return status;
  return dt_run(js, state, &start, &end, parts);
}

static ant_value_t datetimeformat_format_range(ant_params_t) {
  return dt_range(js, call_this, args, nargs, false, "Intl.DateTimeFormat.prototype.formatRange");
}

static ant_value_t datetimeformat_format_range_to_parts(ant_params_t) {
  return dt_range(js, call_this, args, nargs, true, "Intl.DateTimeFormat.prototype.formatRangeToParts");
}

static void dt_set_choice(ant_t *js, ant_value_t obj, const char *key, int value, const char *const *names) {
  if (value) js_set(js, obj, key, intl_str(js, names[value - 1]));
}

static ant_value_t datetimeformat_resolved_options(ant_params_t) {
  ant_value_t state = intl_unwrap(js, call_this, BRAND_INTL_DATETIMEFORMAT, js->builtins.intl_datetimeformat_proto);
  if (!is_object_type(state)) return intl_incompatible(js, "Intl.DateTimeFormat.prototype.resolvedOptions");

  intl_datetime_t d;
  dt_unpack((uint64_t)Ant_Value_AsNumberUnchecked(js_get(js, state, "bits")), &d);
  int cycle = intl_state_int(js, state, "cycle");

  GC_ROOT_SAVE(mark, js);
  ant_value_t obj = Ant_Object_Create(js);
  GC_ROOT_PIN(js, obj);
  js_set(js, obj, "locale", js_get(js, state, "locale"));
  js_set(js, obj, "calendar", js_get(js, state, "calendar"));
  js_set(js, obj, "numberingSystem", js_get(js, state, "nu"));
  js_set(js, obj, "timeZone", js_get(js, state, "zone"));
  if (d.hour || d.time_style) {
    js_set(js, obj, "hourCycle", intl_str(js, dt_hour_cycles[cycle]));
    js_set(js, obj, "hour12", Ant_Value_FromBool(cycle <= 1));
  }
  if (!d.date_style && !d.time_style) {
    dt_set_choice(js, obj, "weekday", d.weekday, dt_text);
    dt_set_choice(js, obj, "era", d.era, dt_text);
    dt_set_choice(js, obj, "year", d.year, dt_numeric);
    dt_set_choice(js, obj, "month", d.month, dt_month);
    dt_set_choice(js, obj, "day", d.day, dt_numeric);
    dt_set_choice(js, obj, "dayPeriod", d.day_period, dt_text);
    dt_set_choice(js, obj, "hour", d.hour, dt_numeric);
    dt_set_choice(js, obj, "minute", d.minute ? (d.hour ? 2 : d.minute) : 0, dt_numeric);
    dt_set_choice(js, obj, "second", d.second ? (d.minute ? 2 : d.second) : 0, dt_numeric);
    if (d.fraction) js_set(js, obj, "fractionalSecondDigits", Ant_Value_FromNumber(d.fraction));
    dt_set_choice(js, obj, "timeZoneName", d.zone, dt_zone_names);
  }
  dt_set_choice(js, obj, "dateStyle", d.date_style, dt_styles);
  dt_set_choice(js, obj, "timeStyle", d.time_style, dt_styles);
  GC_ROOT_RESTORE(js, mark);
  return obj;
}

ant_value_t Ant_Intl_DateToLocaleString(ant_t *js, double time, ant_value_t locales, ant_value_t options, int kind) {
  int required = kind == 1 ? DT_DATE : kind == 2 ? DT_TIME : DT_ANY;
  int defaults = kind == 1 ? DT_DEFAULT_DATE : kind == 2 ? DT_DEFAULT_TIME : DT_DEFAULT_ALL;
  bool plain = vtype(locales) == kTypeUndefined && vtype(options) == kTypeUndefined && kind >= 0 && kind <= 2;
  dt_value_t value = { .kind = DT_KIND_NUMBER, .ms = time };

  if (plain) {
    ant_value_t cache = js->builtins.intl_default_formats;
    ant_value_t cached = is_object_type(cache) ? js_arr_get(js, cache, (ant_offset_t)kind) : Ant_Value_Undefined;
    ant_value_t state = intl_state(cached, BRAND_INTL_DATETIMEFORMAT);
    if (is_object_type(state)) {
      ant_value_t stamp = js_arr_get(js, cache, 3);
      if (vtype(stamp) == kTypeNumber && (uint32_t)Ant_Value_AsNumberUnchecked(stamp) == process_env_generation())
        return dt_run(js, state, &value, NULL, false);
      js->builtins.intl_default_formats = Ant_Value_Undefined;
    }
  }

  GC_ROOT_SAVE(mark, js);
  ant_value_t obj = intl_new_object(js, js->builtins.intl_datetimeformat_proto, Ant_Value_Undefined, BRAND_INTL_DATETIMEFORMAT);
  GC_ROOT_PIN(js, obj);
  ant_value_t result = is_err(obj) ? obj : dt_init(js, obj, locales, options, required, defaults, Ant_Value_Undefined);
  if (!is_err(result)) {
    if (plain) {
      if (!is_object_type(js->builtins.intl_default_formats)) {
        ant_value_t cache = Ant_Array_Create(js);
        js->builtins.intl_default_formats = cache;
        for (int i = 0; i < 3; i++) js_arr_push(js, cache, Ant_Value_Undefined);
        js_arr_push(js, cache, Ant_Value_FromNumber((double)process_env_generation()));
      }
      js_setprop_index(js, js->builtins.intl_default_formats, (uint32_t)kind, obj);
    }
    result = dt_run(js, intl_state(obj, BRAND_INTL_DATETIMEFORMAT), &value, NULL, false);
  }
  GC_ROOT_RESTORE(js, mark);
  return result;
}

#ifdef ANT_HAVE_TEMPORAL
ant_value_t Ant_Intl_TemporalToLocaleString(ant_t *js, ant_value_t value, ant_value_t locales, ant_value_t options) {
  dt_value_t formattable;
  ant_value_t status = dt_formattable(js, value, false, &formattable);
  if (is_err(status)) return status;

  int required = DT_ANY, defaults = DT_DEFAULT_ALL;
  ant_value_t zone = Ant_Value_Undefined;
  switch (formattable.kind) {
  case DT_KIND_DATE: required = DT_DATE; defaults = DT_DEFAULT_DATE; break;
  case DT_KIND_TIME: required = DT_TIME; defaults = DT_DEFAULT_TIME; break;
  case DT_KIND_YEARMONTH: required = DT_YEAR_MONTH; defaults = DT_DEFAULT_YEAR_MONTH; break;
  case DT_KIND_MONTHDAY: required = DT_MONTH_DAY; defaults = DT_DEFAULT_MONTH_DAY; break;
  case DT_KIND_ZONED: {
    ZonedDateTime *zoned = js_get_native(value, TEMPORAL_ZONED_DATETIME_TAG);
    zone = temporal_time_zone_identifier(js, temporal_rs_ZonedDateTime_timezone(zoned));
    if (is_err(zone)) return zone;
    defaults = DT_DEFAULT_ZONED;
    formattable.kind = DT_KIND_INSTANT;
    formattable.ms = (double)temporal_rs_ZonedDateTime_epoch_milliseconds(zoned);
    dt_calendar_name(temporal_rs_ZonedDateTime_calendar(zoned), formattable.calendar);
    break;
  }
  default: break;
  }

  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, zone);
  ant_value_t obj = intl_new_object(js, js->builtins.intl_datetimeformat_proto, Ant_Value_Undefined, BRAND_INTL_DATETIMEFORMAT);
  GC_ROOT_PIN(js, obj);
  ant_value_t result = is_err(obj) ? obj : dt_init(js, obj, locales, options, required, defaults, zone);
  if (!is_err(result)) {
    ant_value_t state = intl_state(obj, BRAND_INTL_DATETIMEFORMAT);
    bool zoned = vtype(zone) == kTypeString;
    if (zoned && strcmp(formattable.calendar, "iso8601") != 0 && !intl_str_is(js, js_get(js, state, "calendar"), formattable.calendar))
      result = js_mkerr_typed(js, JS_ERR_RANGE, "Calendar %s does not match the formatter's calendar", formattable.calendar);
    else result = dt_check(js, state, &formattable);
    if (!is_err(result)) {
      if (zoned) js_setprop_index(js, js_get_slot(state, SLOT_DATA), DT_HOT_EXPLICIT, js_get(js, state, "bits"));
      result = dt_run(js, state, &formattable, NULL, false);
    }
  }
  GC_ROOT_RESTORE(js, mark);
  return result;
}
#endif

void intl_init_datetime(ant_t *js, ant_value_t intl) {
  ant_value_t proto = js->builtins.intl_datetimeformat_proto = Ant_Object_Create(js);
  js_set_getter_desc(js, proto, "format", 6, Ant_Function_CreateWithMeta(datetimeformat_get_format, "get format", 0, 0), JS_DESC_C);
  defmethod(js, proto, "formatToParts", 13, Ant_Function_CreateWithArity(datetimeformat_format_to_parts, 1));
  defmethod(js, proto, "formatRange", 11, Ant_Function_CreateWithArity(datetimeformat_format_range, 2));
  defmethod(js, proto, "formatRangeToParts", 18, Ant_Function_CreateWithArity(datetimeformat_format_range_to_parts, 2));
  defmethod(js, proto, "resolvedOptions", 15, Ant_Function_Create(datetimeformat_resolved_options));
  ant_value_t ctor = Ant_Function_CreateIntrinsicConstructor(js, datetimeformat_constructor, proto, "DateTimeFormat", 0);
  intl_define_class(js, intl, "DateTimeFormat", ctor, proto, "Intl.DateTimeFormat", true);
}

#pragma clang attribute pop
#endif
