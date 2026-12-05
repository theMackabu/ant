#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include "gc.h"
#include "gc/objects.h"
#include "internal.h"
#include "runtime.h"
#include "numbers.h"
#include "silver/eval_scope_flags.h"

static constexpr int SV_JIT_ARGS_BUF_CAP = 16;
static constexpr unsigned SV_KEYED_PUT_ENTRIES = 256;

static constexpr uint8_t SV_MAP_TEMPLATE_MAX_SUBSTITUTIONS = 3;
static constexpr uint32_t SV_MAP_TEMPLATE_TABLE_MAGIC = UINT32_C(0x4d54504c);

static constexpr uint8_t SV_CLASS_FLAG_HAS_NAME     = 1u << 0;
static constexpr uint8_t SV_CLASS_FLAG_HAS_HERITAGE = 1u << 1;

typedef enum {
  SV_DEFINE_METHOD_GETTER   = 1u << 0,
  SV_DEFINE_METHOD_SETTER   = 1u << 1,
  SV_DEFINE_METHOD_SET_NAME = 1u << 2,
  SV_DEFINE_METHOD_NON_ENUM = 1u << 3,
  SV_DEFINE_METHOD_FIELD    = 1u << 4,
} sv_define_method_flags_t;

typedef enum {
  SV_OPF_JIT_ELIGIBLE               = 1u << 0,
  SV_OPF_JIT_INLINEABLE             = 1u << 1,
  SV_OPF_JIT_NEEDS_BAILOUT          = 1u << 2,
  SV_OPF_JIT_NEEDS_INC_LOCAL        = 1u << 3,
  SV_OPF_JIT_NEEDS_ARGS_BUF         = 1u << 4,
  SV_OPF_JIT_NEEDS_TCO_ARGS         = 1u << 5,
  SV_OPF_JIT_NEEDS_ITER_ROOTS       = 1u << 6,
  SV_OPF_JIT_NEEDS_CLOSE_UPVAL      = 1u << 7,
  SV_OPF_JIT_NEEDS_IC_EPOCH         = 1u << 8,
  SV_OPF_JIT_LOCAL_NUMERIC_BAILOUT  = 1u << 9,
  SV_OPF_JIT_BRANCH32               = 1u << 10,
  SV_OPF_JIT_BRANCH8                = 1u << 11,
  SV_OPF_JIT_OSR_BACKEDGE           = 1u << 12,
  SV_OPF_BUILDER_TARGET             = 1u << 13,
  SV_OPF_JIT_INLINE_ARGC            = 1u << 14,
  SV_OPF_TERMINAL                   = 1u << 15,
  SV_OPF_SLOT_READ                  = 1u << 16,
  SV_OPF_SLOT_WRITE                 = 1u << 17,
  SV_OPF_SLOT_FRAME                 = 1u << 18,
  SV_OPF_MARKER                     = 1u << 19,
  SV_OPF_JIT_QUIET_INELIGIBLE       = 1u << 20,
  SV_OPF_OPT_NATIVE                 = 1u << 21,
  SV_OPF_OPT_NO_GENERIC             = 1u << 22,
  SV_OPF_LABEL_NOT_EDGE             = 1u << 23,
  SV_OPF_OPT_HANDLER                = 1u << 24,
  SV_OPF_OPT_ROOT_ONLY              = 1u << 25,
  SV_OPF_OPT_INLINE_IN_TRY          = 1u << 26,
  SV_OPF_JIT_INLINE_SIDE_EFFECT     = 1u << 27,
  SV_OPF_JIT_INLINE_GUARD_RESTART   = 1u << 28,
  SV_OPF_JIT_INLINE_AFTER_EFFECT    = 1u << 29,
  SV_OPF_OPT_COLD                   = 1u << 30,
} sv_opcode_flags_t;

typedef enum {
#define OP_DEF(name, size, n_pop, n_push, f) OP_##name,
#include "silver/opcode.h"
  OP__COUNT
} sv_op_t;

typedef enum {
  SV_SPECIAL_ARGUMENTS     = 0,
  SV_SPECIAL_NEW_TARGET    = 1,
  SV_SPECIAL_SUPER         = 2,
  SV_SPECIAL_MODULE_IMPORT = 3,
  SV_SPECIAL_ARGC          = 4,
  SV_SPECIAL_EVAL_ENV      = 5,
  SV_SPECIAL_STRICT_ENTER  = 6,
  SV_SPECIAL_STRICT_LEAVE  = 7,
} sv_special_obj_t;

typedef enum {
  SV_STABLE_BUILTIN_PROMISE_RESOLVE = 0,
} sv_stable_builtin_t;

extern const char *const sv_op_names[OP__COUNT];

bool sv_op_stack_effect(
  const sv_func_t *func,
  const uint8_t *ip, int *pops, int *pushes
);

int *sv_func_stack_depth_map(const sv_func_t *func);
int *sv_func_try_map(const sv_func_t *func);
int sv_func_finally_index(const sv_func_t *func, int finally_off);

static const uint8_t sv_op_size[OP__COUNT] = {
#define OP_DEF(name, size, n_pop, n_push, f) [OP_##name] = (size),
#include "silver/opcode.h"
};

static const uint8_t sv_op_npop[OP__COUNT] = {
#define OP_DEF(name, size, n_pop, n_push, f) [OP_##name] = (n_pop),
#include "silver/opcode.h"
};

static const uint8_t sv_op_npush[OP__COUNT] = {
#define OP_DEF(name, size, n_pop, n_push, f) [OP_##name] = (n_push),
#include "silver/opcode.h"
};

static const uint32_t sv_op_flags[OP__COUNT] = {
#define OP_FLAG(name, flags) [OP_##name] = (flags),
#include "silver/opcode.h"
};

typedef enum {
#define OP_FMT(name) SVF_##name,
#include "silver/opcode.h"
  SVF__COUNT,
} sv_op_fmt_t;

static const uint8_t sv_op_fmts[OP__COUNT] = {
#define OP_DEF(name, size, n_pop, n_push, f) [OP_##name] = SVF_##f,
#include "silver/opcode.h"
};

static const bool sv_op_ic_slots[OP__COUNT] = {
#define OP_IC_SLOT(name) [OP_##name] = true,
#include "silver/opcode.h"
};

typedef struct {
  const char *str;
  uint32_t len;
  bool maybe_numeric;
} sv_atom_t;

static inline sv_atom_t sv_length_atom(ant_t *js) {
  return (sv_atom_t){ js->intern.length, 6, false };
}

static inline bool sv_op_has_ic_slot(sv_op_t op) {
  return (unsigned)op < OP__COUNT && sv_op_ic_slots[op];
}

static inline bool sv_op_is_yield_star(sv_op_t op) {
  return op >= OP_YIELD_STAR_INIT && op <= OP_YIELD_STAR_ASYNC_RESULT;
}

static_assert(
  OP_YIELD_STAR_ASYNC_RESULT - OP_YIELD_STAR_INIT == 6, 
  "yield* opcodes must stay contiguous"
);

typedef enum {
  SV_MAP_TEMPLATE_GET = 0,
  SV_MAP_TEMPLATE_HAS,
} sv_map_template_operation_t;

typedef struct sv_map_template_desc {
  sv_atom_t segments[SV_MAP_TEMPLATE_MAX_SUBSTITUTIONS + 1];
  uint8_t substitution_count;
  uint8_t operation;
} sv_map_template_desc_t;

typedef struct {
  uint32_t count;
  uint32_t magic;
} sv_map_template_table_header_t;

static inline bool sv_map_template_is_canonical_pair_get(
  const sv_map_template_desc_t *desc
) {
  return 
    desc && desc->operation == SV_MAP_TEMPLATE_GET &&
    desc->substitution_count == 2 &&
    desc->segments[0].len == 0 && desc->segments[2].len == 0;
}

static_assert(
  _Alignof(sv_map_template_desc_t) <= CODE_ARENA_ALIGNMENT,
  "map template descriptor alignment exceeds the code arena guarantee"
);

