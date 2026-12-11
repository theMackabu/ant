#include "silver/code_unit.h"
#include "silver/engine.h"
#include "silver/jit.h"
#include "silver/feedback.h"
#include "silver/eval_env.h"
#include "silver/literal_sites.h"

#include "cage.h"
#include "hash.h"
#include "realm.h"
#include "runtime.h"
#include "gc/roots.h"
#include "shapes.h"
#include "utils.h"

#include <stdlib.h>
#include <string.h>

static constexpr size_t SV_CODE_BLOCK_SIZE = 16 * 1024;
static constexpr uint32_t SV_CODE_SPARE_MAX = 64;

struct sv_code_block {
  sv_code_block_t *next;
  size_t used;
  size_t capacity;
  size_t alloc_size;
  uint32_t live_units;
  alignas(CODE_ARENA_ALIGNMENT) char data[];
};

static sv_code_block_t *block_take(sv_code_units_t *u, size_t size) {
  const size_t block_size = SV_CODE_BLOCK_SIZE;
  
  if (size <= block_size - offsetof(sv_code_block_t, data) && u->spare) {
    sv_code_block_t *block = u->spare;
    u->spare = block->next;
    u->spare_count--;
    block->next = NULL;
    u->held_bytes += block->alloc_size;
    return block;
  }

  size_t alloc_size = block_size;
  size_t need = offsetof(sv_code_block_t, data) + size;
  
  if (need > block_size) alloc_size = (need + block_size - 1) / block_size * block_size;
  sv_code_block_t *block = ant_cage_alloc(alloc_size, _Alignof(sv_code_block_t));
  if (!block) return NULL;

  block->next = NULL;
  block->used = 0;
  block->capacity = alloc_size - offsetof(sv_code_block_t, data);
  block->alloc_size = alloc_size;
  block->live_units = 0;
  u->held_bytes += alloc_size;
  
  return block;
}

static void block_release(sv_code_units_t *u, sv_code_block_t *block) {
  u->held_bytes -= block->alloc_size;
  
  if (block->alloc_size == SV_CODE_BLOCK_SIZE && u->spare_count < SV_CODE_SPARE_MAX) {
    memset(block->data, 0, block->used);
    block->used = 0;
    block->next = u->spare;
    u->spare = block;
    u->spare_count++;
    return;
  }
  
  ant_cage_free(block, block->alloc_size);
}

void *sv_code_unit_bump(sv_code_unit_t *unit, size_t size) {
  if (!unit) return NULL;
  if (size == 0) size = 1;

  sv_code_units_t *u = &unit->js->code_units;
  const size_t mask = (size_t)CODE_ARENA_ALIGNMENT - 1u;
  size = (size + mask) & ~mask;

  sv_code_block_t *block = u->current;
  if (!block || block->used + size > block->capacity) {
    sv_code_block_t *fresh = block_take(u, size);
    if (!fresh) return NULL;
    
    if (fresh->alloc_size == SV_CODE_BLOCK_SIZE) {
      if (block && block->live_units == 0) block_release(u, block);
      u->current = fresh;
    }
    
    block = fresh;
  }

  if (unit->block_count == 0 || unit->blocks[unit->block_count - 1] != block) {
    sv_code_block_t **blocks = vec_grow(unit->blocks, &unit->block_cap, unit->block_count + 1, sizeof(*blocks), 8);
    if (!blocks) {
      if (block != u->current) block_release(u, block);
      return NULL;
    }
    
    unit->blocks = blocks;
    unit->blocks[unit->block_count++] = block;
    block->live_units++;
  }

  void *ptr = block->data + block->used;
  block->used += size;
  unit->js->gc.code_alloc += size;
  
  return ptr;
}

void *sv_code_bump(ant_t *js, size_t size) {
  sv_code_unit_t *unit = js->code_units.active;
  return unit ? sv_code_unit_bump(unit, size) : code_arena_bump(js, size);
}

