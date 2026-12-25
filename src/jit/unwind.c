#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "gc/objects.h"
#include "jit_internal.h"
#include "silver/engine.h"
#include "silver/code_unit.h"
#include "silver/feedback.h"

#include <pthread.h>
#include <unwind.h>
#include <uv.h>

#if defined(_WIN32) || !(defined(__x86_64__) || defined(__aarch64__))
#define JIT_UNWIND_SUPPORTED 0
#else
#define JIT_UNWIND_SUPPORTED 1
#endif

#if JIT_UNWIND_SUPPORTED && !defined(__APPLE__)
#define JIT_UNWIND_REGISTER 1
extern void __register_frame(const void *);
extern void __deregister_frame(const void *);
extern void __unw_add_dynamic_fde(uintptr_t) __attribute__((weak));
extern void __unw_remove_dynamic_fde(uintptr_t) __attribute__((weak));
#else
#define JIT_UNWIND_REGISTER 0
#endif

typedef struct {
  uint32_t ret_off;
  int32_t bc_off;
  uint32_t inline_at;
  uint32_t inline_depth;
} jit_call_site_t;

static constexpr uint32_t JIT_SITE_CHECKPOINT = 32;

typedef struct {
  jit_call_site_t site;
  uint32_t next;
} jit_site_checkpoint_t;


typedef struct jit_code_range {
  uintptr_t start, end;
  sv_func_t *func;
  uint8_t *sites;
  const uint32_t *resume_ret;
  uint32_t n_sites;
  uint32_t n_resume;
  uintptr_t catch_ret;
  uint8_t catch_known;
#if JIT_UNWIND_REGISTER
  uint32_t fp_cfa_off;
  uint8_t *eh_frame;
#endif
} jit_code_range_t;

struct jit_code_registry {
  jit_code_range_t *ranges;
  size_t len, cap;
  uintptr_t lo, hi;
#if JIT_UNWIND_REGISTER
  bool registering;
#endif
};

_Thread_local jit_code_info_ctx_t jit_code_info_ctx;

static bool jit_inline_stack_eq(const jit_inline_stack_t *a, const jit_inline_stack_t *b) {
  return a->depth == b->depth && !memcmp(a->frames, b->frames, (size_t)a->depth * sizeof(a->frames[0]));
}

static uint32_t jit_call_site_tag(jit_call_tagging_t *t) {
  jit_call_site_info_t info = { .bc_off = *t->bc_off, .resume = t->resume, .inl = t->inl };
  if (info.inl.depth > SV_JIT_INLINE_FRAMES_MAX) info.inl.depth = SV_JIT_INLINE_FRAMES_MAX;

  if (t->n_sites) {
    jit_call_site_info_t *last = &t->sites[t->n_sites - 1];
    if (last->bc_off == info.bc_off && last->resume == info.resume && jit_inline_stack_eq(&last->inl, &info.inl)) return t->n_sites;
  }

  if (t->n_sites == t->cap_sites) {
    uint32_t cap = t->cap_sites ? t->cap_sites * 2 : 64;
    jit_call_site_info_t *grown = realloc(t->sites, cap * sizeof(*grown));
    if (!grown) return 0;
    t->sites = grown;
    t->cap_sites = cap;
  }

  t->sites[t->n_sites++] = info;
  return t->n_sites;
}

MIR_insn_t jit_tag_new_call(MIR_context_t ctx, MIR_insn_t insn) {
  jit_call_tagging_t *t = jit_call_tagging;
  if (insn && t && t->ctx == ctx) insn->ops[0].tag = jit_call_site_tag(t);
  return insn;
}

static void jit_put_uleb(uint8_t **p, uint64_t v) {
  do {
    uint8_t byte = v & 0x7f;
    v >>= 7;
    *(*p)++ = v ? byte | 0x80 : byte;
  } while (v);
}

static size_t jit_uleb_size(uint32_t v) {
  size_t n = 1;
  while (v >>= 7) n++;
  return n;
}

static uint32_t jit_get_uleb(const uint8_t **p) {
  uint32_t v = 0;
  for (int shift = 0;; shift += 7) {
    uint8_t byte = *(*p)++;
    v |= (uint32_t)(byte & 0x7f) << shift;
    if (!(byte & 0x80)) return v;
  }
}

static uint32_t jit_zigzag(int32_t v) {
  return ((uint32_t)v << 1) ^ (uint32_t)(v >> 31);
}

static int32_t jit_unzigzag(uint32_t v) {
  return (int32_t)((v >> 1) ^ -(v & 1));
}

#if JIT_UNWIND_REGISTER

