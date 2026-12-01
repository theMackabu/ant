#include "parser_internal.h"
#include "shapes.h"

sv_ast_t *parse_arrow_body(sv_parser_t *p, bool is_async) {
  sv_parse_context_t saved = sv_parse_context_save(p);
  p->in_async = is_async;
  p->static_block = false;
  p->in_generator = false;
  p->no_yield = false;
  if (sv_lexer_next(&p->lx) == TOK_LBRACE) p->no_in = false;
  sv_ast_t *body = p->lx.st.tok == TOK_LBRACE ? parse_block(p, true) : parse_assign(p);
  sv_parse_context_restore(p, saved);
  return body;
}

static void arrow_param_bind_names(sv_ast_t *node) {
  if (!node) return;
  switch (node->type) {
    case N_UNDEF:
    case N_GLOBAL_THIS:
      if (ast_str(node)) sv_ast_retype(node, N_IDENT);
      return;
    case N_ASSIGN:
    case N_ASSIGN_PAT:
      arrow_param_bind_names(ast_left(node));
      return;
    case N_SPREAD:
    case N_REST:
    case N_PROPERTY:
      arrow_param_bind_names(ast_right(node));
      return;
    case N_ARRAY:
    case N_OBJECT:
      for (int i = 0; i < ast_argc(node); i++) arrow_param_bind_names(ast_arg(node, i));
      return;
    default:
      return;
  }
}

bool arrow_param_is_name(const sv_ast_t *node) {
  return node && (node->type == N_IDENT || ((node->type == N_UNDEF || node->type == N_GLOBAL_THIS) && ast_str(node)));
}

static bool params_suspend(const sv_ast_t *node) {
  if (!node || node->type == N_FUNC) return false;
  if (node->type == N_YIELD || node->type == N_AWAIT) return true;
  const sv_ast_t *child;
  SV_AST_FOR_EACH_CHILD(node, child) if (params_suspend(child)) return true;
  return false;
}

static void push_arrow_param(sv_parser_t *p, sv_ast_t *fn, sv_ast_t *expr, bool top, bool last) {
  if (expr->type == N_SEQUENCE && (top || !(expr->flags & FN_PAREN))) {
    push_arrow_param(p, fn, ast_left(expr), false, false);
    push_arrow_param(p, fn, ast_right(expr), false, last);
    return;
  }
  
  if (expr->type == N_IDENT && (top || !(expr->flags & FN_PAREN)) && !p->lx.strict && !(fn->flags & FN_ASYNC) && ast_str(expr)[0] != '#') {
    sv_ast_list_push(p->js, ast_args_mut(fn), expr);
    return;
  }
  
  arrow_param_bind_names(expr);
  bool rest = expr->type == N_SPREAD;
  if ((rest && (!last || (expr->flags & FN_REST_COMMA))) || !sv_binding_pattern_ok(p, expr, top)) {
    if (!Ant_Exception_Pending(p->js)) SV_MKERR_TYPED(p->js, JS_ERR_SYNTAX, "Invalid destructuring assignment target");
    return;
  }
  if ((fn->flags & FN_ASYNC) && ast_pattern_binds(expr, "await")) {
    SV_MKERR_TYPED(p->js, JS_ERR_SYNTAX, "Unexpected reserved word");
    return;
  }
  
  if (expr->type == N_ASSIGN && expr->op == TOK_ASSIGN) {
    sv_ast_t *def = mk_plain(N_ASSIGN_PAT);
    ast_set_left(def, ast_left(expr));
    ast_set_right(def, ast_right(expr));
    def->src_off = expr->src_off;
    sv_ast_list_push(p->js, ast_args_mut(fn), def);
    return;
  }
  
  if (rest) {
    sv_ast_t *node = mk_plain(N_REST);
    ast_set_right(node, ast_right(expr));
    node->src_off = expr->src_off;
    sv_ast_list_push(p->js, ast_args_mut(fn), node);
    return;
  }
  
  sv_ast_list_push(p->js, ast_args_mut(fn), expr);
}

