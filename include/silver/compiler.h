#pragma once

#include "silver/ast.h"
#include "silver/engine.h"
#include "silver/eval_scope_flags.h"

typedef enum {
  SV_COMPILE_SCRIPT = 0,
  SV_COMPILE_EVAL   = 1,
  SV_COMPILE_MODULE = 2,
  SV_COMPILE_REPL   = 3,
  SV_COMPILE_EVAL_FUNCTION = 4,
} sv_compile_mode_t;

typedef struct {
  ant_value_t this_val;
  ant_value_t env;
  ant_value_t new_target;
  const struct sv_eval_scope *layout;
} js_eval_scope_t;

js_eval_result_t js_eval_source(
  ant_t *js, const char *buf, size_t len,
  sv_compile_mode_t mode, bool strict, js_eval_scope_t scope
);

ant_value_t js_eval_in_frame(
  struct sv_vm *vm, ant_t *js, struct sv_frame *frame, const char *source, size_t len,
  const struct sv_eval_scope *layout, ant_value_t new_target
);

static inline bool sv_compile_mode_is_eval(sv_compile_mode_t mode) {
  return 
    mode == SV_COMPILE_EVAL || 
    mode == SV_COMPILE_EVAL_FUNCTION;
}

typedef struct { 
  const char *name;
  size_t len;
} sv_param_t;

typedef enum {
  SV_IMPORT_BIND_NONE = 0,
  SV_IMPORT_BIND_DEFAULT,
  SV_IMPORT_BIND_NAMED,
} sv_import_bind_kind_t;

typedef struct {
  uint8_t import_kind;
  const char *import_name;
  uint32_t import_name_len;
  sv_export_name_t *exports;
  bool may_tdz;
} sv_binding_meta_t;

typedef struct {
  int local;
  int depth;
  int block_depth;
  bool implicit;
  const char *marker;
  uint32_t marker_len;
} sv_with_scope_t;

typedef struct {
  const char *name;
  uint32_t len;
  uint32_t hash;
  int depth;
  int scope;
  int next;
  bool is_const;
} sv_spill_binding_t;

typedef struct {
  const char *name;
  uint32_t len;
  uint8_t writes;
  bool nested;
} sv_write_count_t;

typedef struct {
  const char *name;
  uint32_t name_len;
  uint32_t name_hash;
  int lookup_next;
  int depth;
  bool is_const;
  bool captured;
  bool is_tdz;
  uint8_t eval_flags;
  bool exports_function;
  bool char_code_at_hint;
  bool str_accumulating;
  bool type_derived;
  uint8_t inferred_type;
  uint32_t type_fact;
  int type_use_head;
  sv_binding_meta_t binding;
} sv_local_t;

typedef struct {
  int local;
  uint32_t fact;
} sv_type_dep_t;

typedef struct {
  uint32_t fact;
  uint32_t derived;
  int at;
  int local;
  int prev;
} sv_type_use_t;

typedef struct {
  sv_type_dep_t deps[16];
  sv_type_use_t uses[32];
  sv_type_dep_t promos[16];
} sv_type_seed_t;

typedef struct {
  uint32_t fact_next;
  uint32_t dep_seq;
  const sv_ast_t *cache_node;
  const void *cache_owner;
  int cache_code_len;
  uint32_t cache_dep_seq;
  int cache_dep_base;
  int cache_dep_count;
  uint32_t assign_depth;
  uint8_t cache_type;
  sv_type_dep_t *deps;
  int dep_count;
  int dep_cap;
  sv_type_use_t *uses;
  int use_count;
  int use_cap;
  sv_type_dep_t *promos;
  int promo_count;
  int promo_cap;
  sv_type_seed_t *seed;
} sv_type_scratch_t;

typedef struct {
  int *offsets;
  int count;
  int cap;
} sv_patch_list_t;

typedef struct {
  const char *name;
  uint32_t len;
} sv_deferred_export_t;

typedef struct {
  int stack_local;
  int stash_local;
  int scope_depth;
  bool is_async;
} sv_using_cleanup_t;

typedef struct {
  int local_count;
  int using_count;
} sv_unwind_mark_t;

typedef enum {
  SV_LOOP_ITERATION,
  SV_LOOP_SWITCH,
  SV_LOOP_LABEL,
  SV_LOOP_LABEL_OF_LOOP,
  SV_LOOP_RETURN_LANDING,
} sv_loop_kind_t;

