#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct ant_intl_out ant_intl_out_t;

enum {
#define INTL_PART(id, name) ANT_INTL_PART_##id,
#include "intl/parts.h"
  ANT_INTL_PART_COUNT,
};

enum {
#define INTL_PART_SOURCE(id, name) ANT_INTL_SOURCE_##id,
#include "intl/parts.h"
};

enum {
  ANT_INTL_LOCALE_LANGUAGE = 0,
  ANT_INTL_LOCALE_SCRIPT,
  ANT_INTL_LOCALE_REGION,
  ANT_INTL_LOCALE_VARIANTS,
  ANT_INTL_LOCALE_BASE_NAME,
  ANT_INTL_LOCALE_CALENDAR,
  ANT_INTL_LOCALE_COLLATION,
  ANT_INTL_LOCALE_HOUR_CYCLE,
  ANT_INTL_LOCALE_CASE_FIRST,
  ANT_INTL_LOCALE_NUMERIC,
  ANT_INTL_LOCALE_NUMBERING_SYSTEM,
  ANT_INTL_LOCALE_FIRST_DAY_OF_WEEK,
  ANT_INTL_LOCALE_EFFECTIVE_REGION,
};

const char *ant_intl_out_text(const ant_intl_out_t *out, size_t *len);
size_t ant_intl_out_part_count(const ant_intl_out_t *out);

void ant_intl_out_free(ant_intl_out_t *out);
bool ant_intl_collator_ascii_ranks(uint8_t *ranks);

ant_intl_out_t *ant_intl_locale_canonicalize(const char *tag, size_t len);
ant_intl_out_t *ant_intl_locale_maximize(const char *tag, size_t len, bool minimize);
ant_intl_out_t *ant_intl_locale_get(const char *tag, size_t len, uint8_t field);
ant_intl_out_t *ant_intl_locale_set(const char *tag, size_t len, uint8_t field, const char *value, size_t value_len, bool finish);

uint8_t ant_intl_locale_direction(const char *tag, size_t len);
uint8_t ant_intl_locale_week(const char *tag, size_t len, uint8_t *weekend);
uint8_t ant_intl_datetime_hour_cycle(const char *locale, size_t locale_len);
uint8_t ant_intl_plural_categories(const char *locale, size_t locale_len, bool ordinal);
uint8_t ant_intl_out_part(const ant_intl_out_t *out, size_t index, uint32_t *start, uint32_t *end, uint8_t *source);
uint8_t ant_intl_plural_select(const char *locale, size_t locale_len, uint64_t opts, bool ordinal, const char *value, size_t value_len);

ant_intl_out_t *ant_intl_currencies(void);
ant_intl_out_t *ant_intl_case_map(const char *tag, size_t len, bool upper, const char *text, size_t text_len);
ant_intl_out_t *ant_intl_time_zones(void);
ant_intl_out_t *ant_intl_region_time_zones(const char *region, size_t region_len);
ant_intl_out_t *ant_intl_time_zone_normalize(const char *id, size_t len, bool canonical);

enum {
  ANT_INTL_SEGMENT_START = 0,
  ANT_INTL_SEGMENT_END,
  ANT_INTL_SEGMENT_UNITS_BEFORE,
  ANT_INTL_SEGMENT_UNITS,
  ANT_INTL_SEGMENT_WORD_LIKE,
  ANT_INTL_SEGMENT_FIELDS,
};

bool ant_intl_segment_seek(uint8_t granularity, const char *text, size_t len, uint64_t target, uint64_t *found);
ant_intl_out_t *ant_intl_list_format(const char *locale, size_t locale_len, uint8_t type, uint8_t style, const char *const *items, const size_t *lens, size_t count);

ant_intl_out_t *ant_intl_datetime_format(
  const char *locale, size_t locale_len, uint64_t opts, 
  const int32_t *fields, const char *zone, size_t zone_len
);

ant_intl_out_t *ant_intl_datetime_format_range(
  const char *locale, size_t locale_len, uint64_t opts, 
  const int32_t *start, const int32_t *end, const char *zone, size_t zone_len
);

int32_t ant_intl_collator_compare(
  const char *locale, size_t locale_len, uint32_t opts, 
  const char *left, size_t left_len, const char *right, size_t right_len
);

ant_intl_out_t *ant_intl_display_name(
  const char *locale, size_t locale_len, uint8_t kind, 
  uint8_t style, bool dialect, const char *code, size_t code_len
);

ant_intl_out_t *ant_intl_duration_format(
  const char *locale, size_t locale_len, uint8_t base, 
  const uint8_t *styles, const uint8_t *always, int8_t fraction, const double *values
);

ant_intl_out_t *ant_intl_number_format(
  const char *locale, size_t locale_len, uint64_t opts, uint32_t currency,
  const char *unit, size_t unit_len, const char *value, size_t value_len
);

ant_intl_out_t *ant_intl_number_format_range(
  const char *locale, size_t locale_len, uint64_t opts, uint32_t currency, const char *unit, size_t unit_len,
  const char *start, size_t start_len, const char *end, size_t end_len
);

uint8_t ant_intl_plural_select_range(
  const char *locale, size_t locale_len, uint64_t opts, bool ordinal,
  const char *start, size_t start_len, const char *end, size_t end_len
);

ant_intl_out_t *ant_intl_relative_format(
  const char *locale, size_t locale_len, uint64_t opts, uint8_t style, bool numeric_auto,
  uint8_t unit, const char *value, size_t value_len
);
