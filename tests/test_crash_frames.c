#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <assert.h>
#include "../src/crash_linux.h"

__attribute__((naked, noinline)) static uintptr_t frameless_leaf(void) {
#if defined(__x86_64__)
  __asm__("movq (%rsp), %rax\n\tretq");
#else
  __asm__("mov x0, x30\n\tret");
#endif
}

__attribute__((naked, noinline)) static void padded_code(void) {
#if defined(__x86_64__)
  __asm__(".rept 16\n\tnop\n\t.endr\n\tretq");
#else
  __asm__("nop\n\tnop\n\tnop\n\tnop\n\tret");
#endif
}

__attribute__((noinline)) static uintptr_t framed_function(void) {
  volatile uintptr_t ret = (uintptr_t)__builtin_return_address(0);
  return ret;
}

static ucontext_t crash_context(uintptr_t pc, uintptr_t sp, uintptr_t fp, uintptr_t link) {
  ucontext_t uc = {0};
#if defined(__x86_64__)
  uc.uc_mcontext.gregs[REG_RIP] = (greg_t)pc;
  uc.uc_mcontext.gregs[REG_RSP] = (greg_t)sp;
  uc.uc_mcontext.gregs[REG_RBP] = (greg_t)fp;
#else
  uc.uc_mcontext.pc = pc;
  uc.uc_mcontext.sp = sp;
  uc.uc_mcontext.regs[29] = fp;
  uc.uc_mcontext.regs[30] = link;
#endif
  return uc;
}

static void test_frameless_leaf(uintptr_t parent, uintptr_t callback) {
  uintptr_t caller = frameless_leaf(), leaf = (uintptr_t)frameless_leaf, frames[4];
  uintptr_t stack[4] = { callback, caller, 0, parent };
  uintptr_t pcs[] = { 1, leaf };

  for (int i = 0; i < 2; i++) {
    ucontext_t uc = crash_context(pcs[i], (uintptr_t)stack, (uintptr_t)&stack[2], caller);
    assert(crash_walk_frames(&uc, frames, 2) == 2 && frames[1] == caller);
    assert(crash_walk_frames(&uc, frames, 4) == 3);
    assert(frames[0] == pcs[i] && frames[1] == caller && frames[2] == parent);
  }
}

static void test_stale_return_address(uintptr_t parent) {
  uintptr_t stale = frameless_leaf(), framed = framed_function(), frames[4];
  uintptr_t stack[4] = { stale, framed, 0, parent };

  ucontext_t uc = crash_context(framed, (uintptr_t)stack, (uintptr_t)&stack[2], stale);
  assert(crash_walk_frames(&uc, frames, 4) == 2 && frames[1] == parent);

#if defined(__x86_64__)
  stack[0] = framed;
  uc = crash_context(1, (uintptr_t)stack, (uintptr_t)&stack[2], 0);
  assert(crash_walk_frames(&uc, frames, 4) == 2 && frames[1] == parent);
#endif
}

__attribute__((noinline)) static void test_tail_called_leaf(void) {
  uintptr_t parent = (uintptr_t)__builtin_return_address(0), caller = framed_function(), frames[4];
  uintptr_t stack[4] = { 0, caller, 0, parent };
  ucontext_t uc = crash_context(1, (uintptr_t)stack, (uintptr_t)&stack[2], caller);
  assert(crash_walk_frames(&uc, frames, 4) == 3);
  assert(frames[1] == caller && frames[2] == parent);
}