static_assert(
  sizeof(sv_map_template_table_header_t) % _Alignof(sv_map_template_desc_t) == 0,
  "map template table header must preserve descriptor alignment"
);

#ifndef ANT_WASM_EMBED
static_assert(
  UINT32_MAX <= SIZE_MAX / sizeof(sv_map_template_desc_t),
  "map template descriptor table must fit in size_t"
);
#endif

typedef struct {
  uint16_t index;
  bool is_local: 1;
  bool is_const: 1;
  bool may_tdz: 1;
  bool by_value: 1;
  bool write_once: 1;
} sv_upval_desc_t;

static_assert(
  sizeof(sv_upval_desc_t) == 4, 
  "sv_upval_desc_t must stay 4 bytes"
);

typedef struct {
  uint32_t bc_offset;
  uint32_t line;
  uint32_t col;
  uint32_t src_off;
  uint32_t src_end;
} sv_srcpos_t;

#define SV_IMPORT_SOURCE_PHASE "\x01import.source"
#define SV_IMPORT_SOURCE_PHASE_LEN 14

typedef enum {
  SV_TI_UNKNOWN = 0,
  SV_TI_NUM,
  SV_TI_STR,
  SV_TI_ARR,
  SV_TI_OBJ,
  SV_TI_BOOL,
  SV_TI_NULL,
  SV_TI_UNDEF,
} sv_local_type_t;

typedef struct {
  uint8_t type: 6;
  bool bound: 1;
  bool shared_slot: 1;
} sv_type_info_t;

static_assert(
  sizeof(sv_type_info_t) == 1,
  "sv_type_info_t must stay one byte"
);

typedef enum: uint8_t {
  SV_GF_IC_OWN = 0,
  SV_GF_IC_PROTOTYPE,
  SV_GF_IC_MISSING,
  SV_GF_IC_PRIMITIVE_DATA,
  SV_GF_IC_PRIMITIVE_MISSING,
  SV_GF_IC_SYMBOL_DESCRIPTION,
  SV_GF_IC_PRIMITIVE_SYMBOL_DESCRIPTION,
  SV_GF_IC_OWN_GETTER,
  SV_GF_IC_PROTO_GETTER,
} sv_get_field_ic_kind_t;

typedef enum: uint8_t {
  SV_SUPER_PUT_IC_EMPTY = 0,
  SV_SUPER_PUT_IC_DISABLED,
  SV_SUPER_PUT_IC_DATA,
  SV_SUPER_PUT_IC_DATA_ANY_SHAPE,
  SV_SUPER_PUT_IC_SETTER,
} sv_super_put_ic_kind_t;

typedef enum: uint8_t {
  SV_IC_SHAPE_REF_CACHED   = 1u << 0,
  SV_IC_SHAPE_REF_ADD_FROM = 1u << 1,
  SV_IC_SHAPE_REF_SUPER_BASE = SV_IC_SHAPE_REF_ADD_FROM,
  SV_IC_SHAPE_REF_ADD_TO   = 1u << 2,
  SV_IC_SHAPE_REF_SUPER_ADD_FROM = SV_IC_SHAPE_REF_ADD_TO,
  SV_IC_POLY_MEGA          = 1u << 3,
  SV_IC_MEGA_COMPILED      = 1u << 4,
  SV_IC_HAS_GET_POLY       = 1u << 5,
  SV_IC_HAS_PUT_POLY       = 1u << 6,
  SV_IC_UNIT_OWNED         = 1u << 7,
} sv_ic_flags_t;

static_assert(
  (SV_IC_SHAPE_REF_CACHED | SV_IC_SHAPE_REF_ADD_FROM | SV_IC_SHAPE_REF_ADD_TO | 
  SV_IC_POLY_MEGA | SV_IC_MEGA_COMPILED | SV_IC_HAS_GET_POLY | SV_IC_HAS_PUT_POLY | SV_IC_UNIT_OWNED) ==
  (SV_IC_SHAPE_REF_CACHED + SV_IC_SHAPE_REF_ADD_FROM + SV_IC_SHAPE_REF_ADD_TO + 
  SV_IC_POLY_MEGA + SV_IC_MEGA_COMPILED + SV_IC_HAS_GET_POLY + SV_IC_HAS_PUT_POLY + SV_IC_UNIT_OWNED),
  "IC flags must not share bits"
);

static constexpr uint32_t SV_IC_IDENTITY_MAX =
  UINTPTR_MAX > UINT32_MAX ?
  UINT32_MAX  : (uint32_t)(UINTPTR_MAX >> 1);

typedef struct {
  ant_shape_t *shape;
  ant_value_t receiver_proto;
  ant_object_t *holder;
  uint32_t index;
  uint32_t proto_id;
  uint32_t epoch;
  sv_get_field_ic_kind_t kind;
} sv_gf_poly_entry_t;

static constexpr unsigned SV_GF_POLY_WAYS = 8;
static constexpr unsigned SV_GF_MEGA_PRIMARY = 4096;
static constexpr unsigned SV_GF_MEGA_SECONDARY = 1024;

static_assert((SV_GF_MEGA_PRIMARY & (SV_GF_MEGA_PRIMARY - 1)) == 0, "mega tables are masked");
static_assert((SV_GF_MEGA_SECONDARY & (SV_GF_MEGA_SECONDARY - 1)) == 0, "mega tables are masked");

static constexpr unsigned SV_GF_MEGA_SHAPE_SHIFT = 4;
static constexpr unsigned SV_GF_MEGA_KEY_SHIFT = 3;
static constexpr unsigned SV_GF_MEGA_PROTO_SHIFT = 5;
static constexpr unsigned SV_GF_MEGA_MIX_SHIFT = 13;

typedef struct {
  ant_shape_t *shape;
  ant_value_t receiver_proto;
  const char *key;
  ant_object_t *holder;
  uint32_t index;
  uint32_t proto_id;
  uint32_t epoch;
  sv_get_field_ic_kind_t kind;
} sv_gf_mega_entry_t;

struct sv_gf_mega_cache {
  sv_gf_mega_entry_t primary[SV_GF_MEGA_PRIMARY];
  sv_gf_mega_entry_t secondary[SV_GF_MEGA_SECONDARY];
};

sv_gf_mega_cache_t *sv_gf_mega_ensure(ant_t *js);
sv_gf_mega_cache_t *sv_gf_mega_keyed_ensure(ant_t *js);

void sv_gf_mega_clear(ant_t *js);
void sv_ic_polys_release_shapes(ant_t *js);
void sv_ic_identities_reset(ant_t *js);

struct sv_gf_poly {
  sv_gf_poly_entry_t entries[SV_GF_POLY_WAYS];
  uint8_t next;
  uint32_t kept;
  uint32_t kept_epoch;
  sv_gf_poly_t *prev, *link_next;
};

typedef struct {
  ant_shape_t *shape;
  ant_shape_t *to_shape;
  uint32_t index;
  uint32_t epoch;
  uintptr_t proto;
  bool add;
} sv_pf_poly_entry_t;

struct sv_pf_poly {
  sv_pf_poly_entry_t entries[SV_GF_POLY_WAYS];
  uint8_t next;
  uint32_t kept;
  uint32_t kept_epoch;
  sv_pf_poly_t *prev, *link_next;
};

static_assert(
  offsetof(sv_gf_poly_t, entries) == 0, 
  "compiled code walks poly entries from the block"
);

