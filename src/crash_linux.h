#pragma once

#if defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))

#include <link.h>
#include <stdbool.h>
#include <stdint.h>
#include <ucontext.h>
#include <unistd.h>

#include "crash_code.h"

static constexpr size_t CRASH_SCAN_BYTES = 1024 * sizeof(uintptr_t);
static constexpr uintptr_t CRASH_LEAF_SPAN = 2048;

typedef struct {
  uintptr_t caller_fp, ret;
} crash_record_t;

typedef struct {
  int probe[2];
  crash_registers_t regs;
  uintptr_t *frames;
  int count, cap;
} crash_walk_t;

static uintptr_t g_text_start, g_text_end;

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

static void crash_push(crash_walk_t *w, uintptr_t pc) {
  if (w->count < w->cap) w->frames[w->count++] = pc;
}

static bool crash_read(const crash_walk_t *w, uintptr_t at, void *out, size_t size) {
  return
    write(w->probe[1], (const void *)at, size) == (ssize_t)size &&
    read(w->probe[0], out, size) == (ssize_t)size;
}

static bool crash_read_record(const crash_walk_t *w, uintptr_t fp, uintptr_t below, crash_record_t *record) {
  return fp >= below && !(fp & 7) && crash_read(w, fp, record, sizeof(*record)) && record->ret;
}

static crash_call_t crash_call_before(const crash_walk_t *w, uintptr_t ret) {
  uint8_t code[CRASH_CALL_BYTES];
  if (!crash_in_ant(ret) || !crash_read(w, ret - sizeof(code), code, sizeof(code))) return (crash_call_t){0};

  crash_call_t call = crash_decode_call(code, ret);
  if (!crash_in_ant(call.direct)) call.direct = 0;
  return call;
}

static bool crash_called_frameless(const crash_walk_t *w, uintptr_t ret, uintptr_t pc) {
  crash_call_t call = crash_call_before(w, ret);
  bool foreign = !crash_in_ant(pc);
  if (!call.direct) return call.indirect && foreign;

  uint8_t entry[CRASH_ENTRY_BYTES];
  if (!crash_read(w, call.direct, entry, sizeof(entry)) || crash_saves_frame(entry)) return false;
  if (foreign) return true;

  bool encloses_pc = pc >= call.direct && pc - call.direct < CRASH_LEAF_SPAN;
  return encloses_pc && (ret < call.direct || ret > pc);
}

static uintptr_t crash_return_into(const crash_walk_t *w, uintptr_t function, uintptr_t end) {
  uintptr_t nearest = 0;
  for (uintptr_t at = w->regs.sp, ret; at < end && crash_read(w, at, &ret, sizeof(ret)); at += sizeof(ret)) {
    if (ret <= function || (nearest && ret >= nearest)) continue;
    crash_call_t call = crash_call_before(w, ret);
    if (call.direct || call.indirect) nearest = ret;
  }
  return nearest;
}

static void crash_walk_frameless(crash_walk_t *w) {
  uintptr_t pc = w->regs.pc, link = w->regs.link;
  bool foreign = !crash_in_ant(pc);

  if (!CRASH_RETURNS_ON_STACK) {
    if (foreign ? crash_in_ant(link) : crash_called_frameless(w, link, pc)) crash_push(w, link);
    return;
  }

  uintptr_t end = w->regs.sp + CRASH_SCAN_BYTES;
  if (w->regs.fp >= w->regs.sp && w->regs.fp < end) end = w->regs.fp;

  crash_record_t record = {0};
  crash_read_record(w, w->regs.fp, w->regs.sp, &record);
  uintptr_t function = crash_call_before(w, record.ret).direct;

  if (foreign && function) {
    uintptr_t ret = crash_return_into(w, function, end);
    if (ret) crash_push(w, ret);
    return;
  }

  for (uintptr_t at = w->regs.sp, ret; at < end && crash_read(w, at, &ret, sizeof(ret)); at += sizeof(ret))
    if (crash_called_frameless(w, ret, pc)) crash_push(w, pc = ret);
}

static uintptr_t crash_seek_record(const crash_walk_t *w, uintptr_t from, crash_record_t *record) {
  uintptr_t end = from + CRASH_SCAN_BYTES;
  for (uintptr_t at = from, fp; at < end && crash_read(w, at, &fp, sizeof(fp)); at += sizeof(fp))
    if (fp > at && crash_read_record(w, fp, at, record) && crash_in_ant(record->ret)) return fp;
  return 0;
}

static void crash_walk_records(crash_walk_t *w) {
  uintptr_t fp = w->regs.fp, below = w->regs.sp;
  uintptr_t last = w->count > 1 ? w->frames[w->count - 1] : 0;
  bool seek = last || !crash_in_ant(w->regs.pc);

  while (w->count < w->cap) {
    crash_record_t record;
    if (!crash_read_record(w, fp, below, &record)) {
      if (!seek || !(fp = crash_seek_record(w, below, &record))) return;
    }

    if (record.ret != last) crash_push(w, record.ret);
    seek = seek && record.caller_fp && !crash_in_ant(record.ret);
    last = 0;
    below = fp + sizeof(record);
    fp = record.caller_fp;
  }
}

static int crash_walk_frames(const ucontext_t *uc, uintptr_t *frames, int cap) {
  crash_walk_t w = { .regs = crash_registers(uc), .frames = frames, .cap = cap };
  crash_push(&w, w.regs.pc);
  if (w.count >= w.cap || pipe(w.probe) != 0) return w.count;

  crash_walk_frameless(&w);
  crash_walk_records(&w);

  close(w.probe[0]);
  close(w.probe[1]);
  return w.count;
}

#endif