enum {
  DW_CFA_nop = 0x00,
  DW_CFA_def_cfa = 0x0c,
  DW_CFA_offset = 0x80,
};

#if defined(__x86_64__)
enum { DW_REG_FP = 6, DW_REG_SP = 7, DW_REG_RA = 16, DW_CODE_ALIGN = 1 };
#else
enum { DW_REG_FP = 29, DW_REG_SP = 31, DW_REG_RA = 30, DW_CODE_ALIGN = 4 };
#endif

typedef struct {
  uint8_t buf[96];
  size_t n;
} cfi_buf_t;

static void cfi_u8(cfi_buf_t *b, uint8_t v) { b->buf[b->n++] = v; }

static void cfi_u32(cfi_buf_t *b, uint32_t v) {
  memcpy(b->buf + b->n, &v, 4);
  b->n += 4;
}

static void cfi_u64(cfi_buf_t *b, uint64_t v) {
  memcpy(b->buf + b->n, &v, 8);
  b->n += 8;
}

static void cfi_uleb(cfi_buf_t *b, uint64_t v) {
  uint8_t *p = b->buf + b->n;
  jit_put_uleb(&p, v);
  b->n = (size_t)(p - b->buf);
}

static void cfi_sleb(cfi_buf_t *b, int64_t v) {
  for (;;) {
    uint8_t byte = v & 0x7f;
    v >>= 7;
    bool done = (v == 0 && !(byte & 0x40)) || (v == -1 && (byte & 0x40));
    cfi_u8(b, done ? byte : byte | 0x80);
    if (done) return;
  }
}

static void cfi_close(cfi_buf_t *b, size_t length_at) {
  while ((b->n - length_at) % 8) cfi_u8(b, DW_CFA_nop);
  uint32_t length = (uint32_t)(b->n - length_at - 4);
  memcpy(b->buf + length_at, &length, 4);
}

static uint8_t *jit_build_eh_frame(uintptr_t start, size_t len, uint32_t fp_cfa_off) {
  cfi_buf_t b = {0};

  size_t cie_at = b.n;
  cfi_u32(&b, 0);
  cfi_u32(&b, 0);
  cfi_u8(&b, 1);
  cfi_u8(&b, 'z');
  cfi_u8(&b, 'R');
  cfi_u8(&b, 0);
  cfi_uleb(&b, DW_CODE_ALIGN);
  cfi_sleb(&b, -8);
  cfi_uleb(&b, DW_REG_RA);
  cfi_uleb(&b, 1);
  cfi_u8(&b, 0x00);
  cfi_u8(&b, DW_CFA_def_cfa);
  cfi_uleb(&b, DW_REG_SP);
  cfi_uleb(&b, DW_CODE_ALIGN == 1 ? 8 : 0);
  cfi_close(&b, cie_at);

  size_t fde_at = b.n;
  cfi_u32(&b, 0);
  cfi_u32(&b, (uint32_t)(b.n - cie_at));
  cfi_u64(&b, (uint64_t)start);
  cfi_u64(&b, (uint64_t)len);
  cfi_uleb(&b, 0);
  cfi_u8(&b, DW_CFA_def_cfa);
  cfi_uleb(&b, DW_REG_FP);
  cfi_uleb(&b, fp_cfa_off);
  cfi_u8(&b, DW_CFA_offset | DW_REG_RA);
  cfi_uleb(&b, (fp_cfa_off - 8) / 8);
  cfi_u8(&b, DW_CFA_offset | DW_REG_FP);
  cfi_uleb(&b, fp_cfa_off / 8);
  cfi_close(&b, fde_at);
  cfi_u32(&b, 0);

  uint8_t *out = malloc(b.n);
  if (out) memcpy(out, b.buf, b.n);
  return out;
}

static uintptr_t jit_eh_frame_fde(const uint8_t *eh_frame) {
  uint32_t cie_len;
  memcpy(&cie_len, eh_frame, 4);
  return (uintptr_t)(eh_frame + 4 + cie_len);
}

static void jit_register_unwind(jit_code_range_t *r) {
  r->eh_frame = jit_build_eh_frame(r->start, r->end - r->start, r->fp_cfa_off);
  if (!r->eh_frame) return;
  if (__unw_add_dynamic_fde) __unw_add_dynamic_fde(jit_eh_frame_fde(r->eh_frame));
  else __register_frame(r->eh_frame);
}

static void jit_register_all(struct jit_code_registry *reg) {
  if (reg->registering) return;
  reg->registering = true;
  for (size_t i = 0; i < reg->len; i++)
    if (reg->ranges[i].fp_cfa_off) jit_register_unwind(&reg->ranges[i]);
}

