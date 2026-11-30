#pragma once

#include "types.h"

__attribute__((cold, minsize)) 
void init_intl_module(ant_t *js);
bool Ant_Intl_NumberFormatIsDefault(ant_t *js, ant_value_t locales, ant_value_t options);

ant_value_t Ant_Intl_CaseMap(ant_t *js, ant_value_t str, ant_value_t locales, bool upper, bool *handled);
ant_value_t Ant_Intl_Compare(ant_t *js, ant_value_t left, ant_value_t right, ant_value_t locales, ant_value_t options);
ant_value_t Ant_Intl_TemporalToLocaleString(ant_t *js, ant_value_t value, ant_value_t locales, ant_value_t options);
ant_value_t Ant_Intl_DurationToLocaleString(ant_t *js, ant_value_t value, ant_value_t locales, ant_value_t options);
ant_value_t Ant_Intl_DateToLocaleString(ant_t *js, double time, ant_value_t locales, ant_value_t options, int kind);
ant_value_t Ant_Intl_NumberToLocaleString(ant_t *js, ant_value_t value, ant_value_t locales, ant_value_t options);
