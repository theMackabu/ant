#pragma once

#include "types.h"

__attribute__((cold, minsize)) 
void init_wasm_module(ant_t *js);
void wasm_isolate_destroy(ant_t *js);

const uint8_t *Ant_Wasm_ModuleBytes(ant_value_t module, size_t *len);
ant_value_t Ant_Wasm_CloneModule(ant_t *js, ant_value_t module);
ant_value_t Ant_Wasm_CreateModule(ant_t *js, const uint8_t *bytes, size_t len);