typedef struct {
  ant_shape_t *cached_shape;
  uint32_t cached_index;
  uint32_t epoch;
  
  union {
    sv_get_field_ic_kind_t get_kind;
    uint8_t eval_depth;
    sv_super_put_ic_kind_t super_put_kind;
  };
  
  sv_ic_flags_t shape_ref_mask;
  
  union {
    uint16_t slow_hits;
    uint16_t eval_absent_level;
    uint16_t eval_refills;
  };
  
  union {
    uint32_t prototype_epoch;
    uint32_t fill_epoch;
    uint32_t eval_var_epoch;
    uint32_t eval_seen;
  };

  union {
    ant_object_t *cached_holder;
    sv_pf_poly_t *put_poly;
    const struct sv_eval_scope *eval_parent_scope;
  };
  
  union {
    uintptr_t cached_aux;
    uintptr_t add_proto;
    uintptr_t super_put_holder_depth;
  };
  
  // Each IC slot belongs to one bytecode site/op. Field reads use receiver_proto
  // as documented by get_kind; property-add ICs use add, comparisons use comparison.
  // Comparison ICs need both their direct prototype and object-lifetime epoch.
  union {
    ant_value_t receiver_proto;
    
    struct {
      ant_value_t receiver_proto;
      sv_gf_poly_t *poly;
    } get;
    
    struct {
      ant_shape_t *from_shape;
      ant_shape_t *to_shape;
      uint32_t slot;
      uint32_t epoch;
    } add;
    
    struct {
      ant_value_t receiver_proto;
      uint32_t object_epoch;
    } comparison;
    
    struct {
      ant_shape_t *base_shape;
      ant_shape_t *add_from_shape;
    } super_put;
    
    struct {
      ant_shape_t *absent_shape;
      ant_shape_t *holder_shape;
      const struct sv_eval_scope *outer_scope;
    } eval;
  } guard;
  
#ifdef ANT_WASM_EMBED
  uint32_t wasm32_proto_identity;
  uint8_t wasm32_cacheline_padding[12];
#endif
} sv_ic_entry_t;

static constexpr uint16_t SV_INIT_FIELD_FILL_LIMIT = 16;

static inline bool sv_init_field_ic_full(const sv_ic_entry_t *ic, uint32_t epoch) {
  return ic->fill_epoch == epoch && ic->slow_hits >= SV_INIT_FIELD_FILL_LIMIT;
}

static_assert(
  sizeof(sv_ic_entry_t) == 64,
  "IC entries must remain 64 bytes"
);

static_assert(
  offsetof(sv_ic_entry_t, guard.eval.absent_shape) == offsetof(sv_ic_entry_t, guard.add.from_shape) &&
  offsetof(sv_ic_entry_t, guard.eval.holder_shape) == offsetof(sv_ic_entry_t, guard.add.to_shape),
  "eval shape references are released through the add shape references"
);

typedef struct sv_keyed_put_cache {
  sv_ic_entry_t entries[SV_KEYED_PUT_ENTRIES];
  const ant_shape_t *shapes[SV_KEYED_PUT_ENTRIES];
  const char *keys[SV_KEYED_PUT_ENTRIES];
  const ant_shape_t *seen_shapes[SV_KEYED_PUT_ENTRIES];
  const char *seen_keys[SV_KEYED_PUT_ENTRIES];
} sv_keyed_put_cache_t;

sv_ic_entry_t *sv_keyed_put_entry(ant_t *js, const ant_shape_t *shape, const char *key);
void sv_keyed_put_clear(ant_t *js);
void sv_keyed_put_destroy(ant_t *js);

sv_gf_poly_t *sv_gf_poly_new(ant_t *js, sv_ic_entry_t *ic);
sv_pf_poly_t *sv_pf_poly_new(ant_t *js, sv_ic_entry_t *ic);

void sv_gf_poly_free(ant_t *js, sv_ic_entry_t *ic);
void sv_pf_poly_free(ant_t *js, sv_ic_entry_t *ic);
void sv_ic_polys_cleanup(ant_t *js);

static_assert(
  offsetof(sv_ic_entry_t, guard.super_put.base_shape) == offsetof(sv_ic_entry_t, guard.add.from_shape),
  "the super store base shape is owned through the add-from shape reference"
);

static_assert(
  offsetof(sv_ic_entry_t, guard.super_put.add_from_shape) == offsetof(sv_ic_entry_t, guard.add.to_shape),
  "the super store add-from shape is owned through the add-to shape reference"
);

static_assert(
  offsetof(sv_ic_entry_t, get_kind) < 24 &&
  offsetof(sv_ic_entry_t, epoch) < 24 &&
  offsetof(sv_ic_entry_t, cached_shape) < 24,
  "IC read guards must remain in the first 24 bytes"
);

bool sv_ic_shape_ref_register(ant_t *js, ant_shape_t **slot);
bool sv_ic_shape_ref_reserve(ant_t *js, size_t count);

void sv_ic_shape_refs_mark(ant_t *js);
void sv_ic_shape_refs_cleanup(ant_t *js);
void sv_func_alloc_ic_slots(ant_t *js, sv_func_t *func);

typedef struct {
  uint32_t bc_off;
  ant_shape_t *shared_shape;
  const uint32_t *key_atoms;
  uint16_t key_count;
  bool shape_build_failed;
  ant_value_t literal_template;
} sv_obj_site_cache_t;

typedef enum : uint8_t {
  SV_LITERAL_ARRAY,
  SV_LITERAL_OBJECT,
} sv_literal_kind_t;

typedef enum : uint8_t {
  SV_LITERAL_HAS_CHILDREN = 1u << 0,
  SV_LITERAL_HAS_DYNAMIC  = 1u << 1,
} sv_literal_flags_t;

static constexpr int SV_LITERAL_MAX_DEPTH = 8;
static constexpr int SV_LITERAL_INLINE_MAX = 32;

typedef struct sv_literal_site {
  ant_value_t boilerplate;
  gc_shared_elements_t *block;
  const uint32_t *key_atoms;
  uint32_t start;
  uint32_t count;
  sv_literal_kind_t kind;
  uint8_t flags;
  bool built_once;
} sv_literal_site_t;

static constexpr uint32_t SV_GF_IC_AUX_MISS_SHIFT = 8u;
static constexpr uint32_t SV_GF_IC_PROTO_ID_SHIFT = 32u;
static constexpr uint32_t SV_GF_IC_WARMUP_ENABLE  = 16u;
static constexpr uint32_t SV_GF_IC_MISS_DISABLE   = 4u;

static constexpr uintptr_t SV_GF_IC_AUX_WARMUP_MASK = (uintptr_t)0xFFu;
static constexpr uintptr_t SV_GF_IC_AUX_MISS_MASK   = (uintptr_t)0xFF00u;
static constexpr uintptr_t SV_GF_IC_AUX_ACTIVE_BIT  = (uintptr_t)0x10000u;

#define SV_IC_SHAPE_SLOT_DEAD ((ant_shape_t *)(uintptr_t)1)
#define SV_GF_IC_AUX_ALL_MASK (SV_GF_IC_AUX_WARMUP_MASK | SV_GF_IC_AUX_MISS_MASK | SV_GF_IC_AUX_ACTIVE_BIT)

static inline uint8_t sv_gf_ic_warmup(uintptr_t aux) {
  return (uint8_t)(aux & SV_GF_IC_AUX_WARMUP_MASK);
}

static inline uint8_t sv_gf_ic_miss_streak(uintptr_t aux) {
  return (uint8_t)((aux & SV_GF_IC_AUX_MISS_MASK) >> SV_GF_IC_AUX_MISS_SHIFT);
}

static inline bool sv_gf_ic_active(uintptr_t aux) {
  return (aux & SV_GF_IC_AUX_ACTIVE_BIT) != 0;
}

static inline bool sv_gf_kind_is_own(sv_get_field_ic_kind_t kind) {
  return kind == SV_GF_IC_OWN || kind == SV_GF_IC_OWN_GETTER;
}

static inline bool sv_gf_kind_is_proto(sv_get_field_ic_kind_t kind) {
  return kind == SV_GF_IC_PROTOTYPE || kind == SV_GF_IC_PROTO_GETTER;
}

static inline bool sv_gf_kind_is_symbol_description(sv_get_field_ic_kind_t kind) {
  return kind == SV_GF_IC_SYMBOL_DESCRIPTION || kind == SV_GF_IC_PRIMITIVE_SYMBOL_DESCRIPTION;
}