static void jit_deregister_unwind(jit_code_range_t *r) {
  if (!r->eh_frame) return;
  if (__unw_remove_dynamic_fde) __unw_remove_dynamic_fde(jit_eh_frame_fde(r->eh_frame));
  else __deregister_frame(r->eh_frame);
  free(r->eh_frame);
  r->eh_frame = NULL;
}

#endif

static jit_code_range_t *jit_code_range_find(struct jit_code_registry *reg, uintptr_t pc) {
  if (!reg || !reg->len) return NULL;
  size_t lo = 0, hi = reg->len;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    jit_code_range_t *r = &reg->ranges[mid];
    if (pc < r->start) hi = mid;
    else if (pc >= r->end) lo = mid + 1;
    else return r;
  }
  return NULL;
}

static uint32_t jit_site_checkpoints(uint32_t n_sites) {
  return (n_sites + JIT_SITE_CHECKPOINT - 1) / JIT_SITE_CHECKPOINT;
}

static size_t jit_site_inline_offset(uint32_t n_sites) {
  size_t at = jit_site_checkpoints(n_sites) * sizeof(jit_site_checkpoint_t);
  size_t align = _Alignof(sv_jit_frame_t);
  return (at + align - 1) / align * align;
}

static const sv_jit_frame_t *jit_site_inline_frames(const jit_code_range_t *r) {
  return (const sv_jit_frame_t *)(r->sites + jit_site_inline_offset(r->n_sites));
}

static bool jit_code_range_site(const jit_code_range_t *r, uintptr_t ret, jit_call_site_t *out) {
  uint32_t n_ckpt = jit_site_checkpoints(r->n_sites);
  const jit_site_checkpoint_t *ckpt = (const jit_site_checkpoint_t *)r->sites;
  
  uint32_t off = (uint32_t)(ret - r->start);
  if (!r->n_sites || ckpt[0].site.ret_off > off) return false;

  uint32_t lo = 0, hi = n_ckpt;
  while (hi - lo > 1) {
    uint32_t mid = lo + (hi - lo) / 2;
    if (ckpt[mid].site.ret_off <= off) lo = mid;
    else hi = mid;
  }

  jit_call_site_t site = ckpt[lo].site;
  const uint8_t *p = r->sites + ckpt[lo].next;
  
  uint32_t left = r->n_sites - lo * JIT_SITE_CHECKPOINT - 1;
  if (left >= JIT_SITE_CHECKPOINT) left = JIT_SITE_CHECKPOINT - 1;

  while (left-- > 0) {
    jit_call_site_t next = site;
    next.ret_off += jit_get_uleb(&p);
    next.bc_off += jit_unzigzag(jit_get_uleb(&p));
    next.inline_at += site.inline_depth;
    next.inline_depth = jit_get_uleb(&p);
    if (next.ret_off > off) break;
    site = next;
  }

  *out = site;
  return true;
}

static int jit_site_cmp(const void *a, const void *b) {
  uint32_t x = ((const sv_jit_call_site_t *)a)->ret_off, y = ((const sv_jit_call_site_t *)b)->ret_off;
  return x < y ? -1 : x > y;
}

static uint8_t *jit_encode_sites(const jit_code_desc_t *desc, const uint32_t **out_resume) {
  const sv_jit_call_site_t *sites = desc->sites;
  uint32_t count = desc->n_sites;
  uint32_t n_inline = 0;
  size_t stream = 0;

  for (uint32_t i = 0; i < count; i++) {
    n_inline += sites[i].depth;
    if (i == 0) continue;
    Ant_Assert(sites[i].ret_off >= sites[i - 1].ret_off, "jit call sites must be sorted by return offset");
    if (i % JIT_SITE_CHECKPOINT == 0) continue;
    stream += jit_uleb_size(sites[i].ret_off - sites[i - 1].ret_off);
    stream += jit_uleb_size(jit_zigzag(sites[i].bc_off - sites[i - 1].bc_off));
    stream += jit_uleb_size(sites[i].depth);
  }

  size_t head = jit_site_inline_offset(count) + n_inline * sizeof(sv_jit_frame_t);
  size_t resume_at = (head + stream + _Alignof(uint32_t) - 1) / _Alignof(uint32_t) * _Alignof(uint32_t);
  uint8_t *block = malloc(resume_at + desc->n_resume * sizeof(uint32_t));
  if (!block) return NULL;

  jit_site_checkpoint_t *ckpt = (jit_site_checkpoint_t *)block;
  sv_jit_frame_t *frames = (sv_jit_frame_t *)(block + jit_site_inline_offset(count));
  
  uint8_t *p = block + head;
  uint32_t inline_at = 0;

  for (uint32_t i = 0; i < count; i++) {
    jit_call_site_t site = { sites[i].ret_off, sites[i].bc_off, inline_at, sites[i].depth };
    memcpy(frames + inline_at, sites[i].frames, (size_t)site.inline_depth * sizeof(*frames));

    if (i % JIT_SITE_CHECKPOINT == 0) {
      ckpt[i / JIT_SITE_CHECKPOINT] = (jit_site_checkpoint_t){ site, (uint32_t)(p - block) };
    } else {
      jit_put_uleb(&p, site.ret_off - sites[i - 1].ret_off);
      jit_put_uleb(&p, jit_zigzag(site.bc_off - sites[i - 1].bc_off));
      jit_put_uleb(&p, site.inline_depth);
    }
    
    inline_at += site.inline_depth;
  }

  uint32_t *resume = (uint32_t *)(block + resume_at);
  if (desc->n_resume) memcpy(resume, desc->resume_offs, desc->n_resume * sizeof(*resume));
  *out_resume = resume;
  
  return block;
}

