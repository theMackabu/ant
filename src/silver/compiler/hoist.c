#include "private/codegen.h"

static bool has_global_lexical(const sv_compiler_t *c, const char *name, uint32_t len) {
  for (uint32_t i = 0; i < c->global_lexical_count; i++)
    if (c->global_lexicals[i].len == len && !memcmp(c->global_lexicals[i].str, name, len)) return true;
  return false;
}

static void add_global_lexical(sv_compiler_t *c, const char *name, uint32_t len, bool is_const) {
  if (has_global_lexical(c, name, len)) {
    js_mkerr_typed(c->js, JS_ERR_SYNTAX, "Identifier '%.*s' has already been declared", (int)len, name);
    return;
  }
  
  sv_eval_decl_t *decls = realloc(
    c->global_lexicals, ((size_t)c->global_lexical_count + 1) * sizeof(*decls));
  if (!decls) { js_mkerr(c->js, "out of memory while declaring global lexicals"); return; }
  c->global_lexicals = decls;
  int atom = add_atom(c, name, len);
  if (atom < 0) return;
  c->global_lexicals[c->global_lexical_count++] =
    (sv_eval_decl_t){ .str = c->atoms[atom].str, .len = len, .is_const = is_const };
}

static void decl_names_add(sv_decl_names_t *names, const char *str, uint32_t len, bool is_function) {
  if (!str || !len) return;
  if (names->count == names->cap) {
    int cap = names->cap * 2;
    sv_decl_name_t *items = names->items == names->inline_items
      ? malloc((size_t)cap * sizeof(*items))
      : realloc(names->items, (size_t)cap * sizeof(*items));
    if (!items) return;
    if (names->items == names->inline_items) memcpy(items, names->inline_items, sizeof(names->inline_items));
    names->items = items;
    names->cap = cap;
  }
  names->items[names->count++] = (sv_decl_name_t){ str, len, is_function };
}

static bool collect_binding_name(const sv_ast_t *binding, void *out) {
  decl_names_add(out, ast_str(binding), ast_len(binding), false);
  return true;
}

void collect_pattern_names(sv_ast_t *pat, sv_decl_names_t *out) {
  sv_ast_each_binding(pat, collect_binding_name, out);
}

static void collect_var_names(sv_ast_t *node, sv_decl_names_t *out) {
  if (!node) return;
  switch (node->type) {
    case N_VAR:
      if (node->var_kind == SV_VAR_VAR)
        for (int i = 0; i < ast_argc(node); i++) {
          sv_ast_t *decl = ast_arg(node, i);
          if (decl && decl->type == N_VARDECL) collect_pattern_names(ast_left(decl), out);
        }
      break;
    case N_BLOCK:
      for (int i = 0; i < ast_argc(node); i++) collect_var_names(ast_arg(node, i), out);
      break;
    case N_IF: collect_var_names(ast_left(node), out); collect_var_names(ast_right(node), out); break;
    case N_WHILE: case N_DO_WHILE: case N_LABEL: case N_WITH: collect_var_names(ast_body(node), out); break;
    case N_FOR: collect_var_names(ast_init(node), out); collect_var_names(ast_body(node), out); break;
    case N_FOR_IN: case N_FOR_OF: case N_FOR_AWAIT_OF:
      collect_var_names(ast_left(node), out); collect_var_names(ast_body(node), out); break;
    case N_SWITCH:
      for (int i = 0; i < ast_argc(node); i++) {
        sv_ast_t *cas = ast_arg(node, i);
        for (int j = 0; cas && j < ast_argc(cas); j++) collect_var_names(ast_arg(cas, j), out);
      }
      break;
    case N_TRY:
      collect_var_names(ast_body(node), out);
      collect_var_names(ast_catch_body(node), out);
      collect_var_names(ast_finally_body(node), out);
      break;
    case N_EXPORT: collect_var_names(ast_left(node), out); break;
    default: break;
  }
}

static inline bool is_function_declaration(sv_ast_t *node) {
  return node && node->type == N_FUNC && ast_str(node) && !(node->flags & (FN_ARROW | FN_PAREN));
}

static void collect_lexical_names(const sv_ast_list_t *stmts, bool functions_lexical, sv_decl_names_t *lex, sv_decl_names_t *vars) {
  for (int i = 0; i < stmts->count; i++) {
    sv_ast_t *node = stmts->items[i];
    if (node && node->type == N_EXPORT) node = ast_left(node);
    if (!node) continue;
    
    if (node->type == N_VAR && node->var_kind != SV_VAR_VAR) {
      for (int j = 0; j < ast_argc(node); j++) {
        sv_ast_t *decl = ast_arg(node, j);
        if (decl && decl->type == N_VARDECL) collect_pattern_names(ast_left(decl), lex);
      }
    } else if (node->type == N_CLASS && ast_str(node) && (node->flags & FN_CLASS_DECL)) {
      decl_names_add(lex, ast_str(node), ast_len(node), false);
    } else if (is_function_declaration(node)) {
      decl_names_add(functions_lexical ? lex : vars, ast_str(node), ast_len(node), !(node->flags & (FN_ASYNC | FN_GENERATOR)));
    } else if (node->type == N_IMPORT_DECL) {
      for (int j = 0; j < ast_argc(node); j++) {
        sv_ast_t *spec = ast_arg(node, j);
        if (spec && spec->type == N_IMPORT_SPEC && ast_right(spec) && ast_right(spec)->type == N_IDENT)
          decl_names_add(lex, ast_str(ast_right(spec)), ast_len(ast_right(spec)), false);
      }
    }
  }
}