static inline uintptr_t sv_gf_ic_pack_aux(uint8_t warmup, uint8_t miss_streak, bool active) {
  uintptr_t aux = 
    ((uintptr_t)warmup & SV_GF_IC_AUX_WARMUP_MASK) |
    ((uintptr_t)miss_streak << SV_GF_IC_AUX_MISS_SHIFT);
  if (active) aux |= SV_GF_IC_AUX_ACTIVE_BIT;
  return aux;
}

const sv_srcpos_t *sv_srcpos_at(sv_func_t *func, int bc_offset);
bool sv_lookup_srcpos(sv_func_t *func, int bc_offset, uint32_t *line, uint32_t *col);
ant_value_t Ant_Value_LooseEquals(ant_t *js, ant_value_t l, ant_value_t r);

typedef struct {
  uint16_t bc_off;
  uint8_t miss_count;
  uint8_t disabled;
  sv_func_t *target;
} sv_call_target_fb_t;

typedef struct {
  void *ctx;
  void *module;
} sv_jit_module_t;

typedef struct {
  uint8_t *type_feedback;
  uint16_t *elem_types;
  
  ant_shape_t *ctor_proto_shape;
  struct opt_func_state *opt_state;
  struct sv_func **code_deps;
  
  uint32_t code_dep_count;
  uint32_t code_dep_cap;
  sv_jit_module_t *jit_modules;
  
  uint32_t jit_module_count;
  uint32_t jit_module_cap;
  uint32_t ctor_proto_slot;
  
  bool ctor_proto_shape_registered;
  uint8_t poly_recompiles;
  
  struct sv_jit_await_map *jit_await_map;
  const struct sv_try_table *try_table;
  
  uint8_t *builder_targets;
  uint32_t builder_target_bits;
} sv_func_sidecar_t;

static_assert(
  _Alignof(sv_func_sidecar_t) > ant_sidecar,
  "function sidecar pointer uses low-bit tag"
);

typedef struct {
  const char *name;
  uint32_t len;
  uint16_t index;
  uint8_t kind;
  bool is_const;
  const char *import_name;
  uint32_t import_len;
} sv_runtime_binding_t;

typedef struct sv_eval_scope {
  const sv_runtime_binding_t *bindings;
  uint32_t count;
  uint32_t parent;
  bool binds_arguments;
  bool binds_params;
  uint16_t eval_bits;
  sv_eval_scope_flags_t flags;
} sv_eval_scope_t;

enum {
  SV_EVAL_IC_MAX_DEPTH = 3,
  SV_EVAL_IC_CELL_DEPTH = 3,
  SV_EVAL_IC_CELL = 0x80,
  SV_EVAL_IC_OUTER_CELL = 0x81,
  SV_EVAL_IC_CHAIN = 0x82,
  SV_EVAL_IC_CHAIN_CELL = 0x83,
  SV_EVAL_IC_CHAIN_NONE = 0x84,
  SV_EVAL_IC_CHAIN_OFF = 0x85,
  SV_EVAL_IC_PENDING_OFF = 0x86,
  SV_EVAL_IC_PENDING = 0x87,
  SV_EVAL_IC_CHAIN_REFILLS = 3,
  SV_EVAL_IC_CHAIN_RETRY = 15,
  SV_EVAL_IC_NONE = 0xff,
};

static_assert(
  _Alignof(sv_eval_scope_t) > SV_EVAL_IC_CELL_DEPTH && SV_EVAL_IC_MAX_DEPTH <= SV_EVAL_IC_CELL_DEPTH,
  "eval cell cache entries keep the holder depth in the scope pointer's low bits"
);

enum {
  SV_EVAL_READS_ARGUMENTS = 1,
  SV_EVAL_WRITES_NAMES = 2,
};

enum {
  SV_EVAL_BIND_PARAM = 0,
  SV_EVAL_BIND_LOCAL = 1,
  SV_EVAL_BIND_UPVALUE = 2,
  SV_EVAL_BIND_KIND_MASK = 3,
  SV_EVAL_BIND_LEXICAL = 4,
  SV_EVAL_BIND_CATCH = 8,
  SV_EVAL_BIND_IMPORT_DEFAULT = 16,
  SV_EVAL_BIND_IMPORT_NAMED = 32,
  SV_EVAL_BIND_ARGUMENTS = 64,
};

typedef struct {
  const char *str;
  uint32_t len;
  bool annex_b;
  bool is_const;
} sv_eval_decl_t;

typedef struct {
  sv_eval_scope_t *eval_scopes;
  uint32_t eval_scope_count;
  
  sv_eval_decl_t *eval_vars;
  uint32_t eval_var_count;
  
  sv_eval_decl_t *global_lexicals;
  uint32_t global_lexical_count;
  
  sv_type_info_t local_types[];
} sv_func_metadata_t;

static_assert(
  _Alignof(sv_func_metadata_t) <= CODE_ARENA_ALIGNMENT,
  "function metadata alignment exceeds the code arena guarantee"
);

typedef ant_value_t (*sv_jit_func_t)(
  sv_vm_t *,
  ant_value_t,
  ant_value_t,
  ant_value_t,
  ant_value_t *,
  int, sv_closure_t *
);

struct sv_func {
  uint8_t *code;
  ant_value_t *constants;

  struct sv_func **child_funcs;
  struct sv_func *parent;

  sv_atom_t *atoms;
  sv_ic_entry_t *ic_slots;
  sv_obj_site_cache_t *obj_sites;
  sv_literal_site_t *literal_sites;
  
  sv_upval_desc_t *upval_descs;
  ant_realm_t *realm;

  sv_jit_func_t jit_code;
  uint8_t *type_feedback;
  uint8_t *local_type_feedback;
  
  sv_call_target_fb_t *call_target_fb;
  uint64_t gc_epoch;

  sv_code_unit_t *unit;
  struct sv_func *unit_next;
  uint32_t *gc_const_slots;

  union {
    sv_type_info_t *local_types;
    sv_func_metadata_t *metadata;
  } type_data;

  const char *name;
  const char *display_name;
  const char *filename;
  sv_srcpos_t *srcpos;
  const char *source;

  int code_len;
  int const_count;
  int child_func_count;
  int gc_const_slot_count;
  int atom_count;
  int max_locals;
  int max_stack;
  int local_type_count;
  int upvalue_count;

  uint32_t obj_site_count;
  uint32_t literal_site_count;

  uint32_t call_count;
  uint32_t back_edge_count;
  uint32_t jit_osr_threshold;
  uint32_t jit_bailout_tfb_ver;
  uint32_t tfb_version;
  uint32_t jit_compiled_tfb_ver;

  int srcpos_count;
  int source_line;
  int source_len;
  int source_start;
  int source_end;

  uint16_t ic_count;
  uint16_t param_count;
  uint16_t function_length;
  uint16_t op_count;

  bool is_strict: 1;
  bool is_arrow: 1;
  bool is_async: 1;
  bool has_await: 1;
  bool is_generator: 1;
  bool is_method: 1;
  bool is_static: 1;
  bool is_tla: 1;
  bool is_derived_ctor: 1;
  bool is_class_ctor: 1;
  bool has_dynamic_eval: 1;
  bool is_curried_step: 1;
  bool is_fusable_leaf: 1;
  bool has_try: 1;

  bool jit_compile_failed: 1;
  bool jit_compiling: 1;
  bool jit_loop_hot: 1;
  bool jit_code_cold: 1;
  bool jit_code_retier: 1;
  bool has_closure: 1;
  bool multi_closure: 1;
  bool jit_tdz_specialized: 1;
  bool jit_await_park: 1;
  bool jit_async_direct_off: 1;

  bool is_eval: 1;
  bool needs_eval_env: 1;
  bool lazy_eval_env: 1;
  bool allows_new_target: 1;
  bool has_map_templates: 1;
  bool uses_super: 1;
  bool has_loop: 1;
  bool reads_this: 1;
  bool is_synthetic: 1;
  bool display_name_varies: 1;

