#pragma once

#include <stddef.h>
#include "types.h"

__attribute__((cold, minsize)) void init_crypto_module(ant_t *js);
__attribute__((cold, minsize)) ant_value_t crypto_library(ant_t *js);

int Ant_Crypto_FillRandom(void *buf, size_t len);
int Ant_Crypto_RandomUUID(char out[37]);
