#pragma once

#include "silver/engine.h"

ant_value_t Silver_Literal_Create(ant_t *js, sv_func_t *func, uint32_t index);
void Silver_Literal_InitElement(ant_t *js, ant_value_t arr, uint32_t index, ant_value_t value);

void Silver_ArraySites_Assign(ant_t *js, sv_func_t *func, const uint32_t *offsets, uint32_t count);
void Silver_ArraySites_Release(ant_t *js, sv_func_t *func);