void push_arrow_params_from_expr(sv_parser_t *p, sv_ast_t *fn, sv_ast_t *expr) {
  if (!fn || !expr || Ant_Exception_Pending(p->js)) return;
  push_arrow_param(p, fn, expr, !(fn->flags & FN_ASYNC), true);
  if (Ant_Exception_Pending(p->js)) return;
  if ((p->in_generator || sv_await_reserved(p) || (fn->flags & FN_ASYNC)) && params_suspend(expr)) SV_MKERR_TYPED(
    p->js, JS_ERR_SYNTAX, "Yield or await expression not allowed in formal parameter"
  );
}

static bool async_arrow_line_break(sv_parser_t *p) {
  if (!sv_lexer_lookahead_newline(&p->lx)) return false;
  SV_MKERR_TYPED(p->js, JS_ERR_SYNTAX, "Line terminator not allowed before arrow");
  return true;
}

static bool async_params_mention_await(const sv_ast_t *node) {
  if (!node || node->type == N_FUNC || node->type == N_CLASS) return false;
  if (node->type == N_AWAIT) return true;
  if (node->type == N_IDENT) return ast_str(node) && ast_len(node) == 5 && memcmp(ast_str(node), "await", 5) == 0;
  const sv_ast_t *child;
  SV_AST_FOR_EACH_CHILD(node, child)
    if (async_params_mention_await(child)) return true;
  return false;
}

sv_ast_t *try_parse_async_arrow(sv_parser_t *p) {
  uint8_t la = sv_lexer_lookahead(&p->lx);
  uint32_t async_off = (uint32_t)p->lx.st.toff;

  if (la == TOK_LPAREN) {
    sv_lexer_state_t saved;
    sv_lexer_save_state(&p->lx, &saved);
    sv_lexer_next(&p->lx); p->lx.st.consumed = 1;
    if (sv_lexer_next(&p->lx) == TOK_RPAREN) {
      p->lx.st.consumed = 1;
      if (sv_lexer_lookahead(&p->lx) == TOK_ARROW) {
        if (async_arrow_line_break(p)) return mk(N_EMPTY);
        sv_lexer_next(&p->lx); p->lx.st.consumed = 1;
        sv_ast_t *fn = mk(N_FUNC);
        fn->flags = FN_ARROW | FN_ASYNC;
        ast_set_body(fn, parse_arrow_body(p, true));
        fn->src_off = async_off;
        fn->src_end = node_src_end(p, ast_body(fn));
        return finish_arrow(p, fn);
      }
      sv_lexer_restore_state(&p->lx, &saved);
      return NULL;
    }
    sv_lexer_restore_state(&p->lx, &saved);
    sv_lexer_next(&p->lx); p->lx.st.consumed = 1;
    bool saved_no_in = p->no_in;
    p->no_in = false;
    sv_ast_t *expr = parse_paren_list(p, true);
    p->no_in = saved_no_in;
    expect(p, TOK_RPAREN);
    if (sv_lexer_lookahead(&p->lx) == TOK_ARROW) {
      if (async_arrow_line_break(p)) return mk(N_EMPTY);
      if (async_params_mention_await(expr)) {
        SV_MKERR_TYPED(p->js, JS_ERR_SYNTAX, "Illegal await-expression in formal parameters of async function");
        return mk(N_EMPTY);
      }
      sv_lexer_next(&p->lx); p->lx.st.consumed = 1;
      sv_ast_t *fn = mk(N_FUNC);
      fn->flags = FN_ARROW | FN_ASYNC;
      push_arrow_params_from_expr(p, fn, expr);
      ast_set_body(fn, parse_arrow_body(p, true));
      fn->src_off = async_off;
      fn->src_end = node_src_end(p, ast_body(fn));
      return finish_arrow(p, fn);
    }
    sv_lexer_restore_state(&p->lx, &saved);
    return NULL;
  }

  if (ident_tok_here_as(p, la) || la == TOK_AWAIT) {
    sv_lexer_state_t saved;
    sv_lexer_save_state(&p->lx, &saved);
    sv_lexer_next(&p->lx); p->lx.st.consumed = 1;
    sv_ast_t *id = mk_ident_from_tok(p);
    if (sv_lexer_lookahead(&p->lx) == TOK_ARROW && !lookahead_crosses_line_terminator(p)) {
      if (p->lx.st.tok == TOK_AWAIT) {
        SV_MKERR_TYPED(p->js, JS_ERR_SYNTAX, "Unexpected reserved word");
        return id;
      }
      if (sv_reject_binding_name(p, ast_str(id), ast_len(id))) return id;
      sv_ast_retype(id, N_IDENT);
      sv_lexer_next(&p->lx); p->lx.st.consumed = 1;
      sv_ast_t *fn = mk(N_FUNC);
      fn->flags = FN_ARROW | FN_ASYNC;
      sv_ast_list_push(p->js, ast_args_mut(fn), id);
      ast_set_body(fn, parse_arrow_body(p, true));
      fn->src_off = async_off;
      fn->src_end = node_src_end(p, ast_body(fn));
      return finish_arrow(p, fn);
    }
    sv_lexer_restore_state(&p->lx, &saved);
    return NULL;
  }

  return NULL;
}