const char *sv_code_text(ant_t *js, const char *code, size_t len) {
  sv_code_unit_t *unit = js->code_units.active;
  
  if (!unit) return code_arena_alloc(js, code, len);
  if (!code || len == 0) return NULL;
  
  char *dest = sv_code_unit_bump(unit, len + 1);
  if (!dest) return NULL;
  
  memcpy(dest, code, len);
  dest[len] = '\0';
  
  return dest;
}

void sv_code_unit_pin(sv_code_unit_t *unit) {
  if (!unit || unit->pins++) return;
  sv_code_units_t *u = &unit->js->code_units;
  unit->pinned_prev = NULL;
  unit->pinned_next = u->pinned;
  if (u->pinned) u->pinned->pinned_prev = unit;
  u->pinned = unit;
}

void sv_code_unit_unpin(sv_code_unit_t *unit) {
  if (!unit || !unit->pins || --unit->pins) return;
  sv_code_units_t *u = &unit->js->code_units;
  if (unit->pinned_prev) unit->pinned_prev->pinned_next = unit->pinned_next;
  else u->pinned = unit->pinned_next;
  if (unit->pinned_next) unit->pinned_next->pinned_prev = unit->pinned_prev;
  unit->pinned_prev = unit->pinned_next = NULL;
}

sv_code_unit_t *sv_code_unit_begin(ant_t *js) {
  sv_code_unit_t *unit = calloc(1, sizeof(*unit));
  if (!unit) return NULL;

  unit->js = js;
  sv_code_unit_pin(unit);
  
  unit->compiling = true;
  js->code_units.held_bytes += SV_CODE_UNIT_OVERHEAD;
  js->gc.code_alloc += SV_CODE_UNIT_OVERHEAD;
  unit->outer = js->code_units.active;
  unit->next = js->code_units.units;
  js->code_units.units = unit;
  js->code_units.unit_count++;
  js->code_units.active = unit;
  
  return unit;
}

void sv_code_unit_finish(sv_code_unit_t *unit) {
  if (!unit) return;
  
  unit->js->code_units.active = unit->outer;
  unit->outer = NULL;
  unit->compiling = false;
  free(unit->compile_roots);
  unit->compile_roots = NULL;
  unit->compile_root_count = unit->compile_root_cap = 0;

  ant_t *js = unit->js;
  if (js->gc.code_alloc >= gc_code_major_threshold(js)) gc_run(js);
}

void sv_code_unit_charge(ant_t *js, size_t bytes) {
  if (js->code_units.active) js->gc.code_alloc += bytes;
}

void sv_func_alloc_ic_slots(ant_t *js, sv_func_t *func) {
  size_t size = (size_t)func->ic_count * sizeof(sv_ic_entry_t);
  sv_ic_entry_t *slots = func->unit ? sv_code_unit_bump(func->unit, size) : code_arena_bump(js, size);
  if (!slots) return;
  memset(slots, 0, size);
  if (func->unit) for (uint16_t i = 0; i < func->ic_count; i++) slots[i].shape_ref_mask = SV_IC_UNIT_OWNED;
  func->ic_slots = slots;
}

void sv_code_unit_add_func(ant_t *js, sv_func_t *func) {
  if (!func) return;
  
  sv_code_unit_t *unit = js->code_units.active;
  sv_func_t **head = unit ? &unit->funcs : &js->code_units.unowned_funcs;
  
  func->unit = unit;
  func->unit_next = *head;
  *head = func;
}

bool sv_code_unit_root(ant_t *js, ant_value_t value) {
  sv_code_unit_t *unit = js->code_units.active;
  if (!unit) return true;
  
  ant_value_t *roots = vec_grow(
    unit->compile_roots, &unit->compile_root_cap,
    unit->compile_root_count + 1, sizeof(*roots), 8
  );
  
  if (!roots) return false;
  unit->compile_roots = roots;
  
  unit->compile_roots[unit->compile_root_count++] = value;
  return true;
}