static uint32_t decl_name_hash(const sv_decl_name_t *name) {
  return sv_compile_ctx_hash_local_name(name->str, name->len);
}

static inline bool decl_name_eq(const sv_decl_name_t *a, const sv_decl_name_t *b) {
  return a->len == b->len && memcmp(a->str, b->str, a->len) == 0;
}

static bool report_redeclaration(sv_compiler_t *c, const sv_decl_name_t *name) {
  js_mkerr_typed(c->js, JS_ERR_SYNTAX, "Identifier '%.*s' has already been declared", (int)name->len, name->str);
  return false;
}

static bool check_scope_declarations(
  sv_compiler_t *c, const sv_decl_names_t *lex,
  const sv_decl_names_t *vars, const sv_decl_names_t *params
) {
  if (lex->count == 0) return true;
  
  uint32_t size = 16;
  while (size < (uint32_t)lex->count * 2) size *= 2;
  int inline_table[64];
  int *table = size <= 64 ? inline_table : malloc(size * sizeof(*table));
  if (!table) return true;
  for (uint32_t i = 0; i < size; i++) table[i] = -1;
  
  bool ok = true;
  for (int i = 0; ok && i < lex->count; i++) {
    uint32_t slot = decl_name_hash(&lex->items[i]) & (size - 1);
    for (; table[slot] >= 0; slot = (slot + 1) & (size - 1)) {
      const sv_decl_name_t *prev = &lex->items[table[slot]];
      if (!decl_name_eq(prev, &lex->items[i])) continue;
      if (!(prev->is_function && lex->items[i].is_function && !c->is_strict)) ok = report_redeclaration(c, &lex->items[i]);
      break;
    }
    if (ok && table[slot] < 0) table[slot] = i;
  }
  
  const sv_decl_names_t *others[2] = { vars, params };
  for (int k = 0; ok && k < 2; k++) for (int i = 0; ok && others[k] && i < others[k]->count; i++) {
    uint32_t slot = decl_name_hash(&others[k]->items[i]) & (size - 1);
    for (; table[slot] >= 0; slot = (slot + 1) & (size - 1))
      if (decl_name_eq(&lex->items[table[slot]], &others[k]->items[i])) { ok = report_redeclaration(c, &others[k]->items[i]); break; }
  }
  
  if (table != inline_table) free(table);
  return ok;
}

static inline void var_bloom_add(uint64_t bloom[4], uint32_t h) {
  bloom[(h >> 6) & 3] |= 1ull << (h & 63);
  bloom[(h >> 14) & 3] |= 1ull << ((h >> 8) & 63);
}

static inline bool var_bloom_may_contain(const uint64_t bloom[4], uint32_t h) {
  return (bloom[(h >> 6) & 3] & (1ull << (h & 63))) && (bloom[(h >> 14) & 3] & (1ull << ((h >> 8) & 63)));
}

void check_statement_list_declarations(
  sv_compiler_t *c, const sv_ast_list_t *stmts, bool functions_lexical,
  const sv_decl_names_t *params, bool function_body
) {
  sv_decl_names_t lex, vars;
  decl_names_init(&lex);
  decl_names_init(&vars);
  collect_lexical_names(stmts, functions_lexical, &lex, &vars);
  
  bool walk_vars = function_body;
  if (!function_body) for (int i = 0; i < lex.count && !walk_vars; i++)
    walk_vars = var_bloom_may_contain(c->var_name_bloom, decl_name_hash(&lex.items[i]));
  
  if (walk_vars) for (int i = 0; i < stmts->count; i++) collect_var_names(stmts->items[i], &vars);
  if (function_body) {
    memset(c->var_name_bloom, 0, sizeof(c->var_name_bloom));
    for (int i = 0; i < vars.count; i++) var_bloom_add(c->var_name_bloom, decl_name_hash(&vars.items[i]));
  }
  
  check_scope_declarations(c, &lex, &vars, params);
  decl_names_free(&lex);
  decl_names_free(&vars);
}

static bool lexical_names_may_be_vars(sv_compiler_t *c, const sv_decl_names_t *lex) {
  for (int i = 0; i < lex->count; i++)
    if (var_bloom_may_contain(c->var_name_bloom, decl_name_hash(&lex->items[i]))) return true;
  return false;
}

