#pragma once

#include "types.h"
#include "internal.h"
#include "gc/roots.h"

typedef struct {
  ant_value_t outer;
  size_t root_mark;
} ant_async_scope_t;

void init_async_context_module(ant_t *js);

bool Ant_AsyncContext_Find(ant_value_t context, ant_value_t key, ant_value_t *value);
ant_value_t Ant_AsyncContext_Lookup(ant_t *js, ant_value_t key, ant_value_t fallback);
ant_value_t Ant_AsyncContext_Extend(ant_t *js, ant_value_t context, ant_value_t key, ant_value_t value);
ant_value_t Ant_AsyncContext_Without(ant_t *js, ant_value_t context, ant_value_t key);
ant_value_t Ant_AsyncContext_Run(ant_t *js, ant_value_t context, ant_value_t fn, ant_value_t this_val, ant_args_t);
ant_value_t Ant_AsyncContext_CreateInstance(ant_t *js, ant_value_t fallback_proto, ant_value_t new_target, int brand);
ant_value_t Ant_AsyncContext_Bind(ant_t *js, ant_value_t context, ant_value_t fn, ant_value_t this_val);

static inline void Ant_AsyncContext_Enter(ant_t *js, ant_async_scope_t *scope, ant_value_t context) {
  scope->outer = js->async_context;
  js->async_context = context;
  if (__builtin_expect(scope->outer == Ant_Value_Undefined, 1)) return;
  scope->root_mark = gc_root_scope(js);
  gc_root_pin(js, &scope->outer);
}

static inline void Ant_AsyncContext_Leave(ant_t *js, ant_async_scope_t *scope) {
  js->async_context = scope->outer;
  if (__builtin_expect(scope->outer != Ant_Value_Undefined, 0)) gc_pop_roots(js, scope->root_mark);
}