static FILE *jit_perf_map;
static pthread_once_t jit_perf_map_once = PTHREAD_ONCE_INIT;

static void jit_perf_map_open(void) {
  char path[64];
  snprintf(path, sizeof(path), "/tmp/perf-%d.map", (int)uv_os_getpid());
  jit_perf_map = fopen(path, "w");
}

static void jit_perf_map_note(sv_func_t *func, bool opt, const void *code, size_t code_len) {
  pthread_once(&jit_perf_map_once, jit_perf_map_open);
  if (!jit_perf_map) return;
  
  uint32_t line = 0, col = 0;
  (void)sv_lookup_srcpos(func, 0, &line, &col);
  
  const char *name = func->name ? func->name : "<anonymous>";
  fprintf(jit_perf_map, "%lx %zx %s:%s@%u\n", (unsigned long)(uintptr_t)code, code_len, opt ? "opt" : "jit", name, line);
  fflush(jit_perf_map);
}

bool jit_code_add(sv_jit_ctx_t *jc, const jit_code_desc_t *desc) {
  if (!jc || !desc->code || !desc->code_len) return false;

  struct jit_code_registry *reg = jc->code_registry;
  if (!reg) {
    reg = jc->code_registry = calloc(1, sizeof(*reg));
    if (!reg) return false;
  }

  if (reg->len == reg->cap) {
    size_t cap = reg->cap ? reg->cap + reg->cap / 2 : 64;
    jit_code_range_t *grown = realloc(reg->ranges, cap * sizeof(*grown));
    if (!grown) return false;
    reg->ranges = grown;
    reg->cap = cap;
  }

  jit_code_range_t r = {
    .start = (uintptr_t)desc->code,
    .end = (uintptr_t)desc->code + desc->code_len,
    .func = desc->func,
  };

  if (desc->n_sites || desc->n_resume) {
    r.sites = jit_encode_sites(desc, &r.resume_ret);
    if (!r.sites) return false;
    r.n_sites = desc->n_sites;
    r.n_resume = desc->n_resume;
  }

#if JIT_UNWIND_REGISTER
  if (desc->fp_cfa_off >= 16 && desc->fp_cfa_off % 8 == 0) r.fp_cfa_off = desc->fp_cfa_off;
  if (reg->registering && r.fp_cfa_off) jit_register_unwind(&r);
#endif

  size_t at = reg->len;
  while (at > 0 && reg->ranges[at - 1].start > r.start) at--;
  memmove(&reg->ranges[at + 1], &reg->ranges[at], (reg->len - at) * sizeof(*reg->ranges));
  
  reg->ranges[at] = r;
  reg->len++;
  
  if (!reg->lo || r.start < reg->lo) reg->lo = r.start;
  if (r.end > reg->hi) reg->hi = r.end;
  
  if (desc->func && sv_debug_unlikely(SV_DEBUG_PERF_MAP))
    jit_perf_map_note(desc->func, desc->opt, desc->code, desc->code_len);
  
  return true;
}