void check_switch_declarations(sv_compiler_t *c, sv_ast_t *node) {
  sv_decl_names_t lex, vars;
  decl_names_init(&lex);
  decl_names_init(&vars);
  for (int i = 0; i < ast_argc(node); i++) {
    sv_ast_t *cas = ast_arg(node, i);
    if (cas) collect_lexical_names(ast_args(cas), true, &lex, &vars);
  }
  if (lexical_names_may_be_vars(c, &lex)) for (int i = 0; i < ast_argc(node); i++) {
    sv_ast_t *cas = ast_arg(node, i);
    for (int j = 0; cas && j < ast_argc(cas); j++) collect_var_names(ast_arg(cas, j), &vars);
  }
  check_scope_declarations(c, &lex, &vars, NULL);
  decl_names_free(&lex);
  decl_names_free(&vars);
}

void check_for_head_declarations(sv_compiler_t *c, sv_ast_t *head, sv_ast_t *body) {
  if (!head || head->type != N_VAR || head->var_kind == SV_VAR_VAR) return;
  sv_decl_names_t lex, vars;
  decl_names_init(&lex);
  decl_names_init(&vars);
  for (int i = 0; i < ast_argc(head); i++) {
    sv_ast_t *decl = ast_arg(head, i);
    if (decl && decl->type == N_VARDECL) collect_pattern_names(ast_left(decl), &lex);
  }
  if (lexical_names_may_be_vars(c, &lex)) collect_var_names(body, &vars);
  check_scope_declarations(c, &lex, &vars, NULL);
  decl_names_free(&lex);
  decl_names_free(&vars);
}

void check_catch_declarations(sv_compiler_t *c, sv_ast_t *param, sv_ast_t *body) {
  if (!param || !body || body->type != N_BLOCK) return;
  sv_decl_names_t names, body_lex, body_vars;
  decl_names_init(&names);
  decl_names_init(&body_lex);
  decl_names_init(&body_vars);
  collect_pattern_names(param, &names);
  collect_lexical_names(ast_args(body), true, &body_lex, &body_vars);
  if (param->type != N_IDENT && lexical_names_may_be_vars(c, &names))
    for (int i = 0; i < ast_argc(body); i++) collect_var_names(ast_arg(body, i), &body_vars);
  check_scope_declarations(c, &names, &body_lex, param->type != N_IDENT ? &body_vars : NULL);
  decl_names_free(&names);
  decl_names_free(&body_lex);
  decl_names_free(&body_vars);
}

int split_param_binding(sv_compiler_t *c, int param_local) {
  sv_local_t *param = &c->locals[param_local];
  const char *name = param->name;
  uint32_t len = param->name_len;
  int body_local = add_local(c, name, len, false, 0);
  emit_get_local(c, param_local);
  emit_put_local(c, body_local);
  return body_local;
}

static inline bool has_parameter_arguments(const sv_compiler_t *c) {
  return c->arguments_local >= 0 && c->arguments_local < c->param_bind_end;
}

static inline bool is_parameter_arguments(const sv_compiler_t *c, int local) {
  return local == c->arguments_local && has_parameter_arguments(c);
}

static inline bool names_parameter(sv_compiler_t *c, const char *name, uint32_t len) {
  int local = resolve_local(c, name, len);
  return local >= 0 && local < c->param_bind_end;
}

static void declare_function_var(sv_compiler_t *c, const char *name, uint32_t len) {
  if (__builtin_expect(c->spill_count == 0 && c->local_count - c->param_locals < SV_SPILL_THRESHOLD, 1)) {
    add_local(c, name, len, false, 0);
    return;
  }
  int depth = c->scope_depth;
  c->scope_depth = 0;
  bool spilled = declare_spilled(c, name, len, false, true);
  c->scope_depth = depth;
  if (!spilled) add_local(c, name, len, false, 0);
}

static void hoist_var_pattern(sv_compiler_t *c, sv_ast_t *pat) {
  if (!pat) return;
  switch (pat->type) {
    case N_IDENT: {
      if (is_sloppy_eval(c)) { add_eval_var(c, ast_str(pat), ast_len(pat), false); break; }
      int existing = resolve_local(c, ast_str(pat), ast_len(pat));
      if (existing == -1) declare_function_var(c, ast_str(pat), ast_len(pat));
      else if (c->param_split && existing < c->param_bind_end) split_param_binding(c, existing);
      break;
    }
    case N_ARRAY:
      for (int i = 0; i < ast_argc(pat); i++)
        hoist_var_pattern(c, ast_arg(pat, i));
      break;
    case N_OBJECT:
      for (int i = 0; i < ast_argc(pat); i++) {
        sv_ast_t *prop = ast_arg(pat, i);
        if (!prop) continue;
        if (prop->type == N_PROPERTY)
          hoist_var_pattern(c, ast_right(prop));
        else if (prop->type == N_REST || prop->type == N_SPREAD)
          hoist_var_pattern(c, ast_right(prop));
        mark_char_code_at_binding(c, prop);
      }
      break;
    case N_ASSIGN_PAT:
      hoist_var_pattern(c, ast_left(pat));
      break;
    case N_ASSIGN:
      hoist_var_pattern(c, ast_left(pat));
      break;
    case N_REST: case N_SPREAD:
      hoist_var_pattern(c, ast_right(pat));
      break;
    default:
      break;
  }
}

