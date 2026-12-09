#pragma once

#include "types.h"

__attribute__((cold, minsize)) 
ant_value_t os_library(ant_t *js);
ant_value_t os_platform_library(ant_t *js);
