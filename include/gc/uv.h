#pragma once

#include <stdint.h>
#include "foreign_call.h"

/*
 * ant's callbacks run under libuv's frames, and the conservative stack scan
 * would see whatever stale data libuv leaves there. libuv never holds a JS
 * value, so those frames can be skipped.
 *
 * The vendored libuv-poll-buffers.patch moves the big poll buffers off the
 * stack and into the loop, which leaves uv_run()'s frames small:
 *
 *   kqueue.c    uv__io_poll()   struct kevent events[1024]
 *   linux.c     uv__io_poll()   struct epoll_event events[1024], prep[256]
 *   win/core.c  uv__poll()      OVERLAPPED_ENTRY overlappeds[128]
 *
 * What's left is skipped per callback. ant_uv_run() records its stack pointer
 * in the isolate before entering uv_run(). GC_UV_CALLBACK gets the isolate
 * from the loop and pushes a segment from the caller's SP up to that
 * mark, which is exactly libuv's frames. The collector skips each segment
 * like an interpreter segment. ant_uv_run() is noinline and spills its
 * callee-saved registers above the mark, so its caller's live values stay
 * scanned even when libuv saves those registers below it.
 *
 * Segments nest: a blocking await inside a callback runs uv_run() again, and
 * the inner ant_uv_run() and callbacks push on top. A callback without the
 * mark, or one that runs outside ant_uv_run(), gets no segment and its libuv
 * frames are scanned as before, which is always safe.
 */

typedef struct gc_uv_seg {
  struct gc_uv_seg *prev;
  uintptr_t lo, hi;
  ant_t *js;
} gc_uv_seg_t;

#if defined(__has_builtin) && __has_builtin(__builtin_stack_address)
#define GC_UV_RUN_SP() ((uintptr_t)__builtin_stack_address())
#else
#define GC_UV_RUN_SP() gc_native_sp()
#endif

#define GC_UV_RUN_SCOPE(js)                                 \
  ANT_FOREIGN_CALL_SCOPE(uv_call_, js, ANT_FOREIGN_NATIVE); \
  uintptr_t uv_prev_sp_ = (js)->uv_run_sp;                  \
  (js)->uv_run_sp = GC_UV_RUN_SP();                         \
  _Defer (js)->uv_run_sp = uv_prev_sp_

#if defined(__clang__) || defined(__x86_64__)
#define GC_CALLER_SP() ((uintptr_t)__builtin_frame_address(0) + 16)
#else
#define GC_CALLER_SP() ((uintptr_t)__builtin_dwarf_cfa())
#endif

#ifdef __APPLE__
#define GC_UV_HELPER static __attribute__((noinline, unused))
#else
#define GC_UV_HELPER static inline
#endif

GC_UV_HELPER void gc_uv_seg_enter(gc_uv_seg_t *seg, ant_t *js, uintptr_t caller_sp) {
  seg->js = js;
  if (!js) return;
  uintptr_t hi = js->uv_run_sp;
  seg->prev = js->uv_segs;
  seg->lo = caller_sp;
  seg->hi = hi > caller_sp ? hi : caller_sp;
  js->uv_segs = seg;
}

GC_UV_HELPER void gc_uv_seg_leave(gc_uv_seg_t *seg) {
  if (seg->js) seg->js->uv_segs = seg->prev;
}

#undef GC_UV_HELPER

#define GC_UV_CALLBACK(handle)                                      \
  gc_uv_seg_t gc_uv_seg_ __attribute__((cleanup(gc_uv_seg_leave))); \
  gc_uv_seg_enter(&gc_uv_seg_, (handle)->loop->data, GC_CALLER_SP())