bool sv_code_unit_retain_template(ant_t *js, sv_func_t *func, ant_value_t value) {
  if (!func || !func->unit) return gc_pin_permanent(js, value);

  sv_code_units_t *u = &js->code_units;
  ant_value_t *young = vec_grow(
    u->young_values, &u->young_cap,
    u->young_len + 1, sizeof(*young), 64
  );
  
  if (!young) return false;
  u->young_values = young;
  
  u->young_values[u->young_len++] = value;
  return true;
}

bool sv_code_retain_value(ant_t *js, ant_value_t value) {
  sv_code_units_t *u = &js->code_units;
  ant_value_t *young = vec_grow(u->young_values, &u->young_cap, u->young_len + 1, sizeof(*young), 64);
  if (!young) return false;
  
  u->young_values = young;
  u->young_values[u->young_len++] = value;
  
  return true;
}

bool sv_code_depend(ant_t *js, sv_func_t *owner, sv_func_t *target) {
  if (!target || !target->unit || !owner || owner == target) return true;
  if (owner->unit == target->unit) return true;
  
  if (!owner->unit) {
    sv_code_units_t *u = &js->code_units;
    for (size_t i = 0; i < u->code_root_len; i++) if (u->code_roots[i] == target) return true;
    
    sv_func_t **roots = vec_grow(u->code_roots, &u->code_root_cap, u->code_root_len + 1, sizeof(*roots), 16);
    if (!roots) return false;
    
    u->code_roots = roots;
    u->code_roots[u->code_root_len++] = target;
    
    return true;
  }
  
  sv_func_sidecar_t *sidecar = sv_func_ensure_sidecar(owner);
  if (!sidecar) return false;
  for (uint32_t i = 0; i < sidecar->code_dep_count; i++) if (sidecar->code_deps[i] == target) return true;
  
  if (sidecar->code_dep_count == sidecar->code_dep_cap) {
    uint32_t cap = sidecar->code_dep_cap ? sidecar->code_dep_cap * 2 : 4;
    sv_func_t **deps = realloc(sidecar->code_deps, cap * sizeof(*deps));
    if (!deps) return false;
    
    sidecar->code_deps = deps;
    sidecar->code_dep_cap = cap;
  }
  
  sidecar->code_deps[sidecar->code_dep_count++] = target;
  return true;
}

bool sv_code_units_watch_feedback(sv_func_t *func, sv_func_t *callee) {
  if (func->fb_unit_watched) return true;
  sv_code_units_t *u = &callee->unit->js->code_units;
  
  sv_func_t **watch = vec_grow(
    u->fb_watch, &u->fb_watch_cap,
    u->fb_watch_len + 1, sizeof(*watch), 64
  );
  
  if (!watch) return false;
  u->fb_watch = watch;
  
  u->fb_watch[u->fb_watch_len++] = func;
  func->fb_unit_watched = true;
  
  return true;
}

static void func_free_sidecar(ant_t *js, sv_func_t *func) {
  uintptr_t raw = (uintptr_t)func->type_feedback;
  
  if (!(raw & ant_sidecar)) return;
  sv_func_sidecar_t *sidecar = (sv_func_sidecar_t *)(raw & ~ant_sidecar);
  
  if (sidecar->opt_state) opt_tier_func_free(js, func);
  sv_jit_release_modules(js, func);
  
  free(sidecar->code_deps);
  free(sidecar->type_feedback);
  free(sidecar->elem_types);
  free(sidecar->jit_await_map);
  free(sidecar->builder_targets);
  
  sv_try_table_free(sidecar->try_table);
  free(sidecar);
  
  func->type_feedback = NULL;
}

