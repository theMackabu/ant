#pragma once

#include <stdint.h>
#include "types.h"

void gc_strings_begin(ant_t *js);
void gc_strings_sweep(ant_t *js);
void gc_strings_destroy(ant_t *js);

void gc_strings_mark(ant_t *js, const void *ptr);
void gc_strings_mark_shared(ant_t *js, const void *ptr);

void gc_strings_epoch_bump(void);
uint64_t gc_strings_sweep_epoch(void);
