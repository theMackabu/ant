#pragma once

#if defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <ucontext.h>

typedef struct {
  uintptr_t pc, fp, sp, link;
} crash_registers_t;

typedef struct {
  uintptr_t direct;
  bool indirect;
} crash_call_t;

#if defined(__x86_64__)

static constexpr bool CRASH_RETURNS_ON_STACK = true;
static constexpr size_t CRASH_CALL_BYTES = 6;
static constexpr size_t CRASH_ENTRY_BYTES = 8;

static crash_registers_t crash_registers(const ucontext_t *uc) {
  const greg_t *regs = uc->uc_mcontext.gregs;
  return (crash_registers_t){
    .pc = (uintptr_t)regs[REG_RIP],
    .fp = (uintptr_t)regs[REG_RBP],
    .sp = (uintptr_t)regs[REG_RSP],
  };
}

enum { CALL_REGISTER, CALL_POINTER, CALL_FIELD, CALL_FAR_FIELD, CALL_GOT };

static const struct {
  uint8_t size, mask, operand;
} crash_indirect_calls[] = {
  [CALL_REGISTER]  = { 2, 0xf8, 0xd0 },
  [CALL_POINTER]   = { 2, 0xf8, 0x10 },
  [CALL_FIELD]     = { 3, 0xf8, 0x50 },
  [CALL_FAR_FIELD] = { 6, 0xf8, 0x90 },
  [CALL_GOT]       = { 6, 0xff, 0x15 },
};

static crash_call_t crash_decode_call(const uint8_t code[CRASH_CALL_BYTES], uintptr_t ret) {
  static constexpr uint8_t CALL = 0xe8, CALL_INDIRECT = 0xff;
  crash_call_t call = {0};
  int32_t offset;

  memcpy(&offset, code + CRASH_CALL_BYTES - sizeof(offset), sizeof(offset));
  if (code[1] == CALL) call.direct = ret + (intptr_t)offset;

  for (size_t i = 0; i < sizeof(crash_indirect_calls) / sizeof(*crash_indirect_calls); i++) {
    const auto form = crash_indirect_calls[i];
    const uint8_t *insn = code + CRASH_CALL_BYTES - form.size;
    if (insn[0] == CALL_INDIRECT && (insn[1] & form.mask) == form.operand) call.indirect = true;
  }
  return call;
}

static bool crash_saves_frame(const uint8_t code[CRASH_ENTRY_BYTES]) {
  static const uint8_t ENDBR64[] = { 0xf3, 0x0f, 0x1e, 0xfa };
  static const uint8_t PUSH_RBP_MOV_RSP_RBP[] = { 0x55, 0x48, 0x89, 0xe5 };
  if (!memcmp(code, ENDBR64, sizeof(ENDBR64))) code += sizeof(ENDBR64);
  return !memcmp(code, PUSH_RBP_MOV_RSP_RBP, sizeof(PUSH_RBP_MOV_RSP_RBP));
}

#else

static constexpr bool CRASH_RETURNS_ON_STACK = false;
static constexpr size_t CRASH_CALL_BYTES = 4;
static constexpr size_t CRASH_ENTRY_BYTES = 4;

static crash_registers_t crash_registers(const ucontext_t *uc) {
  return (crash_registers_t){
    .pc = uc->uc_mcontext.pc,
    .fp = uc->uc_mcontext.regs[29],
    .sp = uc->uc_mcontext.sp,
    .link = uc->uc_mcontext.regs[30],
  };
}

static crash_call_t crash_decode_call(const uint8_t code[CRASH_CALL_BYTES], uintptr_t ret) {
  static constexpr uint32_t BL = 0x94000000, BL_MASK = 0xfc000000;
  static constexpr uint32_t BLR = 0xd63f0000, BLR_MASK = 0xfffffc1f;
  uint32_t insn;
  memcpy(&insn, code, sizeof(insn));

  if ((insn & BL_MASK) != BL) return (crash_call_t){ .indirect = (insn & BLR_MASK) == BLR };
  intptr_t offset = (int32_t)(insn << 6) >> 4;
  return (crash_call_t){ .direct = ret - CRASH_CALL_BYTES + offset };
}

static bool crash_saves_frame(const uint8_t code[CRASH_ENTRY_BYTES]) {
  static constexpr uint32_t STP_FP_LR = 0xa9807bfd, STP_FP_LR_MASK = 0xffc07fff;
  uint32_t insn;
  memcpy(&insn, code, sizeof(insn));
  return (insn & STP_FP_LR_MASK) == STP_FP_LR;
}

#endif

#endif