void jit_code_info(
  void *data, MIR_item_t func_item, void *code, size_t code_len,
  uint32_t fp_cfa_off, const MIR_call_site_t *sites, size_t n_sites
) {
  sv_jit_ctx_t *jc = data;
  jit_code_info_ctx_t *info = &jit_code_info_ctx;
  bool body = info->item && func_item == info->item;
  if (!body && !JIT_UNWIND_REGISTER) return;

  jit_code_desc_t desc = {
    .func = body ? info->func : NULL,
    .code = code,
    .code_len = code_len,
    .fp_cfa_off = fp_cfa_off,
  };

  if (!body || !n_sites) {
    if (!jit_code_add(jc, &desc) && body) info->failed = true;
    return;
  }

  sv_jit_call_site_t *list = malloc(n_sites * (sizeof(*list) + sizeof(uint32_t)));
  if (!list) {
    info->failed = true;
    return;
  }

  const jit_call_tagging_t *t = info->tagging;
  uint32_t *resume = (uint32_t *)(list + n_sites);
  uint32_t count = 0, n_resume = 0;

  for (size_t i = 0; i < n_sites; i++) {
    uint32_t idx = sites[i].tag - 1;
    if (idx >= t->n_sites) continue;
    const jit_call_site_info_t *site = &t->sites[idx];
    sv_jit_call_site_t *out = &list[count++];
    *out = (sv_jit_call_site_t){ .ret_off = sites[i].ret_off, .bc_off = site->bc_off, .depth = (uint32_t)site->inl.depth };
    memcpy(out->frames, site->inl.frames, out->depth * sizeof(*out->frames));
    if (site->resume) resume[n_resume++] = sites[i].ret_off;
  }

  qsort(list, count, sizeof(*list), jit_site_cmp);
  desc.sites = list;
  desc.n_sites = count;
  desc.resume_offs = resume;
  desc.n_resume = n_resume;
  
  if (!jit_code_add(jc, &desc)) info->failed = true;
  free(list);
}

void jit_code_unregister(sv_jit_ctx_t *jc, const void *code) {
  struct jit_code_registry *reg = jc ? jc->code_registry : NULL;
  jit_code_range_t *r = reg ? jit_code_range_find(reg, (uintptr_t)code) : NULL;
  if (!r || r->start != (uintptr_t)code) return;
  
  #if JIT_UNWIND_REGISTER
  jit_deregister_unwind(r);
  #endif
  
  free(r->sites);
  size_t at = (size_t)(r - reg->ranges);
  
  memmove(&reg->ranges[at], &reg->ranges[at + 1], (reg->len - at - 1) * sizeof(*reg->ranges));
  reg->len--;
}

void jit_drop_all_code(sv_jit_ctx_t *jc) {
  struct jit_code_registry *reg = jc ? jc->code_registry : NULL;
  if (!reg) return;
  
  for (size_t i = 0; i < reg->len; i++) {
    sv_func_t *func = reg->ranges[i].func;
    if (!func) continue;
    func->jit_code = NULL;
    func->jit_code_cold = false;
    func->back_edge_count = 0;
    func->jit_compiled_tfb_ver = 0;
    func->call_count = SV_JIT_THRESHOLD - SV_JIT_RECOMPILE_DELAY;
  }
}

void jit_code_registry_destroy(sv_jit_ctx_t *jc) {
  struct jit_code_registry *reg = jc ? jc->code_registry : NULL;
  if (!reg) return;
  for (size_t i = 0; i < reg->len; i++) {
#if JIT_UNWIND_REGISTER
    jit_deregister_unwind(&reg->ranges[i]);
#endif
    free(reg->ranges[i].sites);
  }
  free(reg->ranges);
  free(reg);
  jc->code_registry = NULL;
}

static jit_code_range_t *jit_code_range_at(struct jit_code_registry *reg, uintptr_t pc) {
  if (!reg || pc < reg->lo || pc >= reg->hi) return NULL;
  jit_code_range_t *r = jit_code_range_find(reg, pc);
  return r && r->func ? r : NULL;
}

void sv_jit_forget_dying(ant_t *js, uint64_t epoch) {
  sv_jit_ctx_t *jc = js->jit_ctx;
  struct jit_code_registry *reg = jc ? jc->code_registry : NULL;
  
  if (!reg) return;
  size_t kept = 0;
  
  for (size_t i = 0; i < reg->len; i++) {
    jit_code_range_t *r = &reg->ranges[i];
    
    if (r->func && sv_code_unit_dying(r->func->unit, epoch)) {
      #if JIT_UNWIND_REGISTER
      jit_deregister_unwind(r);
      #endif
      free(r->sites);
      continue;
    }
    
    if (kept != i) reg->ranges[kept] = *r;
    kept++;
  }
  
  reg->len = kept;
}

__attribute__((no_sanitize("address")))
static void jit_code_mark_range(ant_t *js, void *ctx, uintptr_t lo, uintptr_t hi) {
  struct jit_code_registry *reg = ctx;
  for (uintptr_t at = lo; at + sizeof(uintptr_t) <= hi; at += sizeof(uintptr_t)) {
    uintptr_t word = *(const uintptr_t *)at;
    
    jit_code_range_t *r = jit_code_range_at(reg, word);
    if (r) gc_mark_func_ref(js, r->func);
  }
}

