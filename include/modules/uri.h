#pragma once

#include "types.h"

__attribute__((cold, minsize)) 
void init_uri_module(ant_t *js);

ant_value_t js_encodeURI(ant_params_t);
ant_value_t js_decodeURI(ant_params_t);

ant_value_t js_encodeURIComponent(ant_params_t);
ant_value_t js_decodeURIComponent(ant_params_t);
