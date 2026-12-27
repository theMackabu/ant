#ifndef ANT_FOREIGN_CALL_H
#define ANT_FOREIGN_CALL_H

#include "isolate.h"
#ifdef ANT_DEBUG_BUILD
#include "ant/base.h"
#endif

typedef enum {
  ANT_FOREIGN_NATIVE,
  ANT_FOREIGN_EMBED,
  ANT_FOREIGN_WASM,
#ifdef ANT_DEBUG_BUILD
  ANT_FOREIGN_SQLITE,
#else
  ANT_FOREIGN_SQLITE = ANT_FOREIGN_NATIVE,
#endif
} ant_foreign_kind_t;

typedef struct ant_foreign_call {
  struct ant_foreign_call *prev;
  uintptr_t fp;
  ant_foreign_kind_t kind;
} ant_foreign_call_t;

static inline __attribute__((always_inline)) ant_foreign_call_t *Ant_ForeignCall_Enter(
  ant_t *js, ant_foreign_call_t *call, ant_foreign_kind_t kind
) {
  *call = (ant_foreign_call_t){
    .prev = js->foreign_calls, .fp = (uintptr_t)__builtin_frame_address(0), .kind = kind,
  };
  js->foreign_calls = call;
  return call->prev;
}

static inline __attribute__((always_inline)) void Ant_ForeignCall_Leave(ant_t *js, ant_foreign_call_t *prev) {
#ifdef ANT_DEBUG_BUILD
  Ant_Assert(js->foreign_calls && js->foreign_calls->prev == prev, "Foreign calls must leave in stack order");
#endif
  js->foreign_calls = prev;
}

static inline bool Ant_ForeignCall_Active(const ant_t *js, ant_foreign_kind_t kind) {
  for (const ant_foreign_call_t *call = js->foreign_calls; call; call = call->prev)
    if (call->kind == kind) return true;
  return false;
}

#ifdef ANT_DEBUG_BUILD
#define ANT_FOREIGN_REQUIRE(js, kind) \
  Ant_Assert(Ant_ForeignCall_Active((js), (kind)), "Missing foreign call scope: " #kind)
#else
#define ANT_FOREIGN_REQUIRE(js, kind) ((void)0)
#endif

#ifndef __cplusplus
#define ANT_FOREIGN_CALL_SCOPE(name, js, kind)            \
  ant_t *const name##_isolate = (js);                     \
  ant_foreign_call_t name;                                \
  ant_foreign_call_t *name##_prev =                       \
    Ant_ForeignCall_Enter(name##_isolate, &name, (kind)); \
  _Defer Ant_ForeignCall_Leave(name##_isolate, name##_prev)

#define ANT_FOREIGN_CALL(js, kind, expr) ({            \
  ANT_FOREIGN_CALL_SCOPE(foreign_call_, (js), (kind)); \
  (expr);                                              \
})
#endif

#endif