  bool jit_inline_reuse_checked: 1;
  bool jit_inline_reuse_empty: 1;
  bool fb_unit_watched: 1;
  bool fb_unit_target: 1;
  bool has_bound_closure: 1;
  bool jit_self_guarded: 1;
  bool opt_closure_pinned: 1;
  bool opt_inline_scanned: 1;
  uint8_t ctor_slot_class: 2;

  uint8_t jit_param_counters_off;
  uint8_t jit_snapshot_resets;
  uint8_t jit_bailout_count;
  uint8_t call_target_fb_count;
  uint8_t ctor_props;
  uint8_t jit_async_direct_awaits;
  uint8_t opt_unsupported_op[2];
  uint16_t array_site_count;
};

static_assert(
  OP__COUNT <= UINT8_MAX, 
  "an opcode and the none marker must fit in a byte"
);

static_assert(
  sizeof(void *) != 8 || sizeof(sv_func_t) <= 304,
  "sv_func_t must not grow past 304 bytes on 64-bit targets"
);

static inline void sv_func_prepare_ic_slots(ant_t *js, sv_func_t *func) {
  if (__builtin_expect(func->ic_count && !func->ic_slots, 0)) sv_func_alloc_ic_slots(js, func);
}

static inline uint32_t *sv_func_array_sites(const sv_func_t *func) {
  return (uint32_t *)(void *)(func->obj_sites + func->obj_site_count);
}

static inline uint8_t sv_ctor_slot_class(uint32_t props) {
  if (props <= ANT_INOBJ_BASE_SLOTS) return 0;
  return props <= ANT_INOBJ_WIDE_SLOTS ? 1 : 2;
}

static inline void sv_func_set_ctor_props(sv_func_t *func, uint32_t props) {
  func->ctor_props = props > UINT8_MAX ? UINT8_MAX : (uint8_t)props;
  func->ctor_slot_class = sv_ctor_slot_class(props) & 3;
}

static inline bool sv_func_may_construct(const sv_func_t *func) {
  return func && !func->is_arrow && !func->is_eval;
}

static inline bool sv_func_construct_needs_caller(const sv_func_t *func) {
  return sv_func_may_construct(func) && !func->is_class_ctor;
}

static inline uint8_t sv_construct_slots(const sv_func_t *func) {
  if (!func || !func->ctor_slot_class) return ANT_INOBJ_BASE_SLOTS;
  return func->ctor_slot_class == 1 ? ANT_INOBJ_WIDE_SLOTS : ANT_INOBJ_LARGE_SLOTS;
}

static inline const sv_map_template_desc_t *sv_map_template_desc_at(
  const sv_func_t *func, uint32_t index
) {
  if (!func || !func->has_map_templates || !func->code) return NULL;

  const sv_map_template_table_header_t *header =
    (const sv_map_template_table_header_t *)(const void *)(
      func->code - sizeof(sv_map_template_table_header_t));
  if (header->magic != SV_MAP_TEMPLATE_TABLE_MAGIC ||
      header->count == 0 || index >= header->count)
    return NULL;

  size_t table_size =
    (size_t)header->count * sizeof(sv_map_template_desc_t);
  
  const sv_map_template_desc_t *table =
    (const sv_map_template_desc_t *)(const void *)(
    (const uint8_t *)header - table_size);
  
  const sv_map_template_desc_t *desc = &table[index];
  if (desc->substitution_count == 0 ||
      desc->substitution_count > SV_MAP_TEMPLATE_MAX_SUBSTITUTIONS ||
      desc->operation > SV_MAP_TEMPLATE_HAS)
    return NULL;

  for (uint8_t i = 0; i <= desc->substitution_count; i++)
    if (desc->segments[i].len > 0 && !desc->segments[i].str) return NULL;
  
  return desc;
}

static inline sv_obj_site_cache_t *sv_obj_site_for_offset(
  sv_func_t *func,
  uint32_t bc_off
) {
  if (!func || !func->obj_sites || func->obj_site_count == 0) return NULL;

  uint32_t lo = 0;
  uint32_t hi = func->obj_site_count;
  
  while (lo < hi) {
    uint32_t mid = lo + (hi - lo) / 2;
    uint32_t site_off = func->obj_sites[mid].bc_off;
    if (site_off < bc_off) lo = mid + 1;
    else hi = mid;
  }
  
  if (lo >= func->obj_site_count || func->obj_sites[lo].bc_off != bc_off) return NULL;
  return &func->obj_sites[lo];
}

static inline sv_func_metadata_t *sv_func_metadata(sv_func_t *func) {
  if (!func || !func->has_dynamic_eval) return NULL;
  Ant_Assert(
    func->type_data.metadata != NULL,
    "dynamic-eval function must have metadata"
  );
  return func->type_data.metadata;
}

static inline sv_type_info_t *sv_func_local_types(sv_func_t *func) {
  if (!func) return NULL;
  if (!func->has_dynamic_eval) return func->type_data.local_types;
  sv_func_metadata_t *metadata = sv_func_metadata(func);
  return metadata ? metadata->local_types : NULL;
}

static inline const sv_eval_scope_t *sv_func_eval_scope(sv_func_t *func, uint32_t index) {
  sv_func_metadata_t *metadata = sv_func_metadata(func);
  Ant_Assert(metadata != NULL, "eval opcode requires function metadata");
  Ant_Assert(
    index < metadata->eval_scope_count,
    "eval opcode scope index is outside function metadata"
  );
  return &metadata->eval_scopes[index];
}

typedef enum {
  SV_COMPLETION_NONE = 0,
  SV_COMPLETION_THROW = 1,
  SV_COMPLETION_RETURN = 2,
  SV_COMPLETION_JUMP = 3,
} sv_completion_kind_t;

typedef struct {
  sv_completion_kind_t kind;
  ant_value_t value;
  uint8_t *jump_ip;
  uint16_t jump_finallies;
  uint16_t jump_pops;
} sv_completion_t;

typedef enum {
  SV_RESUME_NEXT = 0,
  SV_RESUME_THROW = 1,
  SV_RESUME_RETURN = 2,
} sv_resume_kind_t;

typedef struct sv_frame {
  uint8_t *ip;
  ant_value_t *bp;
  ant_value_t *lp;
  
  sv_func_t *func;
  ant_value_t callee;
  ant_value_t this;
  ant_value_t new_target;
  ant_value_t super_val;
  
  int prev_sp;
  int argc;
  
  sv_completion_t completion;
  sv_upvalue_t **upvalues;

  int upvalue_count;
  uint16_t handler_base;
  uint16_t handler_top;
  
  ant_value_t arguments_obj;
  ant_value_t eval_env;
} sv_frame_t;

static inline ant_value_t sv_frame_eval_env(ant_t *js, const sv_frame_t *frame) {
  return frame && is_object_type(frame->eval_env) ? frame->eval_env : js->global;
}

typedef enum {
  SV_HANDLER_TRY = 1,
  SV_HANDLER_FINALLY = 2,
  SV_HANDLER_TRY_FINALLY = 3,
} sv_handler_kind_t;

typedef struct {
  uint8_t *ip;
  int saved_sp;
  uint8_t kind;
  sv_completion_t completion;
} sv_handler_t;

struct sv_upvalue {
  ant_value_t *location;
  ant_value_t closed;
  struct sv_upvalue *next;
  uint64_t gc_epoch;
  uint8_t in_remember_set;
  uint8_t maps_arguments;
  uint8_t args_index;
  uint32_t args_owner;
};

static_assert(
  sizeof(struct sv_upvalue) == 40, 
  "arguments link fields must stay in the upvalue padding"
);

static_assert(
  offsetof(struct sv_upvalue, maps_arguments) == offsetof(struct sv_upvalue, in_remember_set) + 1,
  "upvalue flag bytes are read together as one u16"
);

typedef struct sv_activation {
  struct sv_activation *next_free;
  int frame_count;
  int stack_count;
  int handler_count;
  size_t capacity;
  sv_upvalue_t *open_upvalues;
  sv_frame_t *frames;
  ant_value_t *slots;
  sv_handler_t *handlers;
} sv_activation_t;

