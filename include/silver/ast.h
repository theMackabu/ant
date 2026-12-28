#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "types.h"

#ifdef N_NULL
#undef N_NULL
#endif

typedef enum: uint8_t {
  SV_PARSE_SCRIPT,
  SV_PARSE_MODULE,
  SV_PARSE_REPL,
  SV_PARSE_DETECT,
} sv_parse_goal_t;

typedef enum: uint8_t {
  SV_VAR_VAR,
  SV_VAR_LET,
  SV_VAR_CONST,
  SV_VAR_USING,
  SV_VAR_AWAIT_USING,
} sv_var_kind_t;

typedef enum: uint8_t {
#define SV_AST_NODE(NAME, expression, fields) N_##NAME,
#include "silver/ast_nodes.h"
  N__COUNT
} sv_node_type_t;

enum {
#define SV_AST_FLAG(NAME) FN_BIT_##NAME,
#include "silver/ast_flags.h"
  FN_BIT_COUNT
};

static_assert(FN_BIT_COUNT <= 32, "AST flags share one 32-bit word");

enum {
#define SV_AST_FLAG(NAME) FN_##NAME = 1u << FN_BIT_##NAME,
#include "silver/ast_flags.h"
  FN_OPTIONAL_BASE = FN_SOLE_SUPER_CALL,
};

enum {
  SV_PROGRAM_NEW_TARGET = 1 << 0,
  SV_PROGRAM_SUSPEND    = 1 << 1,
  SV_PROGRAM_SUPER      = 1 << 2,
  SV_PROGRAM_PAUSES     = 1 << 3,
};

enum {
  EX_DEFAULT   = 1 << 0,
  EX_DECL      = 1 << 1,
  EX_NAMED     = 1 << 2,
  EX_FROM      = 1 << 3,
  EX_STAR      = 1 << 4,
  EX_NAMESPACE = 1 << 5,
};

typedef struct {
  sv_ast_t **items;
  int count;
  int cap;
} sv_ast_list_t;

typedef union {
  sv_ast_t *node;
  uint64_t bits;
} sv_ast_cell_t;

typedef struct {
  const sv_ast_cell_t *children;
  const sv_ast_list_t *args;
  uint16_t pending;
  uint8_t field;
  int arg;
} sv_ast_children_t;

typedef struct {
  const char *text;
  ant_offset_t len;
  ant_offset_t params_off, params_end;
  ant_offset_t body_off, body_end;
  bool is_async;
  bool is_generator;
} sv_function_parts_t;

enum {
  SV_WRITE_REPEATED = 1,
  SV_WRITE_NESTED = 2,
  SV_WRITE_SUBTREE = 4,
};

typedef struct {
  const sv_ast_t *node;
  unsigned flags;
} sv_ast_write_site_t;

struct sv_ast {
  sv_node_type_t type;
  uint8_t op;
  sv_var_kind_t var_kind;
  uint8_t this_props;
  uint32_t flags, src_off, src_end;
};

typedef struct {
  const char *str;
  uint32_t len;
} sv_ast_text_t;

typedef struct {
  double value;
} sv_ast_number_t;

typedef struct {
  const sv_ast_write_site_t *body_writes;
  uint32_t body_write_count;
  bool body_writes_known;
} sv_ast_function_info_t;

enum {
#define SV_AST_CHILD(NAME, name) AST_FIELD_##NAME,
#include "silver/ast_children.h"
  AST_CHILD_COUNT,
  AST_LAST_CHILD = AST_CHILD_COUNT - 1,
#define SV_AST_PAYLOAD(NAME, name, T) AST_FIELD_##NAME,
#include "silver/ast_payloads.h"
  AST_FIELD_COUNT
};

enum {
#define SV_AST_CHILD(NAME, name) AST_##NAME = 1 << AST_FIELD_##NAME,
#include "silver/ast_children.h"
#define SV_AST_PAYLOAD(NAME, name, T) AST_##NAME = 1 << AST_FIELD_##NAME,
#include "silver/ast_payloads.h"
  AST_CHILDREN = (1 << AST_CHILD_COUNT) - 1,
};

typedef struct {
  uint16_t fields;
  uint8_t size;
  bool expression;
  uint8_t offset[AST_FIELD_COUNT];
} sv_ast_layout_t;

