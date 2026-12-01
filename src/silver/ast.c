#include "silver/ast.h"
#include "runtime.h"

static constexpr size_t AST_CELL = 8;
static constexpr unsigned AST_WIDE = 0

#define SV_AST_PAYLOAD(NAME, name, T) | (sizeof(T) > AST_CELL ? AST_##NAME : 0)
#include "silver/ast_payloads.h"
;

#define SV_AST_PAYLOAD(NAME, name, T) \
  static_assert(sizeof(T) <= 2 * AST_CELL && alignof(T) <= AST_CELL, "AST " #name " payload takes one or two cells");
#include "silver/ast_payloads.h"

static_assert(sizeof(sv_ast_t) % AST_CELL == 0 && sizeof(sv_ast_cell_t) == AST_CELL, "AST nodes are a header followed by cells");
static_assert(AST_FIELD_COUNT == 12, "LAYOUT lists one offset per field");

#define CELLS(set) (__builtin_popcount(set) + __builtin_popcount((set) & AST_WIDE))
#define OFFSET(fields, field) (sizeof(sv_ast_t) + AST_CELL * CELLS((fields) & ((1u << (field)) - 1)))
#define AT(fields, field) ((fields) >> (field) & 1 ? OFFSET(fields, field) : 0)

#define LAYOUT(is_expression, mask) {                                               \
  .fields = (mask),                                                                 \
  .size = OFFSET(mask, AST_FIELD_COUNT),                                            \
  .expression = (is_expression),                                                    \
  .offset = {                                                                       \
    AT(mask, 0), AT(mask, 1), AT(mask, 2), AT(mask, 3), AT(mask, 4), AT(mask, 5),   \
    AT(mask, 6), AT(mask, 7), AT(mask, 8), AT(mask, 9), AT(mask, 10), AT(mask, 11), \
  },                                                                                \
}

const sv_ast_layout_t sv_ast_layouts[N__COUNT] = {
#define SV_AST_NODE(NAME, expression, fields) [N_##NAME] = LAYOUT(expression, fields),
#include "silver/ast_nodes.h"
};

#undef LAYOUT
#undef AT
#undef OFFSET
#undef CELLS

const sv_ast_write_rule_t sv_ast_write_rules[N__COUNT] = {
  [N_FUNC]         = { .flags = SV_WRITE_REPEATED | SV_WRITE_NESTED },
  [N_CLASS]        = { .flags = SV_WRITE_REPEATED | SV_WRITE_NESTED },
  [N_METHOD]       = { .flags = SV_WRITE_REPEATED | SV_WRITE_NESTED },
  [N_STATIC_BLOCK] = { .flags = SV_WRITE_REPEATED | SV_WRITE_NESTED },
  [N_WHILE]        = { .flags = SV_WRITE_REPEATED },
  [N_DO_WHILE]     = { .flags = SV_WRITE_REPEATED },
  [N_FOR]          = { .flags = SV_WRITE_REPEATED, .once = AST_INIT },
  [N_FOR_IN]       = { .flags = SV_WRITE_REPEATED, .once = AST_RIGHT },
  [N_FOR_OF]       = { .flags = SV_WRITE_REPEATED, .once = AST_RIGHT },
  [N_FOR_AWAIT_OF] = { .flags = SV_WRITE_REPEATED, .once = AST_RIGHT },
};

sv_ast_t *sv_ast_new(ant_t *js, sv_node_type_t type) {
  size_t size = sv_ast_layouts[type].size;
  sv_ast_t *n = parse_arena_bump(js, size);
  if (!n) return NULL;
  
  memset(n, 0, size);
  n->type = type;
  
  return n;
}

void sv_ast_retype(sv_ast_t *node, sv_node_type_t type) {
  const sv_ast_layout_t *from = &sv_ast_layouts[node->type], *to = &sv_ast_layouts[type];
  if (to->size > from->size) __builtin_trap();
  
  for (unsigned field = 0; field < AST_FIELD_COUNT; field++)
    if (to->offset[field] && to->offset[field] != from->offset[field]) __builtin_trap();
  
  node->type = type;
}

bool sv_ast_list_push(ant_t *js, sv_ast_list_t *list, sv_ast_t *node) {
  if (list->count >= list->cap) {
    int new_cap = list->cap ? list->cap * 2 : 4;
    sv_ast_t **new_items = parse_arena_bump(js, (size_t)new_cap * sizeof(sv_ast_t *));
    if (!new_items) return false;
    
    if (list->items)
      memcpy(new_items, list->items, (size_t)list->count * sizeof(sv_ast_t *));
    
    list->items = new_items;
    list->cap = new_cap;
  }
  
  list->items[list->count++] = node;
  return true;
}