static void func_release(ant_t *js, sv_func_t *func) {
  Silver_ArraySites_Release(js, func);
  for (uint32_t i = 0; i < func->literal_site_count; i++) {
    sv_literal_site_t *site = &func->literal_sites[i];
    if (site->block) gc_shared_elements_release(js, site->block);
    site->block = NULL;
  }
  
  uintptr_t raw = (uintptr_t)func->type_feedback;
  
  if (raw & ant_sidecar) {
    sv_func_sidecar_t *sidecar = (sv_func_sidecar_t *)(raw & ~ant_sidecar);
    if (sidecar->ctor_proto_shape_registered) {
      ant_shape_t *shape = sidecar->ctor_proto_shape;
      sidecar->ctor_proto_shape = SV_IC_SHAPE_SLOT_DEAD;
      if (shape) ant_shape_release(shape);
    }
  } else free(func->type_feedback);

  free(func->local_type_feedback);
  free(func->call_target_fb);
  
  if (!(raw & ant_sidecar)) func->type_feedback = NULL;
  func->local_type_feedback = NULL;
  func->call_target_fb = NULL;

  for (uint32_t i = 0; func->obj_sites && i < func->obj_site_count; i++) {
    ant_shape_t *shape = func->obj_sites[i].shared_shape;
    func->obj_sites[i].shared_shape = NULL;
    if (shape) ant_shape_release(shape);
  }

  for (uint32_t i = 0; func->ic_slots && i < func->ic_count; i++) {
    sv_ic_entry_t *ic = &func->ic_slots[i];
    sv_gf_poly_free(js, ic);
    sv_pf_poly_free(js, ic);
    
    ant_shape_t **slots[3] = {
      (ic->shape_ref_mask & SV_IC_SHAPE_REF_CACHED)   ? &ic->cached_shape         : NULL,
      (ic->shape_ref_mask & SV_IC_SHAPE_REF_ADD_FROM) ? &ic->guard.add.from_shape : NULL,
      (ic->shape_ref_mask & SV_IC_SHAPE_REF_ADD_TO)   ? &ic->guard.add.to_shape   : NULL,
    };
    
    for (int k = 0; k < 3; k++) {
      if (!slots[k]) continue;
      ant_shape_t *shape = *slots[k];
      *slots[k] = SV_IC_SHAPE_SLOT_DEAD;
      if (shape) ant_shape_release(shape);
    }
    
    ic->shape_ref_mask = 0;
  }
}

static void unit_free(ant_t *js, sv_code_unit_t *unit) {
  sv_code_units_t *u = &js->code_units;
  
  for (sv_func_t *func = unit->funcs; func; func = func->unit_next) {
    func_release(js, func);
    func_free_sidecar(js, func);
  }
  
  u->held_bytes -= SV_CODE_UNIT_OVERHEAD;
  
  for (size_t i = 0; i < unit->block_count; i++) {
    sv_code_block_t *block = unit->blocks[i];
    if (--block->live_units == 0 && block != u->current) block_release(u, block);
  }
  
  free(unit->blocks);
  free(unit->compile_roots);
  free(unit);
}

void sv_code_units_sweep(ant_t *js, uint64_t epoch) {
  sv_code_units_t *u = &js->code_units;
  sv_code_unit_t *dying = NULL;

  for (sv_code_unit_t **link = &u->units; *link;) {
    sv_code_unit_t *unit = *link;
    if (!sv_code_unit_dying(unit, epoch)) {
      link = &unit->next;
      continue;
    }
    
    *link = unit->next;
    u->unit_count--;
    
    unit->next = dying;
    dying = unit;
  }

  if (dying) sv_jit_forget_dying(js, epoch);
  for (sv_code_unit_t *unit = dying, *next; unit; unit = next) {
    next = unit->next;
    unit_free(js, unit);
  }
}

static constexpr uint32_t SV_EVAL_CACHE_SLOTS = 128;
static constexpr uint32_t SV_EVAL_CACHE_SEEN = 512;
static constexpr size_t SV_EVAL_CACHE_MAX_SOURCE = 8192;
static constexpr uint8_t SV_EVAL_CACHE_MAX_FORKS = 3;

typedef struct {
  uint64_t hash;
  char *source;
  sv_func_t *func;
  const void *scope;
  const char *filename;
  uint32_t len;
  uint16_t bits;
  uint8_t layout_count;
  bool used;
  bool shared;
  uint8_t forks;
  const void *layout[SV_EVAL_LAYOUT_MAX];
} sv_eval_cache_entry_t;

struct sv_eval_cache {
  uint32_t seen[SV_EVAL_CACHE_SEEN];
  sv_eval_cache_entry_t entries[SV_EVAL_CACHE_SLOTS];
};

