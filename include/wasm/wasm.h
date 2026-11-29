#pragma once

#include "types.h"

__attribute__((cold, minsize)) 
void init_wasm_module(ant_t *js);
void wasm_isolate_destroy(ant_t *js);