sv_activation_t *sv_activation_capture(
  sv_vm_t *vm, int entry_fp, 
  sv_activation_t *reuse
);

bool sv_activation_install(sv_vm_t *vm, sv_activation_t *act);
void sv_activation_seal(ant_t *js, sv_activation_t *act);
void sv_activation_discard(sv_vm_t *vm, int entry_fp);
bool sv_vm_reserve_handlers(sv_vm_t *vm, int extra);
void sv_frame_push_try_handlers(sv_vm_t *vm, sv_frame_t *frame, sv_func_t *func, int off, int base_sp);
bool sv_func_catch_at(sv_func_t *func, uint32_t off, uint32_t *resume_off, uint32_t *depth, bool *finally);
bool sv_func_in_finally_body(sv_func_t *func, int off);
void sv_try_table_free(const struct sv_try_table *table);

static inline void gc_upvalue_write_barrier(ant_t *js, sv_upvalue_t *uv, ant_value_t new_val) {
  if (uv->in_remember_set || uv->gc_epoch == 0) return;
  if (!is_tagged(new_val) || !gc_value_is_heap_ref(new_val)) return;
  if (uv->location == &uv->closed || gc_value_ref_is_young(new_val))
    gc_remember_upvalue(js, uv);
}

void js_arguments_upvalue_written(ant_t *js, sv_upvalue_t *uv, ant_value_t value);
void js_arguments_link_upvalue(ant_t *js, sv_frame_t *frame, sv_upvalue_t *uv);

static inline uint16_t sv_upvalue_flags(const sv_upvalue_t *uv) {
  uint16_t flags;
  __builtin_memcpy(&flags, &uv->in_remember_set, sizeof(flags));
  return flags;
}

static inline void sv_upvalue_store(ant_t *js, sv_upvalue_t *uv, ant_value_t val) {
  *uv->location = val;
  uint16_t flags = sv_upvalue_flags(uv);
  if (__builtin_expect(flags == 0, 1)) gc_upvalue_write_barrier(js, uv, val);
  else if (flags != 1) {
    gc_upvalue_write_barrier(js, uv, val);
    js_arguments_upvalue_written(js, uv, val);
  }
}

static inline void gc_upvalue_capture_barrier(ant_t *js, sv_upvalue_t *uv) {
  if (uv->in_remember_set || uv->gc_epoch == 0) return;
  ant_value_t value = *uv->location;
  if (gc_value_is_heap_ref(value) && gc_value_ref_is_young(value))
    gc_remember_upvalue(js, uv);
}

static inline sv_upvalue_t *js_upvalue_alloc(ant_t *js) {
  sv_upvalue_t *uv = (sv_upvalue_t *)fixed_arena_alloc_uninit(&js->upvalue_arena);
  if (uv) {
    memset(uv, 0, sizeof(*uv));
    if (js->young_upvalue_len < js->young_upvalue_cap)
      js->young_upvalues[js->young_upvalue_len++] = uv;
    else gc_track_young_upvalue_slow(js, uv);
  }
  return uv;
}

#define SV_CALL_HAS_BOUND_ARGS   (1u << 0)
#define SV_CALL_HAS_SUPER        (1u << 1)
#define SV_CALL_IS_ARROW         (1u << 2)
#define SV_CALL_IS_DEFAULT_CTOR  (1u << 3)
#define SV_CALL_BORROWED_UPVALS  (1u << 4)
#define SV_CALL_HAS_EVAL_ENV     (1u << 5)
#define SV_CALL_HAS_BOUND_THIS   (1u << 6)
#define SV_CALL_IS_UNCURRY       (1u << 7)

static constexpr char SV_CLASS_CTOR_CALL_ERROR[] =
  "Class constructor cannot be invoked without 'new'";

static constexpr char SV_DERIVED_CTOR_RETURN_ERROR[] =
  "Derived constructors may only return object or undefined";

#define SV_CLOSURE_INLINE_UPVALS 8

typedef struct sv_closure {
  uint32_t call_flags;
  int bound_argc;
  
  sv_func_t *func;
  sv_upvalue_t **upvalues;
  
  union {
    sv_upvalue_t *inline_upvals[SV_CLOSURE_INLINE_UPVALS];
    struct {
      ant_value_t cfunc;
      ant_cfunc_t fn;
    } native;
  };
  
  ant_value_t bound_this;
  ant_value_t super_val;
  ant_value_t func_obj;

  union {
    ant_value_t *bound_argv;
    struct {
      const char *name;
      uint32_t len;
    } pending;
  } u;

  ant_t *js;
  ant_value_t module_ctx;
  
  uint8_t in_remember_set;
  uint8_t generation;
  uint8_t ctor_props;
  uint8_t ctor_slots;
  uint64_t gc_epoch;
} sv_closure_t;

static_assert(sizeof(void *) != 8 || sizeof(sv_closure_t) == 160, "the inherited constructor property count lives in sv_closure_t padding");

static inline uint32_t sv_closure_ctor_props(const sv_closure_t *closure) {
  if (closure->ctor_props) return closure->ctor_props;
  return closure->func ? closure->func->ctor_props : 0;
}

static inline uint8_t sv_closure_construct_slots(const sv_closure_t *closure) {
  if (!closure) return ANT_INOBJ_BASE_SLOTS;
  return closure->ctor_slots ? closure->ctor_slots : sv_construct_slots(closure->func);
}

static inline bool sv_closure_has_lexical_this(const sv_closure_t *closure) {
  return 
    closure->func->is_arrow || 
    (closure->call_flags & SV_CALL_HAS_BOUND_THIS);
}

static inline void js_closure_alloc_prepare(ant_t *js) {
  js->gc.closure_alloc++;
  if (js->young_closure_len >= js->young_closure_trigger) gc_pressure(js);
}

static inline sv_closure_t *js_closure_alloc_finish(ant_t *js, sv_closure_t *c) {
  c->gc_epoch = gc_get_epoch(js);
  c->js = js;
  c->func_obj = 0;
  c->module_ctx = mkval(kTypeUndefined, 0);
  c->u.pending.name = NULL;
  c->u.pending.len = 0;
  c->in_remember_set = 0;
  c->generation = 0;
  c->ctor_props = 0;
  c->ctor_slots = 0;
  
  if (js->young_closure_len < js->young_closure_cap)
    js->young_closures[js->young_closure_len++] = c;
  else gc_track_young_closure_slow(js, c);
  
  return c;
}

static inline sv_closure_t *js_closure_alloc(ant_t *js) {
  js_closure_alloc_prepare(js);
  sv_closure_t *c = (sv_closure_t *)fixed_arena_alloc(&js->closure_arena);
  
  if (!c && gc_reclaim_arena(js, &js->closure_arena)) 
    c = (sv_closure_t *)fixed_arena_alloc(&js->closure_arena);
  
  if (!c) return NULL;
  return js_closure_alloc_finish(js, c);
}

static inline sv_closure_t *js_closure_alloc_hot(ant_t *js) {
  js_closure_alloc_prepare(js);
  sv_closure_t *c = (sv_closure_t *)fixed_arena_alloc_uninit(&js->closure_arena);
  
  if (!c && gc_reclaim_arena(js, &js->closure_arena)) 
    c = (sv_closure_t *)fixed_arena_alloc_uninit(&js->closure_arena);
  
  if (!c) return NULL;
  c->call_flags = 0;
  c->upvalues = NULL;
  
  return js_closure_alloc_finish(js, c);
}

static inline sv_closure_t *js_func_closure(ant_value_t func) {
  return (sv_closure_t *)vptr(func);
}

ant_value_t sv_string_builder_read_value(ant_t *js, ant_value_t value);
ant_value_t sv_async_entry_finish(sv_vm_t *vm, int entry_fp, ant_value_t result);
ant_value_t sv_closure_materialize_func_obj(ant_t *js, sv_closure_t *c, ant_value_t func_val);