static void eval_cache_drop(sv_eval_cache_entry_t *entry) {
  if (!entry->func) return;
  sv_code_unit_unpin(entry->func->unit);
  free(entry->source);
  *entry = (sv_eval_cache_entry_t){0};
}

bool sv_eval_cache_key(
  ant_t *js, sv_eval_cache_key_t *key, const char *source, size_t len, uint16_t bits, const void *scope
) {
  if (
    len == 0 || len > SV_EVAL_CACHE_MAX_SOURCE ||
    js->realm != js->main_realm || is_object_type(js->global_sandbox) ||
    js->codegen_blocked
  ) return false;

  key->hash = ant_hash_mix(hash_key(source, len), ant_hash_secret[3] ^ bits);
  key->source = source;
  key->scope = scope;
  key->len = (uint32_t)len;
  key->bits = bits;

  return true;
}

bool sv_eval_cache_key_bind(ant_t *js, sv_eval_cache_key_t *key, ant_value_t env) {
  uint32_t count = sv_eval_env_layout(js, env, key->layout, SV_EVAL_LAYOUT_MAX);
  if (!count) return false;

  for (uint32_t i = 0; i < count; i++) key->hash = ant_hash_mix(key->hash, (uint64_t)(uintptr_t)key->layout[i]);
  key->layout_count = (uint8_t)count;
  key->fork = false;
  return true;
}

static inline sv_eval_cache_entry_t *eval_cache_match(ant_t *js, uint64_t hash, const sv_eval_cache_key_t *key) {
  sv_eval_cache_t *cache = js->code_units.eval_cache;
  if (!cache) return NULL;

  sv_eval_cache_entry_t *entry = &cache->entries[hash & (SV_EVAL_CACHE_SLOTS - 1)];
  if (
    entry->hash != hash || entry->len != key->len ||
    entry->bits != key->bits || entry->filename != js->filename ||
    memcmp(entry->source, key->source, key->len) != 0
  ) return NULL;

  return entry;
}

static inline uint64_t eval_cache_fork_hash(const sv_eval_cache_key_t *key) {
  return ant_hash_mix(key->hash, (uint64_t)(uintptr_t)key->scope ^ ant_hash_secret[2]);
}

static inline bool eval_cache_sighted(sv_eval_cache_t *cache, uint64_t hash) {
  uint32_t *seen = &cache->seen[(hash >> 8) & (SV_EVAL_CACHE_SEEN - 1)];
  uint32_t print = (uint32_t)(hash >> 32) | 1u;
  if (*seen == print) return true;

  *seen = print;
  return false;
}

static __attribute__((noinline)) sv_func_t *eval_cache_find_scope(
  ant_t *js, sv_eval_cache_entry_t *entry, sv_eval_cache_key_t *key
) {
  uint64_t hash = eval_cache_fork_hash(key);
  sv_eval_cache_entry_t *fork = eval_cache_match(js, hash, key);
  key->fork = false;

  if (fork) {
    fork->used = true;
    if (entry) entry->used = true;
    return fork->func;
  }

  if (!entry) return NULL;
  entry->used = true;

  if (!eval_cache_sighted(js->code_units.eval_cache, hash)) return entry->func;
  if (entry->forks == SV_EVAL_CACHE_MAX_FORKS || ((hash ^ key->hash) & (SV_EVAL_CACHE_SLOTS - 1)) == 0) {
    entry->shared = true;
    return entry->func;
  }

  key->fork = true;
  return NULL;
}

__attribute__((always_inline)) sv_func_t *sv_eval_cache_find(ant_t *js, sv_eval_cache_key_t *key) {
  sv_eval_cache_entry_t *entry = eval_cache_match(js, key->hash, key);
  if (!entry || !((entry->scope == key->scope) | entry->shared)) return eval_cache_find_scope(js, entry, key);

  entry->used = true;
  return entry->func;
}