void jit_code_mark_stack(sv_jit_ctx_t *jc, ant_t *js) {
  struct jit_code_registry *reg = jc ? jc->code_registry : NULL;
  if (!reg || !reg->len) return;
  gc_stack_live_ranges(js, jit_code_mark_range, reg);
}

int sv_jit_frames_at(ant_t *js, uintptr_t pc, sv_jit_frame_t *out, int cap) {
  sv_jit_ctx_t *jc = js ? js->jit_ctx : NULL;
  jit_code_range_t *r = jit_code_range_at(jc ? jc->code_registry : NULL, pc);
  if (!r || cap < 1) return 0;

  jit_call_site_t site;
  if (!r->sites || !jit_code_range_site(r, pc, &site)) {
    out[0] = (sv_jit_frame_t){ r->func, -1 };
    return 1;
  }

  const sv_jit_frame_t *frames = jit_site_inline_frames(r) + site.inline_at;
  int n = 0;
  
  for (int d = (int)site.inline_depth - 1; d >= 0 && n < cap - 1; d--) out[n++] = frames[d];
  out[n++] = (sv_jit_frame_t){ r->func, site.bc_off };
  
  return n;
}

#if JIT_UNWIND_SUPPORTED

#if defined(__APPLE__)
static constexpr bool JIT_WALK_PEEKS = true;
#else
static constexpr bool JIT_WALK_PEEKS = false;
#endif

typedef struct {
  struct jit_code_registry *reg;
  sv_jit_activation_t **out;
  sv_jit_activation_t *inline_out;
  int cap, n;
  int funcs, limit;
  gc_vm_seg_t *seg;
  sv_jit_osr_mark_t *osr;
  uintptr_t stack_top;
  int vm_fp;
  int seg_start;
  uint32_t runs, jit_entries;
  bool in_run;
  bool host_pending;
  bool full;
} jit_walk_t;

static void jit_walk_close_run(jit_walk_t *w, uintptr_t caller_pc) {
  bool construct = ant_jit_entered_as_construct(caller_pc);
  (*w->out)[w->n - 1].entered = construct ? SV_JIT_ENTERED_AS_CONSTRUCT : SV_JIT_ENTERED_AS_CALL;
}

static bool jit_walk_push(jit_walk_t *w, sv_jit_activation_t a) {
  if (w->n == w->cap) {
    int cap = w->cap * 2;
    bool owned = *w->out != w->inline_out;
    
    sv_jit_activation_t *grown = owned ? realloc(*w->out, (size_t)cap * sizeof(*grown)) : malloc((size_t)cap * sizeof(*grown));
    if (!grown) return false;
    if (!owned) memcpy(grown, *w->out, (size_t)w->n * sizeof(*grown));
    
    *w->out = grown;
    w->cap = cap;
  }
  
  (*w->out)[w->n++] = a;
  if (a.func) w->funcs++;
  
  return true;
}

static void jit_walk_pass_marks(jit_walk_t *w, uintptr_t frame_addr) {
  for (;;) {
    uintptr_t seg = w->seg && (uintptr_t)w->seg < frame_addr ? (uintptr_t)w->seg : UINTPTR_MAX;
    uintptr_t osr = w->osr && (uintptr_t)w->osr < frame_addr ? (uintptr_t)w->osr : UINTPTR_MAX;
    if (seg == UINTPTR_MAX && osr == UINTPTR_MAX) return;
    
    if (osr < seg) {
      if (w->n > w->seg_start) (*w->out)[w->n - 1].osr_host = true;
      w->osr = w->osr->prev;
    } else {
      w->host_pending = w->seg->jit_depth == UINT32_MAX;
      w->vm_fp = w->seg->entry_vm_fp - (w->host_pending ? 0 : 1);
      w->seg = w->seg->prev;
    }
    
    w->seg_start = w->n;
  }
}