bool sv_ast_can_be_expression_statement(const sv_ast_t *node) {
  if (!node) return false;
  if ((node->type == N_FUNC || node->type == N_CLASS) && (node->flags & FN_PAREN)) return true;
  if (node->type == N_FUNC) return !(ast_str(node) && !(node->flags & FN_ARROW));
  return node->type < N__COUNT && sv_ast_layouts[node->type].expression;
}

bool sv_ast_each_nested_binding(const sv_ast_t *pattern, sv_ast_binding_visitor_t visit, void *data) {
  if (!pattern) return true;
  switch (pattern->type) {
    case N_IDENT: return visit(pattern, data);
    case N_ASSIGN: case N_ASSIGN_PAT: return sv_ast_each_binding(ast_left(pattern), visit, data);
    case N_REST: case N_SPREAD: case N_PROPERTY: return sv_ast_each_binding(ast_right(pattern), visit, data);

    case N_ARRAY: case N_OBJECT:
      for (int i = 0; i < ast_argc(pattern); i++)
        if (!sv_ast_each_binding(ast_arg(pattern, i), visit, data)) return false;
      return true;
    default: return true;
  }
}

static bool binding_has_other_name(const sv_ast_t *binding, void *data) {
  const sv_ast_text_t *name = data;
  return ast_len(binding) != name->len || memcmp(ast_str(binding), name->str, name->len) != 0;
}

bool ast_pattern_binds_name(const sv_ast_t *pattern, const char *name, uint32_t len) {
  sv_ast_text_t wanted = { .str = name, .len = len };
  return !sv_ast_each_binding(pattern, binding_has_other_name, &wanted);
}

bool ast_pattern_binds(const sv_ast_t *node, const char *name) {
  return ast_pattern_binds_name(node, name, (uint32_t)strlen(name));
}

bool ast_is_arguments_length(const sv_ast_t *node) {
  return
    node && node->type == N_MEMBER && !(node->flags & 1) &&
    ast_is_ident(ast_left(node), "arguments", 9) &&
    ast_is_ident(ast_right(node), "length", 6);
}

bool ast_arguments_length_only(const sv_ast_t *node, bool write, bool arrow) {
  if (!node) return true;

  switch (node->type) {
    case N_IDENT: return !ast_is_ident(node, "arguments", 9);
    case N_WITH:  return false;
    
    case N_FUNC:
    case N_CLASS:
      if (ast_str(node) && ast_len(node) == 9 && memcmp(ast_str(node), "arguments", 9) == 0) return false;
      if (node->type == N_FUNC && !(node->flags & FN_ARROW)) return true;
      if (node->flags & FN_ARROW) arrow = true;
      break;
      
    case N_CALL:
      if (ast_is_ident(ast_left(node), "eval", 4)) return false;
      break;
      
    case N_MEMBER:
      if (ast_is_arguments_length(node)) return !write && !arrow;
      return
        ast_arguments_length_only(ast_left(node), false, arrow) &&
        (!(node->flags & 1) || ast_arguments_length_only(ast_right(node), false, arrow));
      
    case N_ASSIGN:
      return
        ast_arguments_length_only(ast_left(node), true, arrow) &&
        ast_arguments_length_only(ast_right(node), false, arrow);
      
    case N_FOR_IN:
    case N_FOR_OF:
    case N_FOR_AWAIT_OF:
      return
        ast_arguments_length_only(ast_left(node), true, arrow) &&
        ast_arguments_length_only(ast_right(node), write, arrow) &&
        ast_arguments_length_only(ast_body(node), write, arrow);
      
    case N_UPDATE:
    case N_DELETE:
      write = true;
      break;
      
    default: break;
  }

  const sv_ast_t *child;
  SV_AST_FOR_EACH_CHILD(node, child)
    if (!ast_arguments_length_only(child, write, arrow)) return false;

  return true;
}