void parse_formal_params(sv_parser_t *p, sv_ast_t *fn, uint8_t close) {
  while (sv_lexer_next(&p->lx) != close && p->lx.st.tok != TOK_EOF) {
    if (p->lx.st.tok == TOK_REST) {
      p->lx.st.consumed = 1;
      sv_ast_t *rest = mk(N_REST);
      ast_set_right(rest, parse_binding_pattern(p));
      sv_ast_list_push(p->js, ast_args_mut(fn), rest);
      if (sv_lexer_next(&p->lx) != close && !Ant_Exception_Pending(p->js)) sv_parse_unexpected_token(p);
      break;
    }
    sv_ast_t *param = parse_binding_pattern(p);
    if (sv_lexer_next(&p->lx) == TOK_ASSIGN) {
      p->lx.st.consumed = 1;
      sv_ast_t *def = mk(N_ASSIGN_PAT);
      ast_set_left(def, param);
      ast_set_right(def, parse_assign(p));
      param = def;
    }
    sv_ast_list_push(p->js, ast_args_mut(fn), param);
    if (sv_lexer_next(&p->lx) == TOK_COMMA) {
      p->lx.st.consumed = 1;
      if (sv_lexer_next(&p->lx) == close) break;
    } else break;
  }
}

enum {
  SCOPE_ARGUMENTS  = 1 << 0,
  SCOPE_NEW_TARGET = 1 << 1,
  SCOPE_EVAL       = 1 << 2,
  SCOPE_YIELD      = 1 << 3,
};

typedef struct {
  const sv_ast_t *names[ANT_INOBJ_LARGE_SLOTS + 1];
  uint32_t count;
  uint32_t super_calls;
  bool partial;
} this_props_t;

static void this_props_note(this_props_t *props, const sv_ast_t *node) {
  const sv_ast_t *target = ast_left(node);
  if (
    !target || target->type != N_MEMBER || (target->flags & 1) || !ast_left(target) || ast_left(target)->type != N_THIS ||
    !ast_right(target) || !ast_len(ast_right(target)) || is_private_name_node(ast_right(target))
  ) return;
  const sv_ast_t *key = ast_right(target);
  for (uint32_t i = 0; i < props->count; i++)
    if (ast_len(props->names[i]) == ast_len(key) && memcmp(ast_str(props->names[i]), ast_str(key), ast_len(key)) == 0) return;
  props->names[props->count++] = key;
}

typedef struct {
  ant_t *js;
  sv_ast_write_site_t *items;
  uint32_t count, cap;
  bool failed;
} body_writes_t;