sv_func_t *sv_eval_cache_find_bound(ant_t *js, const sv_eval_cache_key_t *key) {
  sv_eval_cache_entry_t *entry = eval_cache_match(js, key->hash, key);
  if (
    !entry || entry->layout_count != key->layout_count ||
    memcmp(entry->layout, key->layout, key->layout_count * sizeof(key->layout[0])) != 0
  ) return NULL;

  entry->used = true;
  return entry->func;
}

void sv_eval_cache_store(ant_t *js, const sv_eval_cache_key_t *key, sv_func_t *func, bool bound) {
  if (!func || !func->unit || memchr(key->source, '`', key->len)) return;
  uint8_t layout_count = bound ? key->layout_count : 0;
  sv_eval_cache_t *cache = js->code_units.eval_cache;
  
  if (!cache) {
    cache = calloc(1, sizeof(*cache));
    if (!cache) return;
    js->code_units.eval_cache = cache;
  }

  uint64_t hash = key->fork ? eval_cache_fork_hash(key) : key->hash;
  if (!key->fork && !eval_cache_sighted(cache, hash)) return;

  char *source = malloc(key->len);
  if (!source) return;
  memcpy(source, key->source, key->len);

  if (key->fork) cache->entries[key->hash & (SV_EVAL_CACHE_SLOTS - 1)].forks++;
  sv_eval_cache_entry_t *entry = &cache->entries[hash & (SV_EVAL_CACHE_SLOTS - 1)];
  eval_cache_drop(entry);
  sv_code_unit_pin(func->unit);
  
  *entry = (sv_eval_cache_entry_t){
    .hash = hash, .source = source, .func = func, .scope = key->scope, .filename = func->filename,
    .len = key->len, .bits = key->bits, .layout_count = layout_count, .used = true,
  };
  for (uint8_t i = 0; i < layout_count; i++) entry->layout[i] = key->layout[i];
}

void sv_eval_cache_age(ant_t *js) {
  sv_eval_cache_t *cache = js->code_units.eval_cache;
  if (!cache) return;

  for (uint32_t i = 0; i < SV_EVAL_CACHE_SLOTS; i++) {
    sv_eval_cache_entry_t *entry = &cache->entries[i];
    if (entry->used && !entry->layout_count) entry->used = false;
    else eval_cache_drop(entry);
  }
}

void sv_eval_cache_clear(ant_t *js) {
  sv_eval_cache_t *cache = js->code_units.eval_cache;
  if (!cache) return;

  for (uint32_t i = 0; i < SV_EVAL_CACHE_SLOTS; i++) eval_cache_drop(&cache->entries[i]);
  free(cache);
  js->code_units.eval_cache = NULL;
}

static void units_check_pins(ant_t *js) {
#ifndef NDEBUG
  if (js->vm_exec_depth) return;
  Ant_Assert(!js->code_units.pinned, "code unit still pinned at teardown (missing sv_code_unit_unpin)");
#endif
}

void sv_code_units_destroy(ant_t *js) {
  sv_code_units_t *u = &js->code_units;
  sv_eval_cache_clear(js);
  units_check_pins(js);

  for (sv_func_t *func = u->unowned_funcs; func; func = func->unit_next) {
    func_release(js, func);
    func_free_sidecar(js, func);
  }
  
  u->unowned_funcs = NULL;

  for (sv_code_unit_t *unit = u->units, *next; unit; unit = next) {
    next = unit->next;
    unit_free(js, unit);
  }
  
  u->units = NULL;
  u->pinned = NULL;
  u->unit_count = 0;

  if (u->current) ant_cage_free(u->current, u->current->alloc_size);
  u->current = NULL;

  for (sv_code_block_t *block = u->spare, *next; block; block = next) {
    next = block->next;
    ant_cage_free(block, block->alloc_size);
  }
  
  u->spare = NULL;
  u->spare_count = 0;

  free(u->young_values);
  u->young_values = NULL;
  u->young_len = u->young_cap = 0;

  free(u->code_roots);
  u->code_roots = NULL;
  u->code_root_len = u->code_root_cap = 0;

  free(u->fb_watch);
  u->fb_watch = NULL;
  u->fb_watch_len = u->fb_watch_cap = 0;
}
