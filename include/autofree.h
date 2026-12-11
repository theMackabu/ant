#pragma once

#include <stdlib.h>

static inline void autofree_slot(void *slot) {
  free(*(void **)slot);
}

#define autofree __attribute__((cleanup(autofree_slot)))
