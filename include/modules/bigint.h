#pragma once

#include "types.h"

__attribute__((cold, minsize)) 
void init_bigint_module(ant_t *js);

ant_value_t bigint_add(ant_t *js, ant_value_t a, ant_value_t b);
ant_value_t bigint_sub(ant_t *js, ant_value_t a, ant_value_t b);
ant_value_t bigint_mul(ant_t *js, ant_value_t a, ant_value_t b);
ant_value_t bigint_div(ant_t *js, ant_value_t a, ant_value_t b);
ant_value_t bigint_mod(ant_t *js, ant_value_t a, ant_value_t b);
ant_value_t bigint_neg(ant_t *js, ant_value_t a);
ant_value_t bigint_exp(ant_t *js, ant_value_t base, ant_value_t exp);

ant_value_t bigint_shift_left(ant_t *js, ant_value_t value, uint64_t shift);
ant_value_t bigint_shift_right(ant_t *js, ant_value_t value, uint64_t shift);
ant_value_t bigint_shift_right_logical(ant_t *js, ant_value_t value, uint64_t shift);
ant_value_t bigint_bitand(ant_t *js, ant_value_t a, ant_value_t b);
ant_value_t bigint_bitor(ant_t *js, ant_value_t a, ant_value_t b);
ant_value_t bigint_bitxor(ant_t *js, ant_value_t a, ant_value_t b);
ant_value_t bigint_bitnot(ant_t *js, ant_value_t value);
ant_value_t bigint_asint_bits(ant_t *js, ant_value_t arg, uint64_t *bits_out);
ant_value_t bigint_from_int64(ant_t *js, int64_t value);
ant_value_t bigint_from_uint64(ant_t *js, uint64_t value);
ant_value_t bigint_from_limbs(ant_t *js, const uint32_t *limbs, size_t count, bool negative);
ant_value_t bigint_from_integral_double(ant_t *js, double value);
ant_value_t bigint_from_value(ant_t *js, ant_value_t arg);
ant_value_t bigint_to_bigint(ant_t *js, ant_value_t value);
ant_value_t bigint_from_string_literal(ant_t *js, ant_value_t value);

bool bigint_to_int64_wrapping(ant_t *js, ant_value_t value, int64_t *out);
bool bigint_to_uint64_wrapping(ant_t *js, ant_value_t value, uint64_t *out);
bool bigint_to_uint64_checked(ant_t *js, ant_value_t value, uint64_t *out);
bool bigint_to_int64_checked(ant_t *js, ant_value_t value, int64_t *out);

bool bigint_is_negative(ant_t *js, ant_value_t v);
bool bigint_is_zero(ant_t *js, ant_value_t v);
double bigint_to_double(ant_t *js, ant_value_t v);

size_t bigint_digits_len(ant_t *js, ant_value_t v);
size_t strbigint(ant_t *js, ant_value_t value, char *buf, size_t len);
int bigint_compare(ant_t *js, ant_value_t a, ant_value_t b);
const uint32_t *bigint_limbs(ant_t *js, ant_value_t v, size_t *count);