static inline ant_value_t js_func_obj(ant_value_t func) {
  sv_closure_t *c = js_func_closure(func);
  if (__builtin_expect(c->func_obj == 0, 0))
    return sv_closure_materialize_func_obj(c->js, c, func);
  return c->func_obj;
}

static inline ant_value_t js_func_data(ant_value_t func) {
  if (vtype(func) != kTypeFunction) return js_get_slot(func, SLOT_DATA);
  return ((ant_object_t *)vptr(js_func_obj(func)))->u.data.value;
}

static inline ant_value_t sv_closure_heap_value(ant_t *js, sv_closure_t *closure) {
  return fixed_arena_owns(&js->closure_arena, closure) ? mkref(kTypeFunction, closure) : Ant_Value_Undefined;
}

static inline ant_value_t sv_closure_eval_env(const sv_closure_t *closure) {
  if (!closure || !(closure->call_flags & SV_CALL_HAS_EVAL_ENV) || !is_object_type(closure->func_obj)) return Ant_Value_Undefined;
  ant_value_t env = js_get_slot(closure->func_obj, SLOT_EVAL_ENV);
  return is_object_type(env) ? env : Ant_Value_Undefined;
}

static inline ant_value_t js_as_obj(ant_value_t v) {
  uint8_t t = vtype(v);
  if (t == kTypeObject) return v;
  if (t == kTypeFunction) return js_func_obj(v);
  return mkval(kTypeObject, vdata(v));
}

bool sv_vm_reserve(sv_vm_t *vm, int slots);

ant_value_t sv_vm_stage_frame(
  sv_vm_t *vm, sv_func_t *func, ant_value_t *args, int argc,
  ant_value_t **out_bp, ant_value_t **out_lp
);

ant_value_t sv_execute_closure_entry(
  sv_vm_t *vm,sv_closure_t *closure,
  ant_value_t callee_func, ant_value_t super_val,
  ant_value_t new_target, ant_value_t this_val,
  ant_value_t *args, int argc, ant_value_t *out_this
);

ant_value_t sv_async_call_lazy(
  sv_vm_t *vm, sv_closure_t *closure, ant_value_t callee_func, ant_value_t super_val,
  ant_value_t this_val, ant_value_t *args, int argc, uint8_t next_op
);

ant_value_t sv_execute_eval_entry(
  sv_vm_t *vm, sv_func_t *func, ant_value_t this_val, 
  ant_value_t eval_env, ant_value_t new_target
);

enum: uint8_t {
  SV_JIT_OSR_NONE = 0,
  SV_JIT_OSR_LOOP = 1,
  SV_JIT_OSR_AWAIT = 2,
};

typedef struct {
  uint8_t active;
  int bc_offset;
  ant_value_t *locals;
  int n_locals;
  ant_value_t *lp;
  ant_value_t *vstack;
  int vstack_sp;
} sv_jit_osr_t;

#define SV_TRY_MAX 64
#define SV_TDZ T_EMPTY

#define SV_HANDLER_INITIAL (SV_TRY_MAX * 2)
#define SV_HANDLER_HARD_MAX UINT16_MAX

#ifdef ANT_WASM_EMBED
#define SV_FRAMES_HARD_MAX 16384
#define SV_STACK_HARD_MAX  131072
#else
#define SV_FRAMES_HARD_MAX 65536
#define SV_STACK_HARD_MAX  524288
#endif

typedef struct sv_native_frame {
  struct sv_native_frame *caller;
  ant_value_t new_target;
} sv_native_frame_t;

typedef struct sv_jit_osr_mark {
  struct sv_jit_osr_mark *prev;
  sv_frame_t *frame;
  void *entry;
} sv_jit_osr_mark_t;

typedef struct {
  uint32_t bc_off;
  uint32_t live_start;
  uint16_t live_count;
  bool resumable;
  bool in_try;
} sv_jit_await_site_t;

typedef struct sv_jit_await_map {
  int site_count;
  sv_jit_await_site_t *sites;
  uint16_t *live;
} sv_jit_await_map_t;

typedef struct {
  uint32_t try_off;
  uint32_t pop_off;
  uint32_t catch_off;
  int32_t depth;
} sv_try_region_t;

typedef struct sv_try_table {
  int *map;
  int *depth;
  int count;
  sv_try_region_t regions[];
} sv_try_table_t;

typedef struct {
  int64_t kind;
  ant_value_t value;
  int64_t target;
} sv_jit_finally_t;

static inline int sv_jit_await_site_index(const sv_jit_await_map_t *map, uint32_t bc_off) {
  int lo = 0, hi = map->site_count - 1;
  
  while (lo <= hi) {
    int mid = (lo + hi) / 2;
    if (map->sites[mid].bc_off < bc_off) lo = mid + 1;
    else if (map->sites[mid].bc_off > bc_off) hi = mid - 1;
    else return mid;
  }
  
  return -1;
}

typedef struct sv_async_inline {
  int fp;
  bool entry;
  uint8_t next_op;
  struct coroutine *coro;
} sv_async_inline_t;

struct sv_vm {
  ant_t *js;

  ant_value_t *stack;
  int sp;
  int stack_size;

  sv_frame_t *frames;
  int fp;
  int max_frames;

  sv_upvalue_t *open_upvalues;
  sv_upvalue_t **capture_hints;
  uint64_t *capture_hinted;

  struct {
    sv_jit_osr_t osr;
    
    bool async_direct;
    uint8_t async_next_op;
    bool async_settled;
    
    bool mode_strict;
    int mode_fp;
    
    sv_jit_osr_mark_t *osr_marks;
    struct {
      bool active;
      int ip_offset;
      int n_params;
      int n_locals;
      int vstack_sp;
      ant_value_t *params;
      ant_value_t *locals;
      ant_value_t *vstack;
      ant_value_t arguments_obj;
      bool throwing;
      sv_jit_finally_t *finally;
    } resume;
  } jit;

  sv_handler_t *handler_stack;
  int handler_depth;
  int handler_cap;

  struct {
    bool active;
    bool pending;
    bool is_error;
    sv_resume_kind_t kind;
    int entry_fp;
    int saved_fp;
    ant_value_t value;
  } suspend;

  sv_native_frame_t *native_frame;

  struct {
    sv_async_inline_t *records;
    int len;
    int cap;
    bool deferred;
  } async_inline;
};

static_assert(
  offsetof(struct sv_vm, jit.async_next_op) < 4096,
  "fields read by compiled-code entry stubs need short immediate offsets"
);

int sv_async_entry_begin(sv_vm_t *vm, uint8_t next_op);

static inline uint8_t sv_get_u8(const uint8_t *ip)  { return ip[0]; }
static inline int8_t  sv_get_i8(const uint8_t *ip)  { return (int8_t)ip[0]; }

static inline uint16_t sv_get_u16(const uint8_t *ip) {
  uint16_t v; memcpy(&v, ip, 2); return v;
}

static inline sv_ic_entry_t *sv_ic_slot_for_operand(ant_t *js, sv_func_t *func, const uint8_t *ip, unsigned offset) {
  if (!func || !ip) return NULL;
  uint16_t idx = sv_get_u16(ip + offset);
  
  if (idx >= func->ic_count) return NULL;
  sv_ic_entry_t *slots = func->ic_slots;
  
  if (__builtin_expect(!slots, 0)) {
    sv_func_alloc_ic_slots(js, func);
    slots = func->ic_slots;
    if (!slots) return NULL;
  }
  
  return &slots[idx];
}

static inline sv_ic_entry_t *sv_atom_ic_slot(ant_t *js, sv_func_t *func, const uint8_t *ip) {
  return sv_ic_slot_for_operand(js, func, ip, 5);
}

static inline uint32_t sv_get_u32(const uint8_t *ip) {
  uint32_t v; memcpy(&v, ip, 4); return v;
}

static inline int32_t sv_get_i32(const uint8_t *ip) {
  int32_t v; memcpy(&v, ip, 4); return v;
}