void hoist_var_decls(sv_compiler_t *c, sv_ast_t *node) {
  if (!node) return;
  switch (node->type) {
    case N_VAR:
      if (node->var_kind == SV_VAR_VAR) {
        for (int i = 0; i < ast_argc(node); i++) {
          sv_ast_t *decl = ast_arg(node, i);
          if (decl->type == N_VARDECL && ast_left(decl))
            hoist_var_pattern(c, ast_left(decl));
        }
      }
      break;
    case N_BLOCK:
      for (int i = 0; i < ast_argc(node); i++)
        hoist_var_decls(c, ast_arg(node, i));
      break;
    case N_IF:
      hoist_var_decls(c, ast_left(node));
      hoist_var_decls(c, ast_right(node));
      break;
    case N_WHILE: case N_DO_WHILE: case N_LABEL: case N_WITH:
      hoist_var_decls(c, ast_body(node));
      break;
    case N_FOR:
      hoist_var_decls(c, ast_init(node));
      hoist_var_decls(c, ast_body(node));
      break;
    case N_FOR_IN: case N_FOR_OF: case N_FOR_AWAIT_OF:
      hoist_var_decls(c, ast_left(node));
      hoist_var_decls(c, ast_body(node));
      break;
    case N_SWITCH:
      for (int i = 0; i < ast_argc(node); i++) {
        sv_ast_t *cas = ast_arg(node, i);
        for (int j = 0; j < ast_argc(cas); j++)
          hoist_var_decls(c, ast_arg(cas, j));
      }
      break;
    case N_TRY:
      hoist_var_decls(c, ast_body(node));
      hoist_var_decls(c, ast_catch_body(node));
      hoist_var_decls(c, ast_finally_body(node));
      break;
    case N_EXPORT:
      hoist_var_decls(c, ast_left(node));
      break;
    default: break;
  }
}

void hoist_lexical_pattern(sv_compiler_t *c, sv_ast_t *pat,
                                  bool is_const) {
  if (!pat) return;

  switch (pat->type) {
    case N_IDENT: {
      if (is_repl_top_level(c)) {
        add_global_lexical(c, ast_str(pat), ast_len(pat), is_const);
        break;
      }
      if (declare_spilled(c, ast_str(pat), ast_len(pat), is_const, false)) break;
      bool shadows_arguments = c->scope_depth == 0 && has_parameter_arguments(c) && resolve_local(c, ast_str(pat), ast_len(pat)) == c->arguments_local;
      int local = shadows_arguments
        ? add_local(c, ast_str(pat), ast_len(pat), is_const, 0)
        : ensure_local_at_depth(c, ast_str(pat), ast_len(pat), is_const, c->scope_depth);
      if (!(c->locals[local].eval_flags & SV_EVAL_BIND_LEXICAL)) c->eval_scope_shareable = false;
      c->locals[local].eval_flags |= SV_EVAL_BIND_LEXICAL;
      break;
    }
    case N_ASSIGN_PAT:
    case N_ASSIGN:
      hoist_lexical_pattern(c, ast_left(pat), is_const);
      break;
    case N_REST:
    case N_SPREAD:
      hoist_lexical_pattern(c, ast_right(pat), is_const);
      break;
    case N_ARRAY:
      for (int i = 0; i < ast_argc(pat); i++)
        hoist_lexical_pattern(c, ast_arg(pat, i), is_const);
      break;
    case N_OBJECT:
      for (int i = 0; i < ast_argc(pat); i++) {
        sv_ast_t *prop = ast_arg(pat, i);
        if (!prop) continue;
        if (prop->type == N_PROPERTY)
          hoist_lexical_pattern(c, ast_right(prop), is_const);
        else if (prop->type == N_REST || prop->type == N_SPREAD)
          hoist_lexical_pattern(c, ast_right(prop), is_const);
        mark_char_code_at_binding(c, prop);
      }
      break;
    default:
      break;
  }
}

void annex_b_collect_funcs(ant_t *js, sv_ast_t *node, sv_ast_list_t *out) {
  if (!node) return;
  if (node->type == N_FUNC && ast_str(node) && !(node->flags & (FN_ARROW | FN_PAREN))) {
    sv_ast_list_push(js, out, node);
    return;
  }
  if (node->type == N_IF) {
    annex_b_collect_funcs(js, ast_left(node), out);
    annex_b_collect_funcs(js, ast_right(node), out);
  } else if (node->type == N_LABEL) annex_b_collect_funcs(js, ast_body(node), out);
}