static void note_body_write(body_writes_t *writes, const sv_ast_t *node, unsigned flags) {
  if (writes->failed) return;
  if (writes->count == writes->cap) {
    uint32_t cap = writes->cap ? writes->cap * 2 : 4;
    sv_ast_write_site_t *items = cap > writes->cap && SIZE_MAX / cap >= sizeof(*items)
      ? parse_arena_bump(writes->js, sizeof(*items) * cap) : NULL;
    if (!items) {
      writes->failed = true;
      return;
    }
    if (writes->count) memcpy(items, writes->items, sizeof(*items) * writes->count);
    writes->items = items;
    writes->cap = cap;
  }
  writes->items[writes->count++] = (sv_ast_write_site_t){node, flags};
}

static unsigned ast_scope_facts(
  const sv_ast_t *node, unsigned want, bool in_arrow, this_props_t *props, body_writes_t *writes, unsigned write_flags
) {
  if (!node) return 0;
  if (props && props->count > ANT_INOBJ_LARGE_SLOTS) {
    props->partial = true;
    props = NULL;
  }
  if (!want && !props && !writes) return 0;
  unsigned found = 0;

  switch (node->type) {
    case N_IDENT:
      if (!ast_is_ident(node, "arguments", 9)) return 0;
      if (writes) note_body_write(writes, node, write_flags);
      return SCOPE_ARGUMENTS & want;
    case N_NEW_TARGET:
      return SCOPE_NEW_TARGET & want;
    case N_YIELD:
      found |= SCOPE_YIELD;
      break;
    case N_CALL:
      if (ast_is_ident(ast_left(node), "eval", 4)) {
        if (writes) note_body_write(writes, node, write_flags);
        found |= in_arrow ? SCOPE_EVAL | SCOPE_ARGUMENTS : SCOPE_EVAL;
      }
      if (writes && sv_ast_is_match_call(node)) {
        note_body_write(writes, node, write_flags | SV_WRITE_SUBTREE);
        writes = NULL;
      }
      if (ast_is_ident(ast_left(node), "super", 5)) {
        if (in_arrow) found |= SCOPE_NEW_TARGET;
        if (props) props->super_calls++;
      }
      break;
    case N_ASSIGN:
      if (props) this_props_note(props, node);
      if (writes) note_body_write(writes, node, write_flags);
      break;
    case N_FOR_IN: case N_FOR_OF: case N_FOR_AWAIT_OF:
    case N_WITH: case N_UPDATE: case N_VARDECL:
      if (writes && (node->type != N_VARDECL || ast_right(node))) note_body_write(writes, node, write_flags);
      break;
    case N_CLASS:
      if (writes && ast_str(node) && ast_len(node)) note_body_write(writes, node, write_flags);
      if (props) props->partial = true;
      props = NULL;
      break;
    case N_FUNC:
      if (writes) {
        note_body_write(writes, node, write_flags | SV_WRITE_SUBTREE);
        writes = NULL;
      }
      if (!(node->flags & FN_ARROW)) return 0;
      if (!props && !(want & SCOPE_NEW_TARGET) && (node->flags & FN_SCOPE_FACTS)) {
        unsigned cached = node->flags & FN_DIRECT_EVAL ? SCOPE_EVAL | SCOPE_ARGUMENTS : 0;
        if (node->flags & FN_USES_ARGS) cached |= SCOPE_ARGUMENTS;
        return cached & want;
      }
      in_arrow = true;
      want &= ~SCOPE_YIELD;
      break;
    default:
      break;
  }

  found &= want;
  sv_ast_children_t it = sv_ast_children(node);
  for (const sv_ast_t *child; (child = sv_ast_next_child(&it));) {
    if (found == want && !props && !writes) break;
    unsigned flags = writes ? write_flags | sv_ast_child_write_flags(node, &it) : 0;
    found |= ast_scope_facts(child, want & ~found, in_arrow, props, writes, flags);
  }
  
  return found;
}

static constexpr unsigned SCOPE_ALL = SCOPE_ARGUMENTS | SCOPE_NEW_TARGET | SCOPE_EVAL | SCOPE_YIELD;
#define SCOPE_FACTS_FLAGS(facts) \
  (FN_SCOPE_FACTS | ((facts) & SCOPE_EVAL ? FN_DIRECT_EVAL : 0) | ((facts) & SCOPE_YIELD ? FN_OWN_YIELD : 0) | \
  ((facts) & SCOPE_ARGUMENTS ? FN_USES_ARGS : 0))