typedef struct {
  int loop_start;
  sv_patch_list_t breaks;
  sv_patch_list_t continues;
  int scope_depth;
  int unwind_depth;
  const char *label;
  uint32_t label_len;
  bool is_switch;
  bool is_block;
  bool labels_loop;
  int iter_unwind_index;
  int iter_completion_local;
  bool iter_async;
  bool iterates;
  int type_child_mark;
  int type_use_start;
  uint32_t type_fact_mark;
} sv_loop_t;

typedef struct const_dedup_entry {
  const char *str;
  size_t len;
  int index;
  UT_hash_handle hh;
} const_dedup_entry_t;

typedef struct sv_line_table {
  const char *source;
  int count;
  int hint;
  int col_line;
  uint32_t col_off;
  uint32_t col;
  bool ascii;
  uint32_t offsets[];
} sv_line_table_t;

typedef struct {
  const char *name;
  uint32_t len;
  uint8_t kind;
  uint32_t hash;
  bool is_static;
  bool has_getter;
  bool has_setter;
  struct sv_compiler *owner;
  int local;
  int method_local;
  int slot;
  int method_slot;
  struct sv_private_scope *scope;
} sv_private_name_t;

typedef struct sv_private_scope {
  struct sv_private_scope *parent;
  sv_private_name_t *names;
  int *index;
  int index_cap;
  int count;
  int cap;
  sv_private_name_t brand;
} sv_private_scope_t;

typedef struct {
  sv_runtime_binding_t *bindings;
  uint32_t count;
  uint32_t capacity;
  uint32_t parent;
  int local_count;
  bool binds_arguments;
  bool binds_params;
  bool has_exports;
  sv_eval_scope_flags_t flags;
} sv_eval_scope_builder_t;

typedef struct {
  const char *name;
  uint32_t len;
  uint32_t used;
  bool descends;
  bool stacks;
} sv_class_slots_t;