typedef struct annex_b_scope {
  sv_ast_t *node;
  const struct annex_b_scope *outer;
} annex_b_scope_t;

static bool pattern_binds(const sv_ast_t *pat, const sv_ast_t *name) {
  return ast_pattern_binds_name(pat, ast_str(name), ast_len(name));
}

static bool is_block_func_decl(const sv_ast_t *stmt) {
  return stmt && stmt->type == N_FUNC && ast_str(stmt) && !(stmt->flags & (FN_ARROW | FN_PAREN));
}

static bool statement_declares_lexically(const sv_ast_t *stmt, const sv_ast_t *name) {
  if (!stmt) return false;
  if (stmt->type == N_VAR && stmt->var_kind != SV_VAR_VAR) {
    for (int i = 0; i < ast_argc(stmt); i++) {
      const sv_ast_t *decl = ast_arg(stmt, i);
      if (decl && decl->type == N_VARDECL && pattern_binds(ast_left(decl), name)) return true;
    }
    return false;
  }
  bool named = is_block_func_decl(stmt) || (stmt->type == N_CLASS && ast_str(stmt) && (stmt->flags & FN_CLASS_DECL));
  return named && ast_len(stmt) == ast_len(name) && memcmp(ast_str(stmt), ast_str(name), ast_len(name)) == 0;
}

static bool scope_declares_lexically(const sv_ast_t *scope, const sv_ast_t *name) {
  switch (scope->type) {
    case N_BLOCK:
      for (int i = 0; i < ast_argc(scope); i++)
        if (statement_declares_lexically(ast_arg(scope, i), name)) return true;
      return false;
    case N_SWITCH:
      for (int i = 0; i < ast_argc(scope); i++) {
        const sv_ast_t *cas = ast_arg(scope, i);
        for (int j = 0; cas && j < ast_argc(cas); j++)
          if (statement_declares_lexically(ast_arg(cas, j), name)) return true;
      }
      return false;
    case N_FOR:
      return statement_declares_lexically(ast_init(scope), name);
    case N_FOR_IN: case N_FOR_OF: case N_FOR_AWAIT_OF:
      return statement_declares_lexically(ast_left(scope), name);
    case N_TRY:
      return ast_catch_param(scope) && ast_catch_param(scope)->type != N_IDENT && pattern_binds(ast_catch_param(scope), name);
    default:
      return false;
  }
}

static void annex_b_collect_block_func(sv_compiler_t *c, sv_ast_t *fn, sv_ast_list_t *out, const annex_b_scope_t *enclosing) {
  bool blocked = fn->flags & (FN_ASYNC | FN_GENERATOR);
  for (const annex_b_scope_t *scope = enclosing; scope && !blocked; scope = scope->outer)
    blocked = scope_declares_lexically(scope->node, fn);
  sv_ast_list_push(c->js, blocked ? &c->var_hoist_blocked : out, fn);
}

bool annex_b_var_hoist_blocked(sv_compiler_t *c, const sv_ast_t *fn) {
  for (int i = 0; i < c->var_hoist_blocked.count; i++)
    if (c->var_hoist_blocked.items[i] == fn) return true;
  return false;
}

static void annex_b_collect_block_var_funcs(sv_compiler_t *c, sv_ast_t *node, sv_ast_list_t *out, const annex_b_scope_t *enclosing) {
  if (!node || node->type == N_FUNC || node->type == N_CLASS) return;
  annex_b_scope_t here = { node, enclosing };
  switch (node->type) {
    case N_BLOCK:
      for (int i = 0; i < ast_argc(node); i++) {
        sv_ast_t *stmt = ast_arg(node, i);
        if (is_block_func_decl(stmt)) annex_b_collect_block_func(c, stmt, out, enclosing);
        else annex_b_collect_block_var_funcs(c, stmt, out, &here);
      }
      break;
    case N_SWITCH:
      for (int i = 0; i < ast_argc(node); i++) {
        sv_ast_t *cas = ast_arg(node, i);
        for (int j = 0; cas && j < ast_argc(cas); j++) {
          sv_ast_t *stmt = ast_arg(cas, j);
          if (is_block_func_decl(stmt)) annex_b_collect_block_func(c, stmt, out, enclosing);
          else annex_b_collect_block_var_funcs(c, stmt, out, &here);
        }
      }
      break;
    case N_IF:
      annex_b_collect_block_var_funcs(c, ast_left(node), out, enclosing);
      annex_b_collect_block_var_funcs(c, ast_right(node), out, enclosing);
      break;
    case N_LABEL: case N_WHILE: case N_DO_WHILE: case N_WITH:
      annex_b_collect_block_var_funcs(c, ast_body(node), out, enclosing);
      break;
    case N_FOR: case N_FOR_IN: case N_FOR_OF: case N_FOR_AWAIT_OF:
      annex_b_collect_block_var_funcs(c, ast_body(node), out, &here);
      break;
    case N_TRY:
      annex_b_collect_block_var_funcs(c, ast_body(node), out, enclosing);
      annex_b_collect_block_var_funcs(c, ast_catch_body(node), out, &here);
      annex_b_collect_block_var_funcs(c, ast_finally_body(node), out, enclosing);
      break;
    default:
      break;
  }
}