static bool jit_walk_visit(jit_walk_t *w, uintptr_t pc, uintptr_t frame_addr) {
  if (frame_addr > w->stack_top) return false;
  jit_walk_pass_marks(w, frame_addr);

  jit_code_range_t *r = jit_code_range_at(w->reg, pc);
  if (!r && w->host_pending) {
    w->host_pending = false;
    w->vm_fp--;
  }
  
  if (!r) {
    if (!w->in_run) return true;
    jit_walk_close_run(w, pc);
    if (w->full) return false;
    
    if (w->runs >= w->jit_entries) {
      jit_walk_pass_marks(w, w->seg ? (uintptr_t)w->seg : UINTPTR_MAX);
      return false;
    }
    
    w->in_run = false;
    return true;
  }
  
  if (w->full) {
    jit_walk_push(w, (sv_jit_activation_t){ .pc = pc, .vm_fp = w->vm_fp });
    return false;
  }

  if (!w->in_run) w->runs++;
  w->in_run = true;

  bool resumed = false;
  for (uint32_t i = 0; i < r->n_resume && !resumed; i++) resumed = pc - r->start == r->resume_ret[i];
  
  sv_jit_activation_t a = { 
    .func = resumed ? NULL : r->func, 
    .pc = pc, .vm_fp = w->vm_fp, 
    .osr_host = w->host_pending 
  };
  
  if (w->host_pending) {
    w->host_pending = false;
    w->vm_fp--;
  }
  
  if (!jit_walk_push(w, a)) return false;
  if (w->limit < 0 || w->funcs < w->limit) return true;
  w->full = sv_func_construct_needs_caller(a.func);
  return w->full && !JIT_WALK_PEEKS;
}

#if defined(__APPLE__)

static void jit_walk_peek(jit_walk_t *w, uintptr_t caller_pc) {
  if (ant_jit_entered_as_construct(caller_pc)) jit_walk_close_run(w, caller_pc);
  else jit_walk_push(w, (sv_jit_activation_t){ .pc = caller_pc, .vm_fp = w->vm_fp });
}

static uintptr_t jit_stack_top(void) {
  static _Thread_local uintptr_t top;
  if (!top) top = (uintptr_t)pthread_get_stackaddr_np(pthread_self());
  return top;
}

__attribute__((noinline))
static void jit_walk_native(jit_walk_t *w) {
  uintptr_t fp = (uintptr_t)__builtin_frame_address(0);
  while (fp && !(fp & 7)) {
    uintptr_t caller_fp = ((const uintptr_t *)fp)[0];
    uintptr_t ret = ((const uintptr_t *)fp)[1];
    if (caller_fp <= fp) return;
    if (!jit_walk_visit(w, ret, caller_fp)) {
      if (w->full) jit_walk_peek(w, ((const uintptr_t *)caller_fp)[1]);
      return;
    }
    fp = caller_fp;
  }
}

#else

static uintptr_t jit_stack_top(void) {
  return UINTPTR_MAX;
}

static _Unwind_Reason_Code jit_walk_frame(struct _Unwind_Context *uc, void *arg) {
  jit_walk_t *w = arg;
  uintptr_t pc = (uintptr_t)_Unwind_GetIP(uc);
  return jit_walk_visit(w, pc, (uintptr_t)_Unwind_GetCFA(uc)) ? _URC_NO_REASON : _URC_NORMAL_STOP;
}

static void jit_walk_native(jit_walk_t *w) {
  jit_register_all(w->reg);
  _Unwind_Backtrace(jit_walk_frame, w);
}

#endif

typedef enum : uint8_t {
  JIT_CATCH_PASSES,
  JIT_CATCH_CAUGHT,
  JIT_CATCH_UNKNOWN,
} jit_catch_t;

static constexpr int JIT_CATCH_WALK_FRAMES = 8;

__attribute__((noinline))
static jit_catch_t jit_catch_at(struct jit_code_registry *reg, uintptr_t pc) {
  jit_code_range_t *r = jit_code_range_at(reg, pc);
  if (!r) return JIT_CATCH_UNKNOWN;
  if (r->catch_ret == pc) return (jit_catch_t)r->catch_known;

  jit_call_site_t site;
  jit_catch_t known = JIT_CATCH_UNKNOWN;
  uint32_t resume, depth;
  bool finally;

  bool resumed = false;
  for (uint32_t i = 0; i < r->n_resume && !resumed; i++) resumed = pc - r->start == r->resume_ret[i];

  if (!resumed && r->sites && jit_code_range_site(r, pc, &site) && site.ret_off == pc - r->start && site.bc_off >= 0) {
    const sv_jit_frame_t *inlined = jit_site_inline_frames(r) + site.inline_at;
    known = sv_func_catch_at(r->func, (uint32_t)site.bc_off, &resume, &depth, &finally) ? JIT_CATCH_CAUGHT : JIT_CATCH_PASSES;
    for (uint32_t d = 0; d < site.inline_depth && known == JIT_CATCH_PASSES; d++) {
      if (inlined[d].bc_off < 0) known = JIT_CATCH_UNKNOWN;
      else if (sv_func_catch_at(inlined[d].func, (uint32_t)inlined[d].bc_off, &resume, &depth, &finally)) known = JIT_CATCH_CAUGHT;
    }
  }

  r->catch_ret = pc;
  r->catch_known = known;
  return known;
}