static unsigned body_facts(ant_t *js, sv_ast_t *fn, unsigned want, this_props_t *props) {
  body_writes_t writes = {.js = js};
  unsigned facts = ast_scope_facts(ast_body(fn), want, false, props, &writes, 0);
  ast_function_mut(fn)->body_writes_known = !writes.failed;
  ast_function_mut(fn)->body_writes = writes.items;
  ast_function_mut(fn)->body_write_count = writes.count;
  return facts;
}

void finish_func(ant_t *js, sv_ast_t *fn) {
  if (fn->flags & FN_ARROW) return;
  this_props_t props = {.count = 0};
  bool counts = !(fn->flags & (FN_GENERATOR | FN_ASYNC));
  
  unsigned body = body_facts(js, fn, SCOPE_ALL, counts ? &props : NULL);
  if (counts) fn->this_props = (uint8_t)props.count;
  if (counts && props.super_calls == 1 && !props.partial) fn->flags |= FN_SOLE_SUPER_CALL;
  
  unsigned params = 0;
  for (int i = 0; i < ast_argc(fn) && params != SCOPE_ALL; i++)
    params |= ast_scope_facts(ast_arg(fn, i), SCOPE_ALL & ~params, false, NULL, NULL, 0);
  unsigned facts = body | params;

  bool length_only = (facts & (SCOPE_ARGUMENTS | SCOPE_EVAL)) == SCOPE_ARGUMENTS && ast_arguments_length_only(ast_body(fn), false, false);
  
  for (int i = 0; length_only && i < ast_argc(fn); i++)
    length_only = ast_arguments_length_only(ast_arg(fn, i), false, false);
  
  if (length_only) fn->flags |= FN_ARGS_LENGTH_ONLY;
  if (facts & (SCOPE_NEW_TARGET | SCOPE_EVAL)) fn->flags |= FN_USES_NEW_TARGET;

  fn->flags |= SCOPE_FACTS_FLAGS(facts);
}

unsigned scope_facts_eval_yield(const sv_ast_list_t *list, unsigned found) {
  const unsigned want = SCOPE_ARGUMENTS | SCOPE_EVAL | SCOPE_YIELD;
  for (int i = 0; list && i < list->count && found != want; i++)
    found |= ast_scope_facts(list->items[i], want & ~found, false, NULL, NULL, 0);
  return SCOPE_FACTS_FLAGS(found);
}

static bool binding_is_unreserved(const sv_ast_t *binding, void *data) {
  return !ast_str(binding) || !is_strict_reserved_name(ast_str(binding), ast_len(binding));
}

static bool pattern_binds_strict_reserved(const sv_ast_t *node) {
  return !sv_ast_each_binding(node, binding_is_unreserved, NULL);
}

static bool body_has_use_strict(sv_parser_t *p, const sv_ast_t *body) {
  if (!body || body->type != N_BLOCK) return false;
  for (int i = 0; i < ast_argc(body); i++) {
    const sv_ast_t *stmt = ast_arg(body, i);
    if (!stmt || stmt->type == N_EMPTY) continue;
    if (stmt->type != N_STRING) return false;
    if (sv_ast_is_use_strict(p->js, stmt)) return true;
  }
  return false;
}

static void check_retroactive_strict_slow(sv_parser_t *p, const sv_ast_t *fn) {
  if (Ant_Exception_Pending(p->js) || !body_has_use_strict(p, ast_body(fn))) return;
  bool reserved = ast_str(fn) && (is_strict_reserved_name(ast_str(fn), ast_len(fn)) || is_eval_or_arguments_name(ast_str(fn), ast_len(fn)));
  for (int i = 0; !reserved && i < ast_argc(fn); i++) reserved = pattern_binds_strict_reserved(ast_arg(fn, i));
  if (reserved) SV_MKERR_TYPED(p->js, JS_ERR_SYNTAX, "Unexpected strict mode reserved word");
}