static inline uint32_t sv_op_slot_operand(const uint8_t *ip) {
  return sv_op_fmts[*ip] == SVF_loc8 ? sv_get_u8(ip + 1) : sv_get_u16(ip + 1);
}

static inline int32_t sv_op_frame_slot(const uint8_t *ip, uint32_t param_count, bool *reads, bool *writes) {
  uint32_t flags = sv_op_flags[*ip];
  *reads = (flags & SV_OPF_SLOT_READ) != 0;
  *writes = (flags & SV_OPF_SLOT_WRITE) != 0;
  
  if (!(flags & (SV_OPF_SLOT_READ | SV_OPF_SLOT_WRITE))) return -1;
  uint32_t index = sv_op_slot_operand(ip);
  
  if (sv_op_fmts[*ip] == SVF_arg || (flags & SV_OPF_SLOT_FRAME)) return (int32_t)index;
  return (int32_t)(param_count + index);
}

static inline bool sv_frame_is_strict(const sv_frame_t *frame) {
  return frame && frame->func && frame->func->is_strict;
}

ant_value_t sv_frame_resume(
  sv_vm_t *vm, sv_frame_t *frame, int off,
  ant_value_t *vstack, int vstack_sp,
  ant_value_t *params, int n_params,
  ant_value_t *locals, int n_locals,
  sv_jit_finally_t *finally
);

static inline void sv_frame_reset_handlers(sv_vm_t *vm, sv_frame_t *frame) {
  vm->handler_depth = frame->handler_base;
  frame->handler_top = frame->handler_base;
}

static inline bool sv_slot_in_range(
  const ant_value_t *base, size_t count, 
  const ant_value_t *slot
) {
  if (!base || !slot || count == 0) return false;

  uintptr_t lo = (uintptr_t)base;
  uintptr_t hi = lo + count * sizeof(*base);
  uintptr_t addr = (uintptr_t)slot;
  return addr >= lo && addr < hi;
}

static inline bool sv_slot_in_vm_stack(const sv_vm_t *vm, const ant_value_t *slot) {
  return vm && sv_slot_in_range(vm->stack, (size_t)vm->stack_size, slot);
}

static inline bool sv_is_nullish_this(ant_value_t v) {
  return 
    vtype(v) == kTypeUndefined || vtype(v) == kTypeNull ||
    (vtype(v) == kTypeObject && vdata(v) == 0);
}

static inline ant_value_t sv_normalize_this_for_frame(ant_t *js, sv_func_t *func, ant_value_t this_val) {
  if (!func || func->is_arrow) return this_val;
  if (func->is_strict) return this_val;
  
  uint8_t type = vtype(this_val);
  if (type == kTypeUndefined || type == kTypeNull) return js->global_this;
  if (is_object_type(this_val) || type == kTypeBuiltin) return this_val;
  
  return js_normalize_sloppy_this(js, this_val);
}

static inline bool sv_vm_is_strict(const sv_vm_t *vm) {
  if (vm && vm->jit.mode_fp == vm->fp) return vm->jit.mode_strict;
  
  if (vm && vm->fp >= 0) {
    const sv_frame_t *f = &vm->frames[vm->fp];
    return f->func && f->func->is_strict;
  }
  
  return false;
}

static inline bool sv_is_strict_context(ant_t *js) {
  return sv_vm_is_strict(js->vm);
}

static inline ant_value_t sv_vm_get_new_target(const sv_vm_t *vm) {
  if (vm && vm->fp >= 0) return vm->frames[vm->fp].new_target;
  return Ant_Value_Undefined;
}

static inline ant_value_t sv_vm_get_super_val(const sv_vm_t *vm) {
  if (vm && vm->fp >= 0) return vm->frames[vm->fp].super_val;
  return Ant_Value_Undefined;
}

static inline int sv_frame_arg_slots(const sv_frame_t *frame) {
  if (!frame || !frame->func) return 0;
  return frame->argc > frame->func->param_count ? frame->argc : frame->func->param_count;
}

static inline ant_value_t sv_frame_get_arg_value(const sv_frame_t *frame, uint16_t idx) {
  int arg_slots = sv_frame_arg_slots(frame);
  if (!frame || !frame->bp || (int)idx >= arg_slots) return Ant_Value_Undefined;
  return frame->bp[idx];
}

static inline void sv_frame_set_arg_value(ant_t *js, sv_frame_t *frame, uint16_t idx, ant_value_t val) {
  int arg_slots = sv_frame_arg_slots(frame);
  if (!frame || !frame->bp || (int)idx >= arg_slots) return;
  frame->bp[idx] = val;
  if (vtype(frame->arguments_obj) != kTypeUndefined)
    js_arguments_sync_slot(js, frame->arguments_obj, idx, val);
}

static inline ant_value_t *sv_frame_slot_ptr(sv_frame_t *frame, uint16_t slot_idx) {
  if (!frame || !frame->func) return NULL;
  int param_count = frame->func->param_count;
  if ((int)slot_idx < param_count) {
    int arg_slots = sv_frame_arg_slots(frame);
    if ((int)slot_idx >= arg_slots || !frame->bp) return NULL;
    return &frame->bp[slot_idx];
  }
  if (!frame->lp) return NULL;
  return &frame->lp[slot_idx - param_count];
}

static inline void Silver_StringBuilder_GrowCachedLength(ant_string_builder_t *builder, size_t units) {
  ant_value_t cached = builder->cached;
  builder->cached = vtype(cached) == kTypeNumber
    ? Ant_Value_FromNumber(Ant_Value_AsNumberUnchecked(cached) + (double)units)
    : Ant_Value_Undefined;
}

__attribute__((always_inline)) 
static inline bool Silver_StringBuilder_TryAppendTail(ant_value_t lhs, ant_value_t rhs) {
  if (!str_is_heap_builder(lhs)) return false;
  ant_string_builder_t *builder = ant_str_builder_ptr(lhs);
  
  size_t tail_len = builder->tail_len;
  size_t room = STR_BUILDER_TAIL_CAP - tail_len;
  size_t n;

  if (vtype(rhs) == kTypeNumber) {
    int32_t iv;
    if (!ant_number_as_int32(Ant_Value_AsNumberUnchecked(rhs), &iv)) return false;
    n = ant_int32_chars_len(iv);
    if (n > room) return false;
    
    ant_int32_write(builder->tail + tail_len, n, iv);
  } else {
    ant_flat_string_t *flat = ant_str_flat_ptr(rhs);
    if (!flat || (flat->meta & STR_META_ASCII_MASK) != ((uint64_t)STR_ASCII_YES << STR_META_ASCII_SHIFT)) return false;
    n = (size_t)flat->len;
    if (n == 0 || n > room) return false;
    
    str_copy_small(builder->tail + tail_len, flat->bytes, n);
  }

  Silver_StringBuilder_GrowCachedLength(builder, n);
  builder->tail_len = (uint16_t)(tail_len + n);
  builder->len += (ant_offset_t)n;
  if (builder->ascii_state == STR_ASCII_UNKNOWN) builder->ascii_state = STR_ASCII_YES;
  
  return true;
}

ant_value_t sv_string_builder_append_at(
  sv_vm_t *vm, ant_t *js, ant_value_t *slot, sv_frame_t *frame,
  sv_func_t *func, uint16_t slot_idx, ant_value_t rhs
);

ant_value_t sv_string_builder_append_snapshot_at(
  sv_vm_t *vm, ant_t *js, ant_value_t *slot, sv_frame_t *frame,
  sv_func_t *func, uint16_t slot_idx, ant_value_t lhs, ant_value_t rhs
);

ant_value_t sv_string_builder_append_slot(
  sv_vm_t *vm, ant_t *js, sv_frame_t *frame,
  sv_func_t *func, uint16_t slot_idx, ant_value_t rhs
);

ant_value_t sv_string_builder_append_snapshot_slot(
  sv_vm_t *vm, ant_t *js, sv_frame_t *frame,
  sv_func_t *func, uint16_t slot_idx, ant_value_t lhs, ant_value_t rhs
);
