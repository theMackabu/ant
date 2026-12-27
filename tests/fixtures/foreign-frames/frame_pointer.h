#pragma once

#include <stdint.h>

#if defined(__APPLE__)
#define FRAME_POINTER_SYMBOL "_call_with_frame_pointer"
#else
#define FRAME_POINTER_SYMBOL "call_with_frame_pointer"
#endif

void call_with_frame_pointer(void (*fn)(void *), void *arg, uintptr_t frame_pointer);

#if defined(__x86_64__)
__asm__(
  ".text\n.globl " FRAME_POINTER_SYMBOL "\n" FRAME_POINTER_SYMBOL ":\n"
  "  push %rbp\n"
  "  mov %rdx, %rbp\n"
  "  mov %rdi, %rax\n"
  "  mov %rsi, %rdi\n"
  "  call *%rax\n"
  "  pop %rbp\n"
  "  ret\n"
);
#elif defined(__aarch64__)
__asm__(
  ".text\n.p2align 2\n.globl " FRAME_POINTER_SYMBOL "\n" FRAME_POINTER_SYMBOL ":\n"
  "  stp x29, x30, [sp, #-16]!\n"
  "  mov x29, x2\n"
  "  mov x9, x0\n"
  "  mov x0, x1\n"
  "  blr x9\n"
  "  ldp x29, x30, [sp], #16\n"
  "  ret\n"
);
#else
void call_with_frame_pointer(void (*fn)(void *), void *arg, uintptr_t frame_pointer) { fn(arg); }
#endif

#undef FRAME_POINTER_SYMBOL
