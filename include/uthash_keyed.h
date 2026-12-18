#pragma once

#ifdef UTHASH_H
#error "include uthash_keyed.h instead of uthash.h"
#endif

#include "hash.h"

#define HASH_FUNCTION(keyptr, keylen, hashv) \
  ((hashv) = (unsigned)hash_key((const char *)(keyptr), (size_t)(keylen)))

#include <uthash.h>