typedef struct sv_compiler {
  ant_t *js;
  const char *filename;
  const char *source;
  ant_offset_t source_len;

  uint8_t *code;
  int code_len;
  int code_cap;

  ant_value_t *constants;
  int const_count;
  int const_cap;

  sv_atom_t *atoms;
  int atom_count;
  int atom_cap;
  uint32_t *atom_index;
  uint32_t atom_index_cap;

  sv_map_template_desc_t *map_templates;
  int map_template_count;
  int map_template_cap;

  int ic_count;
  bool alloc_failed;
  bool oom_raised;

  sv_local_t *locals;
  int local_count;
  int local_cap;
  sv_local_t local_sink;
  
  int *local_lookup_heads;
  int local_lookup_cap;
  int max_local_count;
  int scope_depth;
  int local_floor;
  int with_floor;
  int param_locals;
  int param_bind_end;
  bool param_split;

  sv_upval_desc_t *upval_descs;
  sv_binding_meta_t *upval_bindings;
  int *upvalue_index;
  int upvalue_index_cap;

  int upvalue_count;
  int upvalue_cap;

  sv_eval_scope_builder_t *eval_scopes;
  int eval_scope_count;
  int eval_scope_cap;
  int eval_scope_shared;
  int eval_scope_shared_withs;
  const void *eval_scope_shared_private;
  bool eval_scope_shareable;
  uint32_t eval_scope_flat_used;

  sv_loop_t *loops;
  int loop_count;
  int loop_cap;
  int loop_lost;
  sv_loop_t loop_sink;

  struct sv_compiler *enclosing;
  struct sv_compiler *derived_field_owner;
  sv_ast_t **field_inits;

  int field_init_count;
  int *field_locals;
  int private_method_count;
  int private_methods_local;
  int param_count;

  const sv_ast_t *value_params_node;
  uint64_t value_params;
  bool value_params_known;

  sv_type_scratch_t *types;
  sv_type_scratch_t type_storage;
  sv_type_seed_t *type_seed;
  int type_dep_mark;
  int type_use_mark;
  int type_promo_mark;
  int type_loop_depth;
  int type_region_depth;
  bool type_any;
  int type_child_count;
  uint8_t store_type;
  int store_dep_base;
  const sv_ast_t *store_node;
  sv_patch_list_t *optional_chain;

  const sv_ast_t *write_scan_node;
  sv_write_count_t *write_counts;
  uint32_t write_count_cap;
  bool write_counts_known;

  bool is_arrow;
  bool is_static;
  bool is_async;
  bool is_generator;
  bool is_async_generator;
  bool is_strict;
  uint64_t var_name_bloom[4];
  
  bool allows_new_target;
  bool inherits_eval_env;
  bool owns_eval_env;
  bool lazy_eval_env;
  bool function_ctor_root;
  
  bool eval_shadows_undefined;
  bool eval_with;
  bool with_inherited;
  bool eval_shadows_global_this;
  ant_value_t eval_env;
  bool eval_reads_arguments;
  bool eval_writes_names;

  sv_eval_decl_t *eval_vars;
  sv_ast_list_t var_hoist_blocked;
  uint32_t *eval_var_index;
  uint32_t eval_var_count;
  uint32_t eval_var_cap;
  uint32_t eval_var_index_cap;
  sv_compile_mode_t mode;

  sv_eval_decl_t *global_lexicals;
  uint32_t global_lexical_count;

  bool is_tla;
  bool pauses;
  bool in_strict_region;
  bool has_strict_region;
  int strict_saved_local;
  bool args_length_only;
  bool regexp_exec_write_seen;
  bool regexp_replace_write_seen;
  
  int try_depth;
  uint8_t *unwind_kinds;
  sv_unwind_mark_t *unwind_marks;
  int unwind_count;
  int unwind_cap;
  int unwind_lost;
  int handler_close_floor;
  
  sv_with_scope_t *with_scopes;
  int with_cap;
  int with_depth;

  sv_spill_binding_t *spills;
  int *spill_heads;
  int spill_count;
  int spill_cap;
  int spill_head_cap;
  int spill_disabled;
  
  int completion_local;
  int arguments_local;
  bool args_mapped;
  int new_target_local;
  int super_local;
  bool super_referenced;
  int this_local;
  
  bool this_bound;
  bool this_checked;
  bool has_try;
  bool has_loop;
  bool reads_this;
  bool has_await;
  bool leaf_blocked;
  
  uint32_t op_count;
  bool eval_this_binding;
  bool eval_super_binding;
  bool is_derived_ctor;
  bool is_class_ctor;
  bool in_field_init;
  bool eval_field_thunk;
  bool eval_no_arguments;
  bool eval_private;
  bool no_arguments_scope;
  int derived_return_local;
  
  const sv_ast_t *this_bound_stmt;
  bool super_runs_once;
  int this_check_atom;
  int using_stack_local;
  int using_cleanup_count;
  int using_cleanup_cap;
  int using_lost;
  
  bool using_stack_async;
  sv_using_cleanup_t *using_cleanups;

  const char *pending_label;
  uint32_t pending_label_len;

  const char *inferred_name;
  uint32_t inferred_name_len;
  int inferred_key_upval;

  sv_srcpos_t *srcpos;
  int srcpos_count;
  int srcpos_cap;

  sv_type_info_t *slot_types;
  int slot_type_cap;

  sv_deferred_export_t *deferred_exports;
  int deferred_export_count;
  int deferred_export_cap;

  const_dedup_entry_t *const_dedup;
  sv_line_table_t *line_table;
  sv_private_scope_t *private_scope;

  struct sv_shaped_site { 
    uint32_t bc_off;
    uint32_t first_key;
    uint16_t key_count;
  } *shaped_sites;
  
  int shaped_site_count;
  int shaped_site_cap;

  uint32_t *object_sites;
  int object_site_count;
  int object_site_cap;

  uint32_t *put_const_slots;
  int put_const_slot_count;
  int put_const_slot_cap;
  
  uint32_t *shaped_keys;
  int shaped_key_count;
  int shaped_key_cap;

  struct sv_literal_site_desc {
    gc_shared_elements_t *block;
    uint32_t start;
    uint32_t count;
    uint32_t first_key;
    sv_literal_kind_t kind;
    uint8_t flags;
  } *literal_sites;

  int literal_site_count;
  int literal_site_cap;

  uint32_t *literal_keys;
  int literal_key_count;
  int literal_key_cap;
  sv_class_slots_t *class_slots;
  int class_slot_count;
  int class_slot_cap;
  uint32_t stacked_slots;
} sv_compiler_t;

#define SV_PARAM(name_literal) ((sv_param_t){ (name_literal), sizeof(name_literal) - 1 })

enum {
  SV_EVAL_SHADOWS_UNDEFINED    = 1 << 0,
  SV_EVAL_SHADOWS_GLOBAL_THIS  = 1 << 1,
  SV_EVAL_SCOPE_THIS_BINDING   = 1 << 4,
  SV_EVAL_SCOPE_FIELD_THUNK    = 1 << 5,
  SV_EVAL_SCOPE_SUPER_BINDING  = 1 << 6,
  SV_EVAL_SCOPE_STATIC         = 1 << 7,
  SV_EVAL_SCOPE_NO_ARGUMENTS   = 1 << 8,
  SV_EVAL_SCOPE_ENV_BOUND      = 1 << 9,
  SV_EVAL_SCOPE_PRIVATE        = 1 << 10,
};

