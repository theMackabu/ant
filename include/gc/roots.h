#pragma once

#include "types.h"
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>

typedef struct gc_temp_root_scope {
  ant_t *js;
  ant_value_t *items;
  ant_value_t *storage;
  size_t len;
  size_t cap;
  struct gc_temp_root_scope *prev;
} gc_temp_root_scope_t;

typedef struct {
  gc_temp_root_scope_t *scope;
  size_t index;
} gc_temp_root_handle_t;

typedef void (*gc_root_visitor_t)(
  ant_t *js,
  ant_value_t v
);

size_t gc_root_scope(ant_t *js);
_Noreturn void gc_root_pin_failed(void);

bool gc_push_root(ant_t *js, ant_value_t *slot);
bool gc_pin_permanent(ant_t *js, ant_value_t value);
bool gc_temp_root_set(gc_temp_root_handle_t handle, ant_value_t value);
bool gc_temp_root_push(gc_temp_root_scope_t *scope, ant_value_t value);

void gc_pop_roots(ant_t *js, size_t mark);
void gc_visit_roots(ant_t *js, gc_root_visitor_t visitor);
void gc_temp_root_scope_begin(ant_t *js, gc_temp_root_scope_t *scope);
void gc_temp_root_scope_begin_with(ant_t *js, gc_temp_root_scope_t *scope, ant_value_t *storage, size_t cap);
void gc_temp_root_scope_end(gc_temp_root_scope_t *scope);
void gc_temp_root_truncate(gc_temp_root_scope_t *scope, size_t mark);

gc_temp_root_handle_t gc_temp_root_add(gc_temp_root_scope_t *scope, ant_value_t value);
ant_value_t *gc_temp_root_slots(gc_temp_root_scope_t *scope, size_t count);

static inline void gc_root_pin(ant_t *js, ant_value_t *slot) {
  if (__builtin_expect(!gc_push_root(js, slot), 0)) gc_root_pin_failed();
}

static inline bool gc_temp_root_handle_valid(gc_temp_root_handle_t handle) {
  return handle.scope != NULL;
}

#define GC_ROOT_PIN(js, slot) gc_root_pin((js), &(slot))
#define GC_ROOT_SAVE(name, js) size_t name = gc_root_scope((js))
#define GC_ROOT_RESTORE(js, mark) gc_pop_roots((js), (mark))

#define GC_ROOT_SCOPE(name, js)      \
  size_t name = gc_root_scope((js)); \
  _Defer gc_pop_roots((js), name)