#if defined(__APPLE__)

static constexpr int JIT_CATCH_WALK_HELPERS = 4;

[[gnu::always_inline]] static inline bool jit_catch_walk(struct jit_code_registry *reg) {
  const uintptr_t *fp = __builtin_frame_address(0);
  int helpers = 0;
  while (fp[1] < reg->lo || fp[1] >= reg->hi) {
    if (++helpers > JIT_CATCH_WALK_HELPERS || fp[0] <= (uintptr_t)fp) return false;
    fp = (const uintptr_t *)fp[0];
  }
  fp = (const uintptr_t *)fp[0];
  for (int n = 0; n < JIT_CATCH_WALK_FRAMES && fp && !((uintptr_t)fp & 7); n++) {
    if (fp[1] < reg->lo || fp[1] >= reg->hi) return false;
    jit_catch_t known = jit_catch_at(reg, fp[1]);
    if (known != JIT_CATCH_PASSES) return known == JIT_CATCH_CAUGHT;
    if (fp[0] <= (uintptr_t)fp) return false;
    fp = (const uintptr_t *)fp[0];
  }
  return false;
}

#else

typedef struct {
  struct jit_code_registry *reg;
  int compiled, native;
  bool caught;
} jit_catch_walk_t;

static constexpr int JIT_CATCH_WALK_UNWOUND = 5;

static _Unwind_Reason_Code jit_catch_frame(struct _Unwind_Context *uc, void *arg) {
  jit_catch_walk_t *w = arg;
  uintptr_t pc = (uintptr_t)_Unwind_GetIP(uc);
  if (pc < w->reg->lo || pc >= w->reg->hi) return !w->compiled && ++w->native <= JIT_CATCH_WALK_UNWOUND ? _URC_NO_REASON : _URC_NORMAL_STOP;
  if (!w->compiled++) return _URC_NO_REASON;
  jit_catch_t known = jit_catch_at(w->reg, pc);
  w->caught = known == JIT_CATCH_CAUGHT;
  return known == JIT_CATCH_PASSES && w->compiled <= JIT_CATCH_WALK_FRAMES ? _URC_NO_REASON : _URC_NORMAL_STOP;
}

static bool jit_catch_walk(struct jit_code_registry *reg) {
  jit_catch_walk_t w = { .reg = reg };
  jit_register_all(reg);
  _Unwind_Backtrace(jit_catch_frame, &w);
  return w.caught;
}

#endif

uint64_t sv_jit_throw_captures;

static bool jit_throw_is_caught(ant_t *js) {
  sv_jit_ctx_t *jc = js->jit_ctx;
  bool caught = jc && jc->code_registry && jit_catch_walk(jc->code_registry) && !js->terminating;
  sv_jit_throw_captures += !caught;
  return caught;
}

int sv_jit_collect_activations(sv_vm_t *vm, sv_jit_activation_t **acts, int cap, int limit) {
  ant_t *js = vm ? vm->js : NULL;
  sv_jit_ctx_t *jc = js ? js->jit_ctx : NULL;
  if (!jc || !jc->code_registry || !js->jit_active_depth || limit == 0) return 0;

  jit_walk_t w = {
    .reg = jc->code_registry,
    .out = acts, .inline_out = *acts, .cap = cap,
    .limit = limit,
    .seg = js->vm_segs,
    .osr = vm->jit.osr_marks,
    .stack_top = jit_stack_top(),
    .vm_fp = vm->fp,
    .jit_entries = js->jit_active_depth,
  };
  jit_walk_native(&w);
  return w.n;
}

#else

int sv_jit_collect_activations(sv_vm_t *vm, sv_jit_activation_t **acts, int cap, int limit) {
  (void)vm; (void)acts; (void)cap; (void)limit;
  return 0;
}

uint64_t sv_jit_throw_captures;

static bool jit_throw_is_caught(ant_t *js) {
  (void)js;
  sv_jit_throw_captures++;
  return false;
}

#endif

ant_value_t sv_jit_throw(ant_t *js, ant_value_t value) {
  if (js_embed_exception_records(js)) return js_throw(js, value);
  if (is_err(value) || is_object_type(value)) return js_throw_unless(js, value, jit_throw_is_caught);
  if (jit_throw_is_caught(js)) return Ant_Exception_Raise(js, value, Ant_Value_Undefined);
  return js_throw(js, value);
}
