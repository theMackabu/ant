#pragma once

#include "types.h"
#include "internal.h"
#include "gc/roots.h"

typedef struct {
  ant_value_t outer;
  size_t root_mark;
} ant_async_scope_t;

__attribute__((cold, minsize))
void init_async_context_module(ant_t *js);

void Ant_AsyncContext_Record(ant_t *js, ant_value_t resource);
void Ant_AsyncContext_AttachSlow(ant_t *js, ant_value_t resource, ant_value_t context);
void Ant_AsyncContext_EnterHost(ant_t *js, ant_async_scope_t *scope, ant_value_t context);
void Ant_AsyncContext_LeaveScope(ant_t *js, ant_async_scope_t *scope);
void Ant_AsyncContext_LeaveHost(ant_t *js, ant_async_scope_t *scope);
void Ant_AsyncContext_EnterLoop(ant_t *js);
void Ant_AsyncContext_LeaveLoop(ant_t *js);
void Ant_AsyncContext_Settle(ant_t *js);

bool Ant_AsyncContext_Find(ant_value_t context, ant_value_t key, ant_value_t *value);
bool Ant_AsyncContext_EnterResource(ant_t *js, ant_async_scope_t *scope, ant_value_t resource);

ant_value_t Ant_AsyncContext_Recorded(ant_value_t resource, ant_value_t fallback);
ant_value_t Ant_AsyncContext_Capture(ant_t *js, ant_value_t fn);
ant_value_t Ant_AsyncContext_Lookup(ant_t *js, ant_value_t key, ant_value_t fallback);
ant_value_t Ant_AsyncContext_Extend(ant_t *js, ant_value_t context, ant_value_t key, ant_value_t value);
ant_value_t Ant_AsyncContext_Without(ant_t *js, ant_value_t context, ant_value_t key);
ant_value_t Ant_AsyncContext_Run(ant_t *js, ant_value_t context, ant_value_t fn, ant_value_t this_val, ant_args_t);
ant_value_t Ant_AsyncContext_CallHost(ant_t *js, ant_value_t context, ant_value_t fn, ant_value_t this_val, ant_args_t);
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

static inline void Ant_AsyncContext_Attach(ant_t *js, ant_value_t resource) {
  if (__builtin_expect(js->async_context == Ant_Value_Undefined, 1)) return;
  Ant_AsyncContext_AttachSlow(js, resource, js->async_context);
}

static inline void Ant_AsyncContext_Inherit(ant_t *js, ant_value_t resource, ant_value_t parent) {
  if (__builtin_expect(!js->async_resources, 1)) return;
  // Copy the listen mapping even when it is explicitly empty. The socket
  // constructor may already have attached the loop's startup mapping.
  js_set_slot_wb(js, resource, SLOT_ASYNC_CONTEXT, js_get_slot(parent, SLOT_ASYNC_CONTEXT));
}

// A listener can construct the isolate's first AsyncLocalStorage during an
// otherwise unscoped dispatch. Settle only after all its listeners returned.
static inline void Ant_AsyncContext_AfterDispatch(ant_t *js) {
  if (__builtin_expect(js->async_context_dirty, 0)) Ant_AsyncContext_Settle(js);
}

static inline void Ant_AsyncContext_Rebind(ant_t *js, ant_value_t resource) {
  if (__builtin_expect(js->async_context == Ant_Value_Undefined && !js->async_resources, 1)) return;
  Ant_AsyncContext_Record(js, resource);
}