typedef struct {
  uint8_t flags;
  uint16_t once;
} sv_ast_write_rule_t;

extern const sv_ast_layout_t sv_ast_layouts[N__COUNT];
extern const sv_ast_write_rule_t sv_ast_write_rules[N__COUNT];

static inline const void *sv_ast_field(const sv_ast_t *node, unsigned field) {
  unsigned offset = sv_ast_layouts[node->type].offset[field];
  return offset ? (const char *)node + offset : NULL;
}

static inline void *sv_ast_field_mut(sv_ast_t *node, unsigned field) {
  unsigned offset = sv_ast_layouts[node->type].offset[field];
  if (!offset) __builtin_trap();
  return (char *)node + offset;
}

#define SV_AST_CHILD(NAME, name)                                                     \
  static inline sv_ast_t *ast_##name(const sv_ast_t *node) {                         \
    sv_ast_t *const *slot = (sv_ast_t *const *)sv_ast_field(node, AST_FIELD_##NAME); \
    return slot ? *slot : NULL;                                                      \
  }                                                                                  \
  static inline void ast_set_##name(sv_ast_t *node, sv_ast_t *child) {               \
    *(sv_ast_t **)sv_ast_field_mut(node, AST_FIELD_##NAME) = child;                  \
  }
#include "silver/ast_children.h"

#define SV_AST_PAYLOAD(NAME, name, T)                                   \
  static inline const T *ast_##name(const sv_ast_t *node) {             \
    static const T absent = {};                                         \
    const T *payload = (const T *)sv_ast_field(node, AST_FIELD_##NAME); \
    return payload ? payload : &absent;                                 \
  }                                                                     \
  static inline T *ast_##name##_mut(sv_ast_t *node) {                   \
    return (T *)sv_ast_field_mut(node, AST_FIELD_##NAME);               \
  }
#include "silver/ast_payloads.h"

static inline const char *ast_str(const sv_ast_t *node) { return ast_text(node)->str; }
static inline uint32_t ast_len(const sv_ast_t *node) { return ast_text(node)->len; }

static inline sv_ast_t *ast_catch_param(const sv_ast_t *node) { return ast_init(node); }
static inline sv_ast_t *ast_catch_body(const sv_ast_t *node) { return ast_update(node); }

static inline void ast_set_catch_param(sv_ast_t *node, sv_ast_t *child) { ast_set_init(node, child); }
static inline void ast_set_catch_body(sv_ast_t *node, sv_ast_t *child) { ast_set_update(node, child); }

static inline int ast_argc(const sv_ast_t *node) { return ast_args(node)->count; }
static inline sv_ast_t *ast_arg(const sv_ast_t *node, int index) { return ast_args(node)->items[index]; }

static inline void ast_set_text(sv_ast_t *node, const char *str, uint32_t len) {
  *ast_text_mut(node) = (sv_ast_text_t){ .str = str, .len = len };
}

static inline void ast_set_aux(sv_ast_t *node, const char *str, uint32_t len) {
  *ast_aux_mut(node) = (sv_ast_text_t){ .str = str, .len = len };
}

void sv_ast_retype(sv_ast_t *node, sv_node_type_t type);
sv_ast_t *sv_ast_new(ant_t *js, sv_node_type_t type);
sv_ast_t *sv_parse_function_parts(ant_t *js, const sv_function_parts_t *parts);
sv_ast_t *sv_parse(ant_t *js, const char *code, ant_offset_t clen, sv_parse_goal_t goal, bool strict);
sv_ast_t *sv_parse_expression(ant_t *js, const char *code, ant_offset_t clen);
sv_ast_t *sv_parse_function_body(ant_t *js, const char *code, ant_offset_t clen, bool strict);

bool sv_ast_can_be_expression_statement(const sv_ast_t *node);
bool sv_ast_list_push(ant_t *js, sv_ast_list_t *list, sv_ast_t *node);

bool ast_is_arguments_length(const sv_ast_t *node);
bool ast_contains_direct_eval(const sv_ast_t *node);
bool ast_references_new_target(const sv_ast_t *node);