static void mark_export_binding_as(
  sv_compiler_t *c,
  const char *name, uint32_t len,
  const char *export_name, uint32_t export_name_len
) {
  int local = resolve_local(c, name, len);
  if (local == -1) return;

  sv_export_name_t **slot = &c->locals[local].binding.exports;
  while (*slot) {
    if ((*slot)->len == export_name_len &&
        memcmp((*slot)->name, export_name, export_name_len) == 0)
      return;
    slot = &(*slot)->next;
  }

  sv_export_name_t *node = sv_code_bump(c->js, sizeof(sv_export_name_t));
  if (!node) return;
  node->name = export_name;
  node->len = export_name_len;
  node->next = NULL;
  *slot = node;
}

void mark_export_binding(sv_compiler_t *c, const char *name, uint32_t len) {
  mark_export_binding_as(c, name, len, name, len);
}

static bool mark_export_pattern_binding(const sv_ast_t *binding, void *c) {
  mark_export_binding(c, ast_str(binding), ast_len(binding));
  return true;
}

void mark_export_pattern(sv_compiler_t *c, sv_ast_t *pat) {
  sv_ast_each_binding(pat, mark_export_pattern_binding, c);
}

void hoist_lexical_decls(sv_compiler_t *c, const sv_ast_list_t *stmts) {
  for (int i = 0; i < stmts->count; i++) {
    sv_ast_t *node = stmts->items[i];
    if (!node) continue;
    sv_ast_t *decl_node = (node->type == N_EXPORT) ? ast_left(node) : node;
    if (!decl_node) continue;

    if (decl_node->type == N_VAR && decl_node->var_kind != SV_VAR_VAR) {
      bool is_using =
        decl_node->var_kind == SV_VAR_USING ||
        decl_node->var_kind == SV_VAR_AWAIT_USING;
      bool is_const = decl_node->var_kind == SV_VAR_CONST || is_using;
      if (is_using && is_repl_top_level(c)) continue;
      int lb = c->local_count;
      c->spill_disabled += is_using;
      for (int j = 0; j < ast_argc(decl_node); j++) {
        sv_ast_t *decl = ast_arg(decl_node, j);
        if (!decl || decl->type != N_VARDECL || !ast_left(decl)) continue;
        hoist_lexical_pattern(c, ast_left(decl), is_const);
      }
      c->spill_disabled -= is_using;
      for (int j = lb; j < c->local_count; j++) {
        if (!c->locals[j].name_len) continue;
        c->locals[j].is_tdz = true;
        set_local_inferred_type(c, j, SV_TI_UNKNOWN);
        int slot = j - c->param_locals;
        emit_op(c, OP_SET_LOCAL_UNDEF);
        emit_u16(c, (uint16_t)slot);
      }
      if (node->type == N_EXPORT) for (int j = 0; j < ast_argc(decl_node); j++) {
        sv_ast_t *decl = ast_arg(decl_node, j);
        if (!decl || decl->type != N_VARDECL) continue;
        mark_export_pattern(c, ast_left(decl));
      }
    } else if (decl_node->type == N_IMPORT_DECL) {
      for (int j = 0; j < ast_argc(decl_node); j++) {
        sv_ast_t *spec = ast_arg(decl_node, j);
        if (!spec || spec->type != N_IMPORT_SPEC ||
            !ast_right(spec) || ast_right(spec)->type != N_IDENT)
          continue;
        if (is_repl_top_level(c)) {
          add_global_lexical(c, ast_str(ast_right(spec)), ast_len(ast_right(spec)), true);
          continue;
        }
        int idx = ensure_local_at_depth(c, ast_str(ast_right(spec)), ast_len(ast_right(spec)), true, c->scope_depth);
        mark_import_binding(c, idx, spec);
      }
    } else if (
      decl_node->type == N_CLASS && ast_str(decl_node) &&
      (decl_node->flags & FN_CLASS_DECL) && is_repl_top_level(c)
    ) {
      add_global_lexical(c, ast_str(decl_node), ast_len(decl_node), false);
    } else if (
      decl_node->type == N_CLASS && ast_str(decl_node) &&
      (decl_node->flags & FN_CLASS_DECL)
    ) {
      int lb = c->local_count;
      int class_local = ensure_local_at_depth(c, ast_str(decl_node), ast_len(decl_node), false, c->scope_depth);
      if (!(c->locals[class_local].eval_flags & SV_EVAL_BIND_LEXICAL)) c->eval_scope_shareable = false;
      c->locals[class_local].eval_flags |= SV_EVAL_BIND_LEXICAL;
      if (c->local_count > lb) {
        c->locals[c->local_count - 1].is_tdz = true;
        set_local_inferred_type(c, c->local_count - 1, SV_TI_UNKNOWN);
        int slot = (c->local_count - 1) - c->param_locals;
        emit_op(c, OP_SET_LOCAL_UNDEF);
        emit_u16(c, (uint16_t)slot);
      }
      if (node->type == N_EXPORT) {
        if (node->flags & EX_DEFAULT)
          mark_export_binding_as(c, ast_str(decl_node), ast_len(decl_node), "default", 7);
        else
          mark_export_binding(c, ast_str(decl_node), ast_len(decl_node));
      }
    } else if (decl_node->type == N_FUNC && ast_str(decl_node) && !(decl_node->flags & (FN_ARROW | FN_PAREN))) {
      if (is_sloppy_eval(c) && c->scope_depth == 0)
        add_eval_var(c, ast_str(decl_node), ast_len(decl_node), false);
      else {
        int local = resolve_local(c, ast_str(decl_node), ast_len(decl_node));
        bool split = c->param_split && c->scope_depth == 0 && local >= 0 && local < c->param_bind_end;
        bool declared = local != -1 && c->locals[local].depth == c->scope_depth && !split;
        if (!declared && (split || !declare_spilled(c, ast_str(decl_node), ast_len(decl_node), false, true))) {
          local = add_local(c, ast_str(decl_node), ast_len(decl_node), false, c->scope_depth);
          declared = true;
        }
        if (declared) c->locals[local].eval_flags |= c->scope_depth > 0 ? SV_EVAL_BIND_LEXICAL : 0;
        c->eval_scope_shareable = false;
      }
      if (node->type == N_EXPORT) {
        if (node->flags & EX_DEFAULT)
          mark_export_binding_as(c, ast_str(decl_node), ast_len(decl_node), "default", 7);
        else
          mark_export_binding(c, ast_str(decl_node), ast_len(decl_node));
      }
    }
    if (!c->is_strict && (decl_node->type == N_IF || decl_node->type == N_LABEL)) {
      sv_ast_list_t funcs = {0};
      annex_b_collect_funcs(c->js, decl_node, &funcs);
      for (int j = 0; j < funcs.count; j++) {
        sv_ast_t *fn = funcs.items[j];
        if (is_sloppy_eval(c) && c->scope_depth == 0) add_eval_var(c, ast_str(fn), ast_len(fn), true);
        else if (resolve_local(c, ast_str(fn), ast_len(fn)) == -1)
          add_local(c, ast_str(fn), ast_len(fn), false, c->scope_depth);
      }
    }
    if (!c->is_strict && c->scope_depth == 0) {
      sv_ast_list_t funcs = {0};
      annex_b_collect_block_var_funcs(c, decl_node, &funcs, NULL);
      for (int j = 0; j < funcs.count; j++) {
        sv_ast_t *fn = funcs.items[j];
        if (is_sloppy_eval(c)) add_eval_var(c, ast_str(fn), ast_len(fn), true);
        else {
          int existing = resolve_local_at_depth(c, ast_str(fn), ast_len(fn), 0);
          if (is_parameter_arguments(c, existing)) {
            if (c->param_split) split_param_binding(c, existing);
          } else if (existing == -1 && !names_parameter(c, ast_str(fn), ast_len(fn))) add_local(c, ast_str(fn), ast_len(fn), false, 0);
        }
      }
    }
  }

  if (is_sloppy_eval(c) && c->scope_depth == 0) {
    for (uint32_t i = 0; i < c->eval_var_count;) {
      sv_eval_decl_t *decl = &c->eval_vars[i];
      int local = resolve_local_at_depth(c, decl->str, decl->len, 0);
      bool lexical = has_global_lexical(c, decl->str, decl->len) ||
        (local >= 0 && (c->locals[local].eval_flags & SV_EVAL_BIND_LEXICAL));
      if (!lexical) { i++; continue; }
      if (!decl->annex_b) {
        js_mkerr_typed(c->js, JS_ERR_SYNTAX, "Identifier '%.*s' has already been declared",
          (int)decl->len, decl->str);
        return;
      }
      memmove(decl, decl + 1, (--c->eval_var_count - i) * sizeof(*decl));
      c->eval_var_index_cap = 0;
    }
  }

  for (int i = 0; i < stmts->count; i++) {
    sv_ast_t *node = stmts->items[i];
    if (!node || node->type != N_EXPORT) continue;

    if ((node->flags & EX_DECL) && ast_left(node) && ast_left(node)->type == N_VAR) {
      for (int j = 0; j < ast_argc(ast_left(node)); j++) {
        sv_ast_t *decl = ast_arg(ast_left(node), j);
        if (!decl || decl->type != N_VARDECL) continue;
        mark_export_pattern(c, ast_left(decl));
      }
      continue;
    }

    if (!(node->flags & EX_NAMED) || (node->flags & (EX_FROM | EX_DECL | EX_DEFAULT | EX_STAR)))
      continue;
    for (int j = 0; j < ast_argc(node); j++) {
      sv_ast_t *spec = ast_arg(node, j);
      if (!spec || spec->type != N_IMPORT_SPEC || !ast_left(spec) || !ast_right(spec) ||
          ast_left(spec)->type != N_IDENT || ast_right(spec)->type != N_IDENT)
        continue;
      mark_export_binding_as(
        c, ast_str(ast_left(spec)), ast_len(ast_left(spec)),
        ast_str(ast_right(spec)), ast_len(ast_right(spec)));
    }
  }
}

