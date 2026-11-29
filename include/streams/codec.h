#pragma once

#include "types.h"
#include <stdbool.h>

__attribute__((cold, minsize)) 
void init_codec_stream_module(ant_t *js);