static inline bool body_starts_with_string(const sv_ast_t *body) {
  if (!body || body->type != N_BLOCK || ast_argc(body) == 0) return false;
  const sv_ast_t *first = ast_arg(body, 0);
  return first && (first->type == N_STRING || first->type == N_EMPTY);
}

static inline void check_retroactive_strict(sv_parser_t *p, const sv_ast_t *fn) {
  if (__builtin_expect(p->lx.strict || !body_starts_with_string(ast_body(fn)), 1)) return;
  check_retroactive_strict_slow(p, fn);
}

sv_ast_t *finish_arrow(sv_parser_t *p, sv_ast_t *fn) {
  check_retroactive_strict(p, fn);
  const unsigned want = SCOPE_ARGUMENTS | SCOPE_EVAL | SCOPE_YIELD;
  unsigned facts = body_facts(p->js, fn, want, NULL);
  fn->flags |= scope_facts_eval_yield(ast_args(fn), facts);
  return fn;
}

static sv_ast_t *parse_func_kind(sv_parser_t *p, bool is_async, bool is_generator, sv_func_kind_t kind) {
  sv_ast_t *fn = mk(N_FUNC);
  if (is_async) fn->flags |= FN_ASYNC;

  if (kind != SV_FUNC_METHOD && sv_lexer_next(&p->lx) == TOK_MUL) {
    p->lx.st.consumed = 1;
    is_generator = true;
  }
  if (is_generator) fn->flags |= FN_GENERATOR;
  if (kind == SV_FUNC_METHOD) fn->flags |= FN_METHOD;

  sv_lexer_next(&p->lx);
  bool named = kind == SV_FUNC_DECLARATION
    ? ident_tok_here(p)
    : kind == SV_FUNC_EXPRESSION && ident_tok_allowed(p, p->lx.st.tok, is_async || p->goal == SV_PARSE_MODULE, is_generator);
  if (named) {
    set_text_from_ident_tok(p, fn);
    if (kind == SV_FUNC_DECLARATION ? sv_reject_binding_name(p, ast_str(fn), ast_len(fn)) : (
      (p->lx.strict && (is_strict_reserved_name(ast_str(fn), ast_len(fn)) || is_eval_or_arguments_name(ast_str(fn), ast_len(fn)))) ||
      (is_generator && ast_len(fn) == 5 && memcmp(ast_str(fn), "yield", 5) == 0) ||
      ((is_async || p->goal == SV_PARSE_MODULE) && ast_len(fn) == 5 && memcmp(ast_str(fn), "await", 5) == 0)
    )) {
      if (!Ant_Exception_Pending(p->js)) SV_MKERR_TYPED(p->js, JS_ERR_SYNTAX, "Unexpected strict mode reserved word");
      return fn;
    }
    p->lx.st.consumed = 1;
  }

  sv_parse_context_t saved = sv_parse_context_save(p);
  p->in_async = is_async;
  p->in_generator = is_generator;
  p->no_in = false;
  p->static_block = false;
  p->class_initializer = false;
  p->no_yield = is_generator;
  
  expect(p, TOK_LPAREN);
  parse_formal_params(p, fn, TOK_RPAREN);
  expect(p, TOK_RPAREN);
  
  p->no_yield = false;
  ast_set_body(fn, parse_block(p, true));
  sv_parse_context_restore(p, saved);

  fn->src_end = (uint32_t)(p->lx.st.toff + p->lx.st.tlen);
  check_retroactive_strict(p, fn);
  finish_func(p->js, fn);
  
  return fn;
}

sv_ast_t *parse_func(sv_parser_t *p, bool is_async) {
  return parse_func_kind(p, is_async, false, SV_FUNC_EXPRESSION);
}

sv_ast_t *parse_func_decl(sv_parser_t *p, bool is_async) {
  return parse_func_kind(p, is_async, false, SV_FUNC_DECLARATION);
}

sv_ast_t *parse_method_func(sv_parser_t *p, bool is_async, bool is_generator) {
  return parse_func_kind(p, is_async, is_generator, SV_FUNC_METHOD);
}
