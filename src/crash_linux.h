#pragma once

#if defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))

#include <link.h>
#include <stdbool.h>
#include <stdint.h>
#include <ucontext.h>
#include <unistd.h>

static uintptr_t g_text_start, g_text_end;

typedef struct {
  uintptr_t pc, fp, sp, link;
} crash_registers_t;

static crash_registers_t crash_registers(const ucontext_t *uc) {
#if defined(__x86_64__)
  const greg_t *regs = uc->uc_mcontext.gregs;
  return (crash_registers_t){
    .pc = (uintptr_t)regs[REG_RIP], .fp = (uintptr_t)regs[REG_RBP], .sp = (uintptr_t)regs[REG_RSP],
  };
#else
  return (crash_registers_t){
    .pc = uc->uc_mcontext.pc, .fp = uc->uc_mcontext.regs[29],
    .sp = uc->uc_mcontext.sp, .link = uc->uc_mcontext.regs[30],
  };
#endif
}

static int crash_record_text(struct dl_phdr_info *info, size_t size, void *data) {
  uintptr_t self = (uintptr_t)crash_record_text;
  for (int i = 0; i < info->dlpi_phnum; i++) {
    const ElfW(Phdr) *segment = &info->dlpi_phdr[i];
    uintptr_t start = info->dlpi_addr + segment->p_vaddr;
    if (segment->p_type != PT_LOAD || self < start || self >= start + segment->p_memsz) continue;

    g_text_start = start;
    g_text_end = start + segment->p_memsz;
    return 1;
  }
  return 0;
}

static bool crash_in_ant(uintptr_t pc) {
  return pc >= g_text_start && pc < g_text_end;
}

static bool crash_read_words(const int probe[2], uintptr_t at, uintptr_t *words, size_t size) {
  return
    write(probe[1], (const void *)at, size) == (ssize_t)size &&
    read(probe[0], words, size) == (ssize_t)size;
}

static bool crash_read_frame(const int probe[2], uintptr_t fp, uintptr_t below, uintptr_t record[2]) {
  return fp >= below && !(fp & 7) && crash_read_words(probe, fp, record, 2 * sizeof(uintptr_t)) && record[1];
}

#if defined(__x86_64__)
static uintptr_t crash_find_ant_frame(const int probe[2], uintptr_t sp, uintptr_t record[2]) {
  static constexpr size_t SCAN_WORDS = 1024;
  for (size_t i = 0; i < SCAN_WORDS; i++) {
    uintptr_t at = sp + i * sizeof(uintptr_t), fp;
    if (at < sp || !crash_read_words(probe, at, &fp, sizeof(fp))) break;
    if (fp > at && crash_read_frame(probe, fp, at, record) && crash_in_ant(record[1])) return fp;
  }
  return 0;
}
#endif

static int crash_walk_frames(const ucontext_t *uc, uintptr_t *frames, int cap) {
  if (cap <= 0) return 0;
  int probe[2], n = 0;
  crash_registers_t regs = crash_registers(uc);

  frames[n++] = regs.pc;
  if (n == cap || pipe(probe) != 0) return n;

#if defined(__x86_64__)
  bool seek_ant = !crash_in_ant(regs.pc);
#else
  if (!crash_in_ant(regs.pc) && crash_in_ant(regs.link)) frames[n++] = regs.link;
#endif

  uintptr_t record[2];
  for (uintptr_t fp = regs.fp, below = regs.sp; n < cap; fp = record[0]) {
    if (!crash_read_frame(probe, fp, below, record)) {
#if defined(__x86_64__)
      if (!seek_ant || (!fp && n > 1)) break;
      fp = crash_find_ant_frame(probe, below, record);
      if (!fp) break;
#else
      break;
#endif
    }
    below = fp + sizeof(record);
#if defined(__x86_64__)
    if (crash_in_ant(record[1])) seek_ant = false;
#else
    if (fp == regs.fp && n == 2 && record[1] == regs.link) continue;
#endif
    frames[n++] = record[1];
  }

  close(probe[0]);
  close(probe[1]);
  return n;
}

#endif
