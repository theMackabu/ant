#pragma once

#include <compat.h> // IWYU pragma: keep

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "ant.h"
#include "cfunc.h"
#include "errors.h"
#include "internal.h"
#include "descriptors.h"
#include "gc/roots.h"
#include "silver/engine.h"

#include "modules/intl.h"
#include "modules/intl_icu.h"

#define INTL_OPTION_UNSET (-1)
#define intl_lit(s) (s), (sizeof(s) - 1)

typedef struct {
  ant_value_t locale;
  ant_value_t requested;
} intl_resolved_t;

ant_value_t intl_out_take(ant_t *js, ant_intl_out_t *out);
ant_value_t intl_str(ant_t *js, const char *text);
ant_value_t intl_to_string(ant_t *js, ant_value_t value);
bool intl_str_is(ant_t *js, ant_value_t value, const char *text);

ant_value_t intl_canonicalize_tag(ant_t *js, ant_value_t tag);
ant_value_t intl_canonical_locale_list(ant_t *js, ant_value_t locales);
ant_value_t intl_supported_locales_of(ant_params_t);
ant_value_t intl_resolve(ant_t *js, ant_value_t locales, intl_resolved_t *out);
ant_value_t intl_locale_keyword(ant_t *js, ant_value_t tag, uint8_t field);
ant_value_t intl_locale_with_keyword(ant_t *js, ant_value_t tag, uint8_t field, ant_value_t value);

ant_value_t intl_get_options_object(ant_t *js, ant_value_t options);
ant_value_t intl_coerce_options(ant_t *js, ant_value_t options);
ant_value_t intl_option(ant_t *js, ant_value_t options, const char *key);
ant_value_t intl_option_enum(ant_t *js, ant_value_t options, const char *key, const char *const *allowed, int count, int fallback, int *out);
ant_value_t intl_option_string(ant_t *js, ant_value_t options, const char *key, ant_value_t *out);
ant_value_t intl_option_bool(ant_t *js, ant_value_t options, const char *key, int *out);
ant_value_t intl_default_number(ant_t *js, ant_value_t value, int min, int max, int fallback, int *out);
ant_value_t intl_option_number(ant_t *js, ant_value_t options, const char *key, int min, int max, int fallback, int *out);
ant_value_t intl_locale_matcher(ant_t *js, ant_value_t options);
bool intl_is_type_sequence(const char *text, size_t len);

ant_value_t intl_new_object(ant_t *js, ant_value_t fallback_proto, ant_value_t new_target, int brand);
ant_value_t intl_state(ant_value_t obj, int brand);
ant_value_t intl_incompatible(ant_t *js, const char *method);
bool intl_has_proto(ant_t *js, ant_value_t obj, ant_value_t proto);
ant_value_t intl_unwrap(ant_t *js, ant_value_t self, int brand, ant_value_t proto);
ant_value_t intl_chain(ant_t *js, ant_value_t self, ant_value_t instance, ant_value_t new_target, ant_value_t proto);
int intl_state_int(ant_t *js, ant_value_t state, const char *key);
void intl_state_set_int(ant_t *js, ant_value_t state, const char *key, int value);
ant_value_t intl_make_part(ant_t *js, const char *type, ant_value_t value);
const char *intl_part_name(uint8_t kind);

ant_value_t intl_string_list(ant_t *js, ant_value_t list);
void intl_push_lines(ant_t *js, ant_value_t list, ant_intl_out_t *out);
ant_value_t intl_list_format(ant_t *js, ant_value_t locale, int type, int style, ant_value_t items, bool parts);

ant_value_t intl_resolve_numbering(ant_t *js, ant_value_t options, intl_resolved_t *resolved, ant_value_t *data_locale, ant_value_t *numbering);
ant_value_t intl_out_parts(ant_t *js, ant_intl_out_t *out, bool with_source, ant_value_t unit);
ant_value_t intl_number_format_default(ant_t *js, ant_value_t locale, ant_value_t value, bool parts, ant_value_t unit);
uint64_t intl_default_number_bits(void);
bool intl_is_numbering_system(const char *text, size_t len);
const char *const *intl_sanctioned_units(size_t *count);
const char *const *intl_numbering_systems(size_t *count);

void intl_define_class(ant_t *js, ant_value_t intl, const char *name, ant_value_t ctor, ant_value_t proto, const char *tag, bool locales);

void intl_init_locale(ant_t *js, ant_value_t intl);
void intl_init_listformat(ant_t *js, ant_value_t intl);
void intl_init_number(ant_t *js, ant_value_t intl);
void intl_init_relativetime(ant_t *js, ant_value_t intl);
void intl_init_displaynames(ant_t *js, ant_value_t intl);
void intl_init_duration(ant_t *js, ant_value_t intl);
void intl_init_collator(ant_t *js, ant_value_t intl);
void intl_init_segmenter(ant_t *js, ant_value_t intl);
void intl_init_datetime(ant_t *js, ant_value_t intl);