void emit_closure(sv_compiler_t *c, int index) {
  if (index < 0) return;
  sv_func_t *child = (sv_func_t *)vptr(c->constants[index]);
  uint32_t scope = 0;
  if (child->needs_eval_env && !capture_dynamic_eval_scope(c, &scope)) return;
  sv_op_t op = child->needs_eval_env ? OP_CLOSURE_EVAL
    : c->args_mapped ? OP_CLOSURE_ARGS : OP_CLOSURE;
  emit_op(c, op);
  emit_u32(c, (uint32_t)index);
  if (child->needs_eval_env) emit_u32(c, scope);
}

int annex_b_var_local(sv_compiler_t *c, sv_ast_t *node) {
  if (is_sloppy_eval(c)) return -1;
  int local = resolve_local_at_depth(c, ast_str(node), ast_len(node), 0);
  if (local < 0 || (c->locals[local].eval_flags & SV_EVAL_BIND_LEXICAL)) return -1;
  if (local < c->param_bind_end && local != c->arguments_local) return -1;
  return local;
}

void hoist_one_func(sv_compiler_t *c, sv_ast_t *node, bool annex_b_update_var) {
  sv_func_t *fn = compile_function_body(c, node, SV_COMPILE_SCRIPT);
  if (!fn) return;
  int idx = add_constant(c, mkref(kTypeFunctionInfo, fn));
  emit_closure(c, idx);
  emit_set_function_name(c, ast_str(node), ast_len(node));
  if (annex_b_var_hoist_blocked(c, node)) annex_b_update_var = false;
  int annex_var = annex_b_update_var ? annex_b_var_local(c, node) : -1;
  bool eval_annex_var = annex_b_update_var && is_sloppy_eval(c) && find_eval_var(c, ast_str(node), ast_len(node)) >= 0;
  if (annex_var >= 0 || eval_annex_var) emit_op(c, OP_DUP);
  if (is_sloppy_eval(c) && c->scope_depth == 0) {
    bool declared = find_eval_var(c, ast_str(node), ast_len(node)) >= 0;
    if (declared) emit_atom_op(c, OP_PUT_EVAL_FUNCTION, ast_str(node), ast_len(node));
    else emit_op(c, OP_POP);
  } else {
    int local = resolve_local(c, ast_str(node), ast_len(node));
    int spill = resolve_spill(c, ast_str(node), ast_len(node));
    if (spill >= 0 && (local < 0 || c->locals[local].depth < c->spills[spill].depth)) emit_spill_define(c, spill);
    else {
      if (local >= 0 && c->locals[local].binding.exports) {
        c->locals[local].exports_function = true;
        emit_op(c, OP_DUP);
        emit_export_writes_from_stack(c, c->locals[local].binding.exports);
      }
      emit_put_local(c, local);
    }
  }
  if (annex_var >= 0) emit_put_local(c, annex_var);
  if (eval_annex_var) emit_atom_op(c, OP_PUT_EVAL_FUNCTION, ast_str(node), ast_len(node));
}

void hoist_func_decls(sv_compiler_t *c, const sv_ast_list_t *stmts) {
  for (int i = 0; i < stmts->count; i++) {
    sv_ast_t *node = stmts->items[i];
    if (node && node->type == N_EXPORT && ast_left(node)) {
      compile_default_function(c, node);
      node = ast_left(node);
    }
    if (!node) continue;
    if (node->type == N_FUNC && ast_str(node) && !(node->flags & (FN_ARROW | FN_PAREN))) {
      hoist_one_func(c, node, !c->is_strict && c->scope_depth > 0);
    }
    if (!c->is_strict && (node->type == N_IF || node->type == N_LABEL)) {
      sv_ast_list_t funcs = {0};
      annex_b_collect_funcs(c->js, node, &funcs);
      for (int j = 0; j < funcs.count; j++)
        hoist_one_func(c, funcs.items[j], false);
    }
  }
}
