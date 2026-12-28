#pragma once

#include "esm/loader.h"
#include "types.h"

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>

typedef enum {
  CORO_HOLD_ACTIVE    = 1u << 0,
  CORO_HOLD_GENERATOR = 1u << 2,
  CORO_HOLD_AWAIT     = 1u << 3,
} coroutine_hold_t;

typedef struct coroutine {
  ant_t *js;

  ant_value_t this_val;
  ant_value_t super_val;
  ant_value_t new_target;
  ant_value_t async_func;
  ant_value_t owner_gen;
  ant_value_t *args;

  ant_value_t awaited_promise;
  ant_value_t async_promise;
  ant_value_t async_context;
  ant_module_t *module_eval_ctx;

  struct coroutine *active_parent;
  struct coroutine *active_prev;
  struct sv_activation *act;

  int nargs;
  uint8_t hold_bits;

  bool is_generator: 1;
  bool await_registered: 1;
  bool yield_tick: 1;
  bool tail_await: 1;
  bool yield_raw: 1;

  uint64_t gc_epoch;
  uint64_t await_resume_job;
  uint32_t refcount;
  uint32_t remember_index;
} coroutine_t;

typedef enum {
  JS_AWAIT_PENDING = 0,
  JS_AWAIT_ERROR,
} js_await_state_t;

typedef struct {
  js_await_state_t state;
  ant_value_t value;
} js_await_result_t;

coroutine_t *coroutine_alloc(ant_t *js);
coroutine_t *coroutine_alloc_detached(ant_t *js);
struct sv_activation *coroutine_take_act(ant_t *js);

bool coroutine_cancel(coroutine_t *coro);
bool coroutine_pending(const coroutine_t *coro);

void coroutine_pool_destroy(ant_t *js);
void coroutine_release_storage(coroutine_t *coro);
void coroutine_clear_await_registration(coroutine_t *coro);
void coroutine_abandon_await(coroutine_t *coro);

void coroutine_hold(coroutine_t *coro, uint8_t hold);
void coroutine_unhold(coroutine_t *coro, uint8_t hold);

ant_value_t Ant_Coroutine_StartModule(ant_t *js, sv_func_t *func, coroutine_t **out);
ant_value_t Ant_Coroutine_ResumeModule(ant_t *js, coroutine_t *coro);

void Ant_Coroutine_ResumeAwaitJob(ant_t *js, coroutine_t *coro, ant_value_t value, bool is_error);
void Ant_Coroutine_DeferResume(ant_t *js, coroutine_t *coro, ant_value_t value, bool is_error);
void Ant_Coroutine_SettleAndResume(ant_t *js, coroutine_t *coro, ant_value_t value, bool is_error);

static inline void coroutine_retain(coroutine_t *coro) {
  if (coro) coro->refcount++;
}

static inline void coroutine_release(coroutine_t *coro) {
  if (!coro || coro->refcount == 0) return;
  if (--coro->refcount == 0) coroutine_release_storage(coro);
}
