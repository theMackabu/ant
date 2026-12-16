#pragma once

#include "silver/engine.h"

static constexpr int SV_JIT_MAX_CODE_BYTES = 64 * 1024;
static constexpr int SV_OPT_MAX_CODE_BYTES = 512 * 1024;

static constexpr uint32_t SV_JIT_THRESHOLD = 100;
static constexpr uint32_t SV_JIT_RECOMPILE_DELAY = 50;
static constexpr uint32_t SV_JIT_WARM_CALLS = SV_JIT_THRESHOLD / 2;
static constexpr uint32_t SV_JIT_CALL_THRESHOLD_SCALE_BYTES = 256;
static constexpr uint32_t SV_JIT_CALL_THRESHOLD_MAX = 1200;
static constexpr uint32_t SV_JIT_RECOMPILE_DELAY_MAX = 1000;

static constexpr uint32_t SV_JIT_OSR_THRESHOLD = 500;
static constexpr uint32_t SV_JIT_OSR_THRESHOLD_SCALE_BYTES = 512;

static constexpr int32_t JIT_GFP_MAX_CODE_LEN = 512;
static constexpr int32_t JIT_NEW_DIRECT_MAX_CODE_LEN = 1024;

static constexpr uint8_t JIT_POLY_RECOMPILES = 2;
static constexpr uint16_t JIT_POLY_RECOMPILE_SLOW_HITS = 256;

static constexpr int64_t SV_JIT_RESUME_STALE = (int64_t)1 << 32;
static constexpr int64_t SV_JIT_RESUME_AWAIT = (int64_t)1 << 33;
static constexpr int64_t SV_JIT_RESUME_DIRECT = (int64_t)1 << 34;
static constexpr uint8_t SV_JIT_ASYNC_DIRECT_AWAIT_LIMIT = 32;

typedef enum {
  SV_JIT_TIER_AUTO, // hot context if the function looped, cheap otherwise
  SV_JIT_TIER_COLD, // cheap context; marks jit_code_cold for later re-tier
  SV_JIT_TIER_HOT,  // hot context regardless of history
} sv_jit_tier_t;

void sv_jit_init(ant_t *js);
void sv_jit_destroy(ant_t *js);
void sv_jit_drop_all_code(ant_t *js);
void sv_jit_drop_func_code(sv_func_t *func);
void sv_jit_drop_closure_pinned(sv_func_t *func);
void sv_jit_drop_unsettled_receiver_code(ant_t *js);

void opt_tier_func_free(ant_t *js, sv_func_t *func);
void opt_tier_func_trace(ant_t *js, sv_func_t *func);
void opt_tier_gc_doom(ant_t *js);
void opt_tier_gc_weak(ant_t *js);

void sv_jit_gc_mark_roots(ant_t *js);
void sv_jit_forget_dying(ant_t *js, uint64_t epoch);
void sv_jit_release_modules(ant_t *js, sv_func_t *func);

sv_jit_func_t sv_jit_tier_up(
  ant_t *js, sv_func_t *func, 
  sv_closure_t *closure
);

sv_jit_func_t sv_jit_compile(
  ant_t *js, sv_func_t *func, 
  sv_closure_t *hint_closure
);

sv_jit_func_t sv_jit_compile_tier(
  ant_t *js, sv_func_t *func,
  sv_closure_t *hint_closure, sv_jit_tier_t tier
);

ant_value_t sv_jit_try_osr(
  sv_vm_t *vm, ant_t *js,
  sv_frame_t *frame, sv_func_t *func,
  int bc_offset
);

ant_value_t sv_jit_await_resume(
  sv_vm_t *vm, ant_t *js, sv_frame_t *frame,
  sv_func_t *func, int resume_off
);

ant_value_t sv_jit_try_catch_entry(
  sv_vm_t *vm, ant_t *js, sv_frame_t *frame,
  sv_func_t *func, int catch_off
);

static inline void sv_func_note_multi_closure(sv_func_t *func) {
  if (func->multi_closure) return;
  func->multi_closure = true;
  if (func->jit_tdz_specialized) sv_jit_drop_func_code(func);
  if (func->opt_closure_pinned) sv_jit_drop_closure_pinned(func);
}

static inline void sv_func_note_bound_closure(sv_func_t *func) {
  if (func->has_bound_closure) return;
  func->has_bound_closure = true;
  if (func->jit_self_guarded) sv_jit_drop_func_code(func);
}

static inline bool sv_jit_promote_pending(const sv_func_t *func) {
  return func->jit_code_cold && func->jit_code == NULL;
}

static inline void sv_jit_prime_osr(sv_func_t *func) {
  func->back_edge_count = func->jit_osr_threshold > 0 ? func->jit_osr_threshold - 1 : 0;
}

static inline uint32_t sv_jit_osr_threshold_for(int code_len) {
  if (code_len <= 0) return SV_JIT_OSR_THRESHOLD;
  
  uint64_t t =
    (uint64_t)SV_JIT_OSR_THRESHOLD * (uint64_t)code_len / 
    (uint64_t)SV_JIT_OSR_THRESHOLD_SCALE_BYTES;
  
  if (t < SV_JIT_OSR_THRESHOLD) t = SV_JIT_OSR_THRESHOLD;
  if (t > UINT32_MAX / 2) t = UINT32_MAX / 2;
  
  return (uint32_t)t;
}

static inline uint16_t sv_jit_call_threshold_for(int code_len) {
  if (code_len <= (int)SV_JIT_CALL_THRESHOLD_SCALE_BYTES) return (uint16_t)SV_JIT_THRESHOLD;

  uint64_t t =
    (uint64_t)SV_JIT_THRESHOLD * (uint64_t)code_len /
    (uint64_t)SV_JIT_CALL_THRESHOLD_SCALE_BYTES;

  if (t < SV_JIT_THRESHOLD) t = SV_JIT_THRESHOLD;
  if (t > SV_JIT_CALL_THRESHOLD_MAX) t = SV_JIT_CALL_THRESHOLD_MAX;

  return (uint16_t)t;
}

static inline void sv_jit_schedule_recompile(sv_func_t *func, uint32_t tier) {
  if (!func) return;
  uint32_t base = sv_jit_call_threshold_for(func->code_len);
  uint32_t delay = tier == 0 ? base : base / 2;
  if (tier > 1) {
    uint32_t shift = tier - 1;
    if (shift > 3) shift = 3;
    delay <<= shift;
  }
  if (delay < SV_JIT_RECOMPILE_DELAY) delay = SV_JIT_RECOMPILE_DELAY;
  if (delay > SV_JIT_RECOMPILE_DELAY_MAX) delay = SV_JIT_RECOMPILE_DELAY_MAX;
  uint32_t target = SV_JIT_WARM_CALLS + delay;
  if (target > UINT16_MAX) target = UINT16_MAX;
  func->call_count = SV_JIT_WARM_CALLS;
  func->jit_call_threshold = (uint16_t)target;

  uint32_t base_osr = sv_jit_osr_threshold_for(func->code_len);
  uint32_t osr_shift = tier > 2 ? 2 : tier;
  uint64_t osr_next = (uint64_t)base_osr << osr_shift;
  if (osr_next > UINT32_MAX / 2) osr_next = UINT32_MAX / 2;
  func->jit_osr_threshold = (uint32_t)osr_next;
}
