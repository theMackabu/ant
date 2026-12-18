#include <uv.h>
#include "hash.h"

ant_hash_key_t ant_hash_process_key = {
  .seed = 0,
  .secret = { 0x2d358dccaa6c78a5ULL, 0x8bb84b93962eacc9ULL, 0x4b33a62ed433d4a3ULL },
};

static const uint8_t hash_balanced_bytes[] = {
  15,  23,  27,  29,  30,  39,  43,  45,  46,  51,  53,  54,  57,  58,
  60,  71,  75,  77,  78,  83,  85,  86,  89,  90,  92,  99,  101, 102,
  105, 106, 108, 113, 114, 116, 120, 135, 139, 141, 142, 147, 149, 150,
  153, 154, 156, 163, 165, 166, 169, 170, 172, 177, 178, 180, 184, 195,
  197, 198, 201, 202, 204, 209, 210, 212, 216, 225, 226, 228, 232, 240,
};

static uv_once_t hash_once = UV_ONCE_INIT;
static uint64_t hash_requested_seed = 0;
static uint64_t hash_applied_seed = 0;

static uint64_t Hash_NextWord(uint64_t *state) {
  *state += ant_hash_secret[0];
  return ant_hash_mix(*state, *state ^ ant_hash_secret[1]);
}

static uint64_t Hash_NextSecret(uint64_t *state) {
  uint64_t secret = 0;
  do {
    secret = 0;
    for (unsigned shift = 0; shift < 64; shift += 8) {
      uint8_t byte = hash_balanced_bytes[Hash_NextWord(state) % sizeof(hash_balanced_bytes)];
      secret |= (uint64_t)byte << shift;
    }
  } while (!(secret & 1));
  return secret;
}

static uint64_t Hash_RandomSeed(void) {
  uint64_t seed = 0;
  if (uv_random(NULL, NULL, &seed, sizeof(seed), 0, NULL) == 0 && seed) return seed;

  seed = uv_hrtime() ^ ((uint64_t)uv_os_getpid() << 32) ^ (uint64_t)(uintptr_t)&seed;
  return ant_hash_mix(seed ^ ant_hash_secret[4], ant_hash_secret[5]) | 1;
}

static void Hash_InitializeOnce(void) {
  uint64_t seed = hash_requested_seed ? hash_requested_seed : Hash_RandomSeed();
  uint64_t state = seed;
  ant_hash_key_t key;

  for (unsigned i = 0; i < 3; i++) key.secret[i] = Hash_NextSecret(&state);
  key.seed = ant_hash_premix_seed(seed, key.secret);
  ant_hash_process_key = key;
  hash_applied_seed = seed;
}

void Ant_Hash_Initialize(void) {
  uv_once(&hash_once, Hash_InitializeOnce);
}

bool Ant_Hash_SetSeed(uint64_t seed) {
  if (!seed) return false;
  hash_requested_seed = seed;
  Ant_Hash_Initialize();
  return hash_applied_seed == seed;
}