uint16_t sv_eval_scope_bits(const sv_eval_scope_flags_t *flags);
uint16_t sv_eval_shadow_bits(ant_t *js, const js_eval_scope_t *scope, const char *source, size_t len);
uint16_t sv_eval_frame_shadow_bits(
  ant_t *js, const struct sv_frame *frame, const struct sv_eval_scope *layout, const char *source, size_t len
);

sv_func_t *sv_compile(
  ant_t *js, sv_ast_t *program, sv_compile_mode_t mode,
  const char *source, ant_offset_t source_len, uint16_t eval_shadows, ant_value_t eval_env
);

sv_func_t *sv_compile_function_with_params(
  ant_t *js, const sv_param_t *params,
  int param_count, const char *body,
  size_t body_len, bool is_async
);

sv_func_t *sv_compile_function(ant_t *js, const sv_function_parts_t *parts);
sv_func_t *compile_function_body(sv_compiler_t *enclosing, sv_ast_t *node, sv_compile_mode_t mode);

_Pragma("clang attribute push(__attribute__((noinline)), apply_to = function)")

void compile_array(sv_compiler_t *c, sv_ast_t *node);
void compile_array_destructure(sv_compiler_t *c, sv_ast_t *pat, bool keep);
void compile_assign(sv_compiler_t *c, sv_ast_t *node);
void compile_binary(sv_compiler_t *c, sv_ast_t *node);
void compile_break(sv_compiler_t *c, sv_ast_t *node);
void compile_call(sv_compiler_t *c, sv_ast_t *node);
void compile_class(sv_compiler_t *c, sv_ast_t *node);
void compile_continue(sv_compiler_t *c, sv_ast_t *node);
void compile_delete(sv_compiler_t *c, sv_ast_t *node);
void compile_destructure_binding(sv_compiler_t *c, sv_ast_t *pat, sv_var_kind_t kind);
void compile_do_while(sv_compiler_t *c, sv_ast_t *node);
void compile_export_decl(sv_compiler_t *c, sv_ast_t *node);
void compile_expr(sv_compiler_t *c, sv_ast_t *node);
void compile_for_in(sv_compiler_t *c, sv_ast_t *node);
void compile_for_of(sv_compiler_t *c, sv_ast_t *node);
void compile_for(sv_compiler_t *c, sv_ast_t *node);
void compile_func_expr(sv_compiler_t *c, sv_ast_t *node);
void compile_if(sv_compiler_t *c, sv_ast_t *node);
void compile_import_decl(sv_compiler_t *c, sv_ast_t *node);
void compile_label(sv_compiler_t *c, sv_ast_t *node);
void compile_lhs_set(sv_compiler_t *c, sv_ast_t *target, bool keep);
void compile_member(sv_compiler_t *c, sv_ast_t *node);
void compile_new(sv_compiler_t *c, sv_ast_t *node);
void compile_object_destructure(sv_compiler_t *c, sv_ast_t *pat, bool keep);
void compile_object(sv_compiler_t *c, sv_ast_t *node);
void compile_optional_get(sv_compiler_t *c, sv_ast_t *node);
void compile_optional(sv_compiler_t *c, sv_ast_t *node);
void compile_stmt(sv_compiler_t *c, sv_ast_t *node);
void compile_stmts(sv_compiler_t *c, const sv_ast_list_t *list);
void compile_switch(sv_compiler_t *c, sv_ast_t *node);
void compile_tail_return_expr(sv_compiler_t *c, sv_ast_t *expr);
void emit_iter_close_seq(sv_compiler_t *c, bool is_async);
void emit_async_generator_await(sv_compiler_t *c);
void compile_template(sv_compiler_t *c, sv_ast_t *node);
void compile_ternary(sv_compiler_t *c, sv_ast_t *node);
void compile_try(sv_compiler_t *c, sv_ast_t *node);
void compile_typeof(sv_compiler_t *c, sv_ast_t *node);
void compile_unary(sv_compiler_t *c, sv_ast_t *node);
void compile_update(sv_compiler_t *c, sv_ast_t *node);
void compile_var_decl(sv_compiler_t *c, sv_ast_t *node);
void compile_while(sv_compiler_t *c, sv_ast_t *node);

#pragma clang attribute pop