bool ast_contains_lexical_new_target(const sv_ast_t *node);
typedef bool (*sv_ast_binding_visitor_t)(const sv_ast_t *binding, void *data);

bool sv_ast_each_nested_binding(const sv_ast_t *pattern, sv_ast_binding_visitor_t visit, void *data);
bool ast_pattern_binds_name(const sv_ast_t *pattern, const char *name, uint32_t len);
bool ast_pattern_binds(const sv_ast_t *node, const char *name);
bool ast_arguments_length_only(const sv_ast_t *node, bool write, bool arrow);
bool ast_mentions_name(const sv_ast_t *node, const char *name, uint32_t len);
bool ast_contains_own_yield(const sv_ast_t *node, const sv_ast_t **out_offender);
bool ast_closure_captures_name(const sv_ast_t *node, const char *name, uint32_t len);
bool ast_contains_direct_suspend(const sv_ast_t *node, const sv_ast_t **out_offender);

static inline bool sv_program_has_syntax(const sv_ast_t *program, uint8_t syntax) {
  return (program->op & syntax) != 0;
}

static inline sv_ast_children_t sv_ast_children(const sv_ast_t *node) {
  return (sv_ast_children_t){
    .children = (const sv_ast_cell_t *)(node + 1),
    .args = (const sv_ast_list_t *)sv_ast_field(node, AST_FIELD_ARGS),
    .pending = (uint16_t)(sv_ast_layouts[node->type].fields & AST_CHILDREN),
  };
}

static inline sv_ast_t *sv_ast_next_child(sv_ast_children_t *it) {
  while (it->pending) {
    it->field = (uint8_t)__builtin_ctz(it->pending);
    it->pending &= it->pending - 1;
    sv_ast_t *child = (it->children++)->node;
    if (child) return child;
  }
  
  it->field = AST_FIELD_ARGS;
  while (it->args && it->arg < it->args->count) {
    sv_ast_t *child = it->args->items[it->arg++];
    if (child) return child;
  }
  
  return NULL;
}

static inline unsigned sv_ast_child_write_flags(const sv_ast_t *node, const sv_ast_children_t *it) {
  const sv_ast_write_rule_t *rule = &sv_ast_write_rules[node->type];
  return rule->once >> it->field & 1 ? 0 : rule->flags;
}

#define SV_AST_FOR_EACH_CHILD(node, child) \
  for (sv_ast_children_t child##_it = sv_ast_children(node); ((child) = sv_ast_next_child(&child##_it));)

static inline bool is_private_name_node(const sv_ast_t *node) {
  return node && node->type == N_IDENT && ast_str(node) && ast_len(node) > 0 && ast_str(node)[0] == '#';
}

static inline bool sv_ast_each_binding(const sv_ast_t *pattern, sv_ast_binding_visitor_t visit, void *data) {
  if (pattern && pattern->type == N_IDENT) return visit(pattern, data);
  return sv_ast_each_nested_binding(pattern, visit, data);
}

static inline bool ast_is_ident(const sv_ast_t *node, const char *name, uint32_t len) {
  return 
    node && node->type == N_IDENT && 
    ast_len(node) == len && memcmp(ast_str(node), name, len) == 0;
}

static inline bool sv_ast_is_match_call(const sv_ast_t *call) {
  const sv_ast_t *callee = ast_left(call);
  return callee && callee->type == N_MEMBER && ast_is_ident(ast_left(callee), "Ant", 3) &&
    ast_is_ident(ast_right(callee), "match", 5) && ast_argc(call) >= 2 && ast_arg(call, 1) && ast_arg(call, 1)->type == N_OBJECT;
}

static inline bool sv_ast_is_proto_key(const sv_ast_t *k) {
  static const char name[] = "__proto__";
  const uint32_t len = sizeof(name) - 1;
  
  if (!k || !ast_str(k) || (k->type != N_STRING && k->type != N_IDENT)) return false;
  if (ast_len(k) == len) return memcmp(ast_str(k), name, len) == 0;
  
  return k->type == N_IDENT && ast_len(k) == len + 2 && (ast_str(k)[0] == '\'' || ast_str(k)[0] == '"') &&
    ast_str(k)[len + 1] == ast_str(k)[0] && memcmp(ast_str(k) + 1, name, len) == 0;
}
