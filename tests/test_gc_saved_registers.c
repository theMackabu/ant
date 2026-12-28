#include "gc/objects.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#if (defined(__aarch64__) || defined(__x86_64__)) && !defined(_WIN32)
static constexpr uint64_t MASK = 0x5a5a5a5a5a5a5a5aull;
static volatile uint64_t g_masked_marker = 0x7117c0dedeadbea7ull ^ MASK;

static size_t g_missed, g_kept, g_foreign;

__attribute__((noinline)) static void inspect(uintptr_t low, uintptr_t fp) {
  uintptr_t window = fp - GC_VM_SEG_SAVED_REGS_BYTES;
  for (uintptr_t at = low; at < fp; at += sizeof(uint64_t)) {
    bool marker = (*(volatile uint64_t *)at ^ MASK) == g_masked_marker;
    if (at < window) g_missed += marker;
    else if (marker) g_kept++;
    else g_foreign++;
  }
}

__attribute__((noinline)) static void callee(void) {
  __builtin_unwind_init();
  volatile uint64_t locals[32];
  for (size_t i = 0; i < 32; i++) locals[i] = i;
  inspect((uintptr_t)locals, (uintptr_t)__builtin_frame_address(0));
}

__attribute__((noinline)) static void caller(void) {
#if defined(__aarch64__)
  register uint64_t masked __asm__("x0") = g_masked_marker;
  register uint64_t mask __asm__("x1") = MASK;
  register void (*target)(void) __asm__("x2") = callee;
  __asm__ volatile(
    "eor x19, %0, %1\n mov x20, x19\n mov x21, x19\n mov x22, x19\n mov x23, x19\n"
    "mov x24, x19\n mov x25, x19\n mov x26, x19\n mov x27, x19\n mov x28, x19\n"
    "fmov d8, x19\n fmov d9, x19\n fmov d10, x19\n fmov d11, x19\n"
    "fmov d12, x19\n fmov d13, x19\n fmov d14, x19\n fmov d15, x19\n"
    "blr %2\n"
    : "+r"(masked), "+r"(mask), "+r"(target) :
    : "x19", "x20", "x21", "x22", "x23", "x24", "x25", "x26", "x27", "x28",
      "d8", "d9", "d10", "d11", "d12", "d13", "d14", "d15",
      "x3", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14",
      "x15", "x16", "x17", "x30", "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "v16", "v17", "v18",
      "v19", "v20", "v21", "v22", "v23", "v24", "v25", "v26", "v27", "v28", "v29", "v30", "v31", "cc", "memory"
  );
#else
  register uint64_t masked __asm__("rcx") = g_masked_marker;
  register uint64_t mask __asm__("rdx") = MASK;
  register void (*target)(void) __asm__("rax") = callee;
  __asm__ volatile(
    "xorq %2, %1\n movq %1, %%rbx\n movq %1, %%r12\n movq %1, %%r13\n movq %1, %%r14\n movq %1, %%r15\n"
    "movq %%rsp, %%rdi\n andq $-16, %%rsp\n subq $16, %%rsp\n movq %%rdi, (%%rsp)\n"
    "call *%0\n movq (%%rsp), %%rsp\n"
    : "+r"(target), "+r"(masked), "+r"(mask) :
    : "rbx", "r12", "r13", "r14", "r15", "rsi", "rdi", "r8", "r9", "r10", "r11",
      "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7", "cc", "memory"
  );
#endif
}

int main(void) {
  caller();
  printf("window %u bytes: %zu saved registers, %zu other words, %zu registers outside\n",
    GC_VM_SEG_SAVED_REGS_BYTES, g_kept, g_foreign, g_missed);
  assert(g_missed == 0);
  assert(g_foreign == 0);
  assert(g_kept == GC_VM_SEG_SAVED_REGS_BYTES / sizeof(uint64_t));
  return 0;
}
#else
int main(void) { puts("SKIP interpreter segments are not used on this target"); return 0; }
#endif
