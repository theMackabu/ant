#pragma once

#include "types.h"

__attribute__((cold, minsize)) ant_value_t vm_library(ant_t *js);
ant_value_t js_vm_dynamic_import(ant_t *js, sv_code_unit_t *unit, ant_value_t specifier, ant_value_t options);
