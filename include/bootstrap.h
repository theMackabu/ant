#pragma once

#include "types.h"

__attribute__((cold, minsize)) 
void ant_bootstrap_modules(ant_t *js);
void ant_bootstrap_realm_intrinsics(ant_t *js);
void ant_bootstrap_web_globals(ant_t *js);
bool ant_bootstrap_bare(ant_t *js);
bool ant_bootstrap_web(ant_t *js);
