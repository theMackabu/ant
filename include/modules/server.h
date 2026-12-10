#pragma once

#include "types.h"

__attribute__((cold, minsize)) 
void cleanup_server_module(ant_t *js);

ant_value_t Ant_Server_StartFromExport(ant_t *js, ant_value_t default_export);
int Ant_Server_MaybeStartFromExport(ant_t *js, ant_value_t default_export);
