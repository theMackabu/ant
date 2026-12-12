#pragma once

#include "types.h"
#include "value.h"
#include "shapes.h"

typedef enum : uint8_t {
  ANT_ARRAY_SITE_WIDE,
  ANT_ARRAY_SITE_MEDIUM,
  ANT_ARRAY_SITE_LARGE,
  ANT_ARRAY_SITE_EXTERNAL,
} ant_array_site_hint_t;

typedef void (*ant_array_site_invalidate_fn)(void *owner);

typedef struct {
  void *owner;
  ant_array_site_invalidate_fn invalidate;
} ant_array_site_dependent_t;

typedef struct {
  uint32_t count;
  uint32_t cap;
  ant_array_site_dependent_t items[];
} ant_array_site_dependents_t;

typedef struct {
  ant_array_site_dependents_t *dependents;
  uint32_t generation;
  uint8_t hint;
} ant_array_site_t;

typedef struct {
  ant_array_site_t *entries;
  uint32_t *free_ids;
  size_t cap;
  size_t free_cap;
  uint32_t count;
  uint32_t free_count;
} ant_array_sites_t;

static constexpr uint32_t ANT_ARRAY_SITE_NONE = UINT32_MAX;
static constexpr uint32_t ANT_ARRAY_SITE_SLOT = 3;
static constexpr ant_value_t ANT_ARRAY_SITE_LINK = ANT_SENTINEL_TAG | (UINT64_C(1) << 46);
static constexpr uint32_t ANT_ARRAY_SITE_CAPACITY[] = { 4, 8, 12, 16 };

static_assert(
  ANT_ARRAY_SITE_CAPACITY[ANT_ARRAY_SITE_WIDE] == ANT_INOBJ_WIDE_SLOTS - ANT_INOBJ_BASE_SLOTS &&
  ANT_ARRAY_SITE_CAPACITY[ANT_ARRAY_SITE_MEDIUM] == ANT_INOBJ_MEDIUM_SLOTS - ANT_INOBJ_BASE_SLOTS &&
  ANT_ARRAY_SITE_CAPACITY[ANT_ARRAY_SITE_LARGE] == ANT_INOBJ_LARGE_SLOTS - ANT_INOBJ_BASE_SLOTS,
  "each tracked hint fills one cell class exactly"
);

static constexpr uint32_t ANT_ARRAY_SITE_ID_MASK = (1u << 24) - 1;
static constexpr uint32_t ANT_ARRAY_SITE_GENERATION_MASK = (1u << 22) - 1;
static constexpr unsigned ANT_ARRAY_SITE_GENERATION_SHIFT = 24;

static_assert(
  ((ant_value_t)ANT_ARRAY_SITE_GENERATION_MASK << ANT_ARRAY_SITE_GENERATION_SHIFT & ANT_ARRAY_SITE_LINK) == 0,
  "site generations fit below the link marker bit"
);

static inline ant_value_t Ant_ArraySite_Link(const ant_array_sites_t *sites, uint32_t site) {
  return ANT_ARRAY_SITE_LINK | ((ant_value_t)sites->entries[site].generation << ANT_ARRAY_SITE_GENERATION_SHIFT) | site;
}

static inline uint32_t Ant_ArraySite_FromLink(const ant_array_sites_t *sites, ant_value_t link) {
  uint32_t site = (uint32_t)link & ANT_ARRAY_SITE_ID_MASK;
  uint32_t generation = (uint32_t)(link >> ANT_ARRAY_SITE_GENERATION_SHIFT) & ANT_ARRAY_SITE_GENERATION_MASK;
  ant_value_t marker = link & ~((ant_value_t)ANT_ARRAY_SITE_GENERATION_MASK << ANT_ARRAY_SITE_GENERATION_SHIFT | ANT_ARRAY_SITE_ID_MASK);
  if (marker != ANT_ARRAY_SITE_LINK || site >= sites->count || sites->entries[site].generation != generation) return ANT_ARRAY_SITE_NONE;
  return site;
}

static inline bool Ant_ArraySite_Tracked(uint8_t hint) {
  return hint < ANT_ARRAY_SITE_EXTERNAL;
}

static inline uint32_t Ant_ArraySite_CellSlots(uint32_t capacity) {
  return capacity <= ANT_INOBJ_MAX_SLOTS - ANT_INOBJ_BASE_SLOTS ? ANT_INOBJ_BASE_SLOTS + capacity : ANT_INOBJ_BASE_SLOTS;
}

uint32_t Ant_ArraySite_Alloc(ant_t *js);
void Ant_ArraySite_Release(ant_t *js, uint32_t site);
void Ant_ArraySite_Reserve(ant_t *js, uint32_t site, uint64_t needed);
void Ant_ArraySite_NoteGrowth(ant_t *js, const ant_object_t *obj, uint64_t needed);
bool Ant_ArraySite_Depend(ant_array_sites_t *sites, uint32_t site, void *owner, ant_array_site_invalidate_fn invalidate);

void Ant_ArraySite_Forget(ant_array_sites_t *sites, uint32_t site, void *owner);
void Ant_ArraySites_Destroy(ant_t *js);