bool ast_contains_direct_suspend(const sv_ast_t *node, const sv_ast_t **out_offender) {
  if (!node) return false;

  if (node->type == N_AWAIT || node->type == N_YIELD || node->type == N_FOR_AWAIT_OF) {
    if (out_offender) *out_offender = node;
    return true;
  }

  if (node->type == N_FUNC) {
    bool plain_arrow = (node->flags & FN_ARROW) && !(node->flags & FN_ASYNC);
    if (!plain_arrow) return false;
  }

  const sv_ast_t *child;
  SV_AST_FOR_EACH_CHILD(node, child)
    if (ast_contains_direct_suspend(child, out_offender)) return true;

  return false;
}

bool ast_contains_own_yield(const sv_ast_t *node, const sv_ast_t **out_offender) {
  if (!node) return false;

  if (node->type == N_YIELD) {
    if (out_offender) *out_offender = node;
    return true;
  }

  if (node->type == N_FUNC) return false;
  const sv_ast_t *child;
  SV_AST_FOR_EACH_CHILD(node, child)
    if (ast_contains_own_yield(child, out_offender)) return true;

  return false;
}

bool ast_contains_lexical_new_target(const sv_ast_t *node) {
  if (!node) return false;
  if (node->type == N_NEW_TARGET) return true;
  if (node->type == N_FUNC && !(node->flags & FN_ARROW)) return false;
  
  if (node->type == N_CLASS) {
    if (ast_contains_lexical_new_target(ast_left(node))) return true;
    for (int i = 0; i < ast_argc(node); i++) {
      const sv_ast_t *member = ast_arg(node, i);
      if (
        member->type == N_METHOD && (member->flags & FN_COMPUTED) && 
        ast_contains_lexical_new_target(ast_left(member))
      ) return true;
    }
    return false;
  }
  
  const sv_ast_t *child;
  SV_AST_FOR_EACH_CHILD(node, child)
    if (ast_contains_lexical_new_target(child)) return true;
  
  return false;
}

bool ast_contains_direct_eval(const sv_ast_t *node) {
  if (!node || (node->type == N_FUNC && !(node->flags & FN_ARROW))) return false;
  
  if (
    node->type == N_CALL && ast_left(node) && ast_left(node)->type == N_IDENT &&
    ast_len(ast_left(node)) == 4 && memcmp(ast_str(ast_left(node)), "eval", 4) == 0
  ) return true;

  const sv_ast_t *child;
  SV_AST_FOR_EACH_CHILD(node, child)
    if (ast_contains_direct_eval(child)) return true;
  
  return false;
}

static bool ast_closure_captures_name_impl(
  const sv_ast_t *node, const char *name, uint32_t len, bool in_closure
) {
  if (!node) return false;
  switch (node->type) {
    case N_FUNC: case N_CLASS: case N_METHOD: case N_STATIC_BLOCK:
      in_closure = true;
      break;
    case N_IDENT:
      if (in_closure && ast_len(node) == len && memcmp(ast_str(node), name, len) == 0) return true;
      break;
    default: break;
  }
  if (
    node->type == N_CALL && ast_left(node) && ast_left(node)->type == N_IDENT &&
    ast_len(ast_left(node)) == 4 && memcmp(ast_str(ast_left(node)), "eval", 4) == 0
  ) return true;

  const sv_ast_t *child;
  SV_AST_FOR_EACH_CHILD(node, child)
    if (ast_closure_captures_name_impl(child, name, len, in_closure)) return true;

  return false;
}

bool ast_closure_captures_name(const sv_ast_t *node, const char *name, uint32_t len) {
  return ast_closure_captures_name_impl(node, name, len, false);
}

bool ast_mentions_name(const sv_ast_t *node, const char *name, uint32_t len) {
  return ast_closure_captures_name_impl(node, name, len, true);
}

static bool ast_references_new_target_impl(const sv_ast_t *node, bool in_arrow) {
  if (!node) return false;
  if (node->type == N_NEW_TARGET) return true;
  if (node->type == N_FUNC && !(node->flags & FN_ARROW)) return false;

  bool lexical_arrow = in_arrow || (node->type == N_FUNC && (node->flags & FN_ARROW));
  
  if (
    lexical_arrow && node->type == N_CALL &&
    ast_left(node) && ast_left(node)->type == N_IDENT &&
    ast_len(ast_left(node)) == 5 && memcmp(ast_str(ast_left(node)), "super", 5) == 0
  ) return true;

  const sv_ast_t *child;
  SV_AST_FOR_EACH_CHILD(node, child)
    if (ast_references_new_target_impl(child, lexical_arrow)) return true;
    
  return false;
}

bool ast_references_new_target(const sv_ast_t *node) {
  return ast_references_new_target_impl(node, false);
}