#if defined(__x86_64__)
static void test_foreign_frames(uintptr_t ret, uintptr_t callback) {
  uintptr_t stack[1024] = {0}, frames[4];
  ucontext_t uc = {0};
  uc.uc_mcontext.gregs[REG_RIP] = 1;
  uc.uc_mcontext.gregs[REG_RSP] = (uintptr_t)stack;
  uc.uc_mcontext.gregs[REG_RBP] = (uintptr_t)&stack[2];

  // Both foreign frames are intact. Keep the caller between the fault and Ant.
  stack[2] = (uintptr_t)&stack[4];
  stack[3] = 2;
  stack[5] = ret;
  assert(crash_walk_frames(&uc, frames, 4) == 3);
  assert(frames[0] == 1 && frames[1] == 2 && frames[2] == ret);
  assert(crash_walk_frames(&uc, frames, 2) == 2 && frames[1] == 2);

  // A callback saved in a local variable is not a return address.
  stack[0] = callback;
  stack[2] = 0;
  stack[3] = ret;
  assert(crash_walk_frames(&uc, frames, 4) == 2);
  assert(frames[0] == 1 && frames[1] == ret);

  // With no frame pointer, accept a saved frame but never the bare callback.
  uc.uc_mcontext.gregs[REG_RBP] = 0;
  assert(crash_walk_frames(&uc, frames, 4) == 1);
  stack[1] = (uintptr_t)&stack[4];
  assert(crash_walk_frames(&uc, frames, 4) == 2 && frames[1] == ret);

  // Resume above a broken link without replacing the valid foreign prefix.
  uc.uc_mcontext.gregs[REG_RBP] = (uintptr_t)&stack[2];
  stack[2] = 1;
  stack[3] = 2;
  stack[4] = (uintptr_t)&stack[6];
  stack[5] = 0;
  stack[7] = ret;
  assert(crash_walk_frames(&uc, frames, 4) == 3);
  assert(frames[0] == 1 && frames[1] == 2 && frames[2] == ret);
}
#endif

int main(void) {
  enum { CAP = 24, DEPTH = 128 };
  uintptr_t records[DEPTH][2], frames[CAP] = {0};
  uintptr_t pc = (uintptr_t)main;
  uintptr_t ret = (uintptr_t)crash_record_text;
  dl_iterate_phdr(crash_record_text, NULL);
  assert(crash_in_ant(pc));
  uintptr_t (*volatile indirect)(void) = frameless_leaf;
  uintptr_t parent = indirect(), callback = (uintptr_t)padded_code + 16;
  test_frameless_leaf(parent, callback);
  test_stale_return_address(parent);
  test_tail_called_leaf();

  for (int i = 0; i < DEPTH; i++) {
    records[i][0] = i + 1 < DEPTH ? (uintptr_t)records[i + 1] : 0;
    records[i][1] = ret;
  }

  ucontext_t uc = {0};
#if defined(__x86_64__)
  test_foreign_frames((uintptr_t)padded_code + 12, callback);
  uc.uc_mcontext.gregs[REG_RIP] = pc;
  uc.uc_mcontext.gregs[REG_RBP] = uc.uc_mcontext.gregs[REG_RSP] = (uintptr_t)records;
#else
  uc.uc_mcontext.pc = pc;
  uc.uc_mcontext.regs[29] = uc.uc_mcontext.sp = (uintptr_t)records;
#endif

  assert(crash_walk_frames(&uc, frames, 0) == 0 && frames[0] == 0);
  assert(crash_walk_frames(&uc, frames, 1) == 1 && frames[0] == pc && frames[1] == 0);
  assert(crash_walk_frames(&uc, frames, CAP) == CAP && frames[0] == pc);
  for (int i = 1; i < CAP; i++) assert(frames[i] == ret);

  records[2][0] = (uintptr_t)records[2];
  assert(crash_walk_frames(&uc, frames, CAP) == 4);
#if defined(__aarch64__)
  uc.uc_mcontext.pc = 1;
  uc.uc_mcontext.regs[30] = ret;
  assert(crash_walk_frames(&uc, frames, CAP) == 4);
  assert(frames[0] == 1 && frames[1] == ret && frames[2] == ret && frames[3] == ret);
  uc.uc_mcontext.regs[30] = pc;
  assert(crash_walk_frames(&uc, frames, CAP) == 5);
  assert(frames[1] == pc && frames[2] == ret);
#endif
  return 0;
}
