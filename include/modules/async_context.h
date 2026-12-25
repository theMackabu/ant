#pragma once

#include "types.h"
#include "internal.h"
#include "gc/roots.h"

typedef struct {
  ant_value_t outer;
  size_t root_mark;
} ant_async_scope_t;

typedef struct {
  ant_async_scope_t scope;
  bool scoped;
} ant_host_async_scope_t;

__attribute__((cold, minsize))
void init_async_context_module(ant_t *js);

void Ant_AsyncContext_RebindSlow(ant_t *js, ant_value_t resource);
void Ant_AsyncContext_AttachSlow(ant_t *js, ant_value_t resource, ant_value_t context);
void Ant_AsyncContext_InheritSlow(ant_t *js, ant_value_t resource, ant_value_t parent);

bool Ant_AsyncContext_Find(ant_value_t context, ant_value_t key, ant_value_t *value);
bool Ant_AsyncContext_EnterResourceSlow(ant_t *js, ant_async_scope_t *scope, ant_value_t resource);

ant_value_t Ant_AsyncContext_Capture(ant_t *js, ant_value_t fn);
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

static inline void Ant_AsyncContext_Attach(ant_t *js, ant_value_t resource) {
  if (__builtin_expect(js->async_context == Ant_Value_Undefined, 1)) return;
  Ant_AsyncContext_AttachSlow(js, resource, js->async_context);
}

static inline void Ant_AsyncContext_Inherit(ant_t *js, ant_value_t resource, ant_value_t parent) {
  if (__builtin_expect(!js->async_resources && js->async_context == Ant_Value_Undefined, 1)) return;
  Ant_AsyncContext_InheritSlow(js, resource, parent);
}

static inline bool Ant_AsyncContext_EnterResource(ant_t *js, ant_async_scope_t *scope, ant_value_t resource) {
  if (__builtin_expect(!js->async_resources, 1)) return false;
  return Ant_AsyncContext_EnterResourceSlow(js, scope, resource);
}

static inline void Ant_AsyncContext_Rebind(ant_t *js, ant_value_t resource) {
  if (__builtin_expect(js->async_context == Ant_Value_Undefined && !js->async_resources, 1)) return;
  Ant_AsyncContext_RebindSlow(js, resource);
}

static inline void Ant_AsyncContext_LeaveHost(ant_t *js, ant_async_scope_t *scope) {
  if (__builtin_expect(js->exception != Ant_Value_Undefined && js->uncaught_error != js->exception, 0)) {
    js->uncaught_context = js->async_context;
    js->uncaught_error = js->exception;
  }
  Ant_AsyncContext_Leave(js, scope);
}

static inline void Ant_AsyncContext_EnterHostResource(
  ant_t *js, ant_host_async_scope_t *host_scope, ant_value_t resource
) {
  ant_value_t context = (js->async_resources && is_special_object(resource))
    ? js_get_slot(resource, SLOT_ASYNC_CONTEXT)
    : Ant_Value_Undefined;
  if (vtype(context) != kTypeArray) context = Ant_Value_Undefined;

  host_scope->scoped = context != Ant_Value_Undefined || js->async_context != Ant_Value_Undefined;
  if (__builtin_expect(host_scope->scoped, 0))
    Ant_AsyncContext_Enter(js, &host_scope->scope, context);
}

static inline void Ant_AsyncContext_LeaveHostResource(
  ant_t *js, ant_host_async_scope_t *host_scope
) {
  if (__builtin_expect(host_scope->scoped, 0)) {
    Ant_AsyncContext_LeaveHost(js, &host_scope->scope);
    return;
  }
  if (__builtin_expect(js->async_context != Ant_Value_Undefined, 0)) {
    if (__builtin_expect(js->exception != Ant_Value_Undefined && js->uncaught_error != js->exception, 0)) {
      js->uncaught_context = js->async_context;
      js->uncaught_error = js->exception;
    }
    js->async_context = Ant_Value_Undefined;
  }
}
