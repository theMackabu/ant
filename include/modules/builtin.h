#pragma once

#include "types.h"

__attribute__((cold, minsize)) 
void init_builtin_module(ant_t *js);

__attribute__((cold, minsize))
void init_builtin_bare_module(ant_t *js);

void Ant_Builtin_Expose(ant_t *js);
void Ant_Builtin_Freeze(ant_t *js);
