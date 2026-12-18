#pragma once

#ifdef UTHASH_H
#error "include uthash_keyed.h instead of uthash.h"
#endif

#include "hash.h"

#define HASH_FUNCTION(keyptr, keylen, hashv) \
  ((hashv) = (unsigned)Ant_Hash_Keyed((const char *)(keyptr), (size_t)(keylen)))

#include <uthash.h>
