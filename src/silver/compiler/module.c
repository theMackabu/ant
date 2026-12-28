#include "private/codegen.h"

enum {
  IMPORT_BIND_DEFAULT   = 1 << 0,
  IMPORT_BIND_NAMESPACE = 1 << 1,
};

static uint8_t import_spec_binding(sv_ast_t *spec, const char **name, uint32_t *len) {
  *name = NULL;
  *len = 0;
  if (spec->flags & IMPORT_BIND_NAMESPACE) return SV_IMPORT_BIND_NONE;
  if ((spec->flags & IMPORT_BIND_DEFAULT) || !ast_left(spec) || ast_left(spec)->type != N_IDENT)
    return SV_IMPORT_BIND_DEFAULT;
  *name = ast_str(ast_left(spec));
  *len = ast_len(ast_left(spec));
  return SV_IMPORT_BIND_NAMED;
}

void mark_import_binding(sv_compiler_t *c, int idx, sv_ast_t *spec) {
  if (idx < 0) return;
  if (!(c->locals[idx].eval_flags & SV_EVAL_BIND_LEXICAL)) c->eval_scope_shareable = false;
  c->locals[idx].eval_flags |= SV_EVAL_BIND_LEXICAL;
  sv_binding_meta_t *binding = &c->locals[idx].binding;
  binding->import_kind = import_spec_binding(spec, &binding->import_name, &binding->import_name_len);
}

bool module_stmt_is_static_declaration(sv_ast_t *node) {
  if (!node) return false;
  if (node->type == N_IMPORT_DECL) return true;
  return node->type == N_EXPORT && (node->flags & EX_FROM);
}

void compile_module_pause(sv_compiler_t *c, const sv_ast_list_t *list) {
  for (int i = 0; i < list->count; i++) {
    sv_ast_t *node = list->items[i];
    if (node && node->type == N_IMPORT_DECL && ast_argc(node)) compile_import_decl(c, node);
  }
  emit_op(c, OP_MODULE_PAUSE);
  emit_op(c, OP_POP);
}

void compile_module_static_declaration_prologue(sv_compiler_t *c, const sv_ast_list_t *list) {
  for (int i = 0; i < list->count; i++) {
    sv_ast_t *node = list->items[i];
    if (!module_stmt_is_static_declaration(node)) continue;
    compile_stmt(c, node);
  }
}

bool should_emit_module_static_declarations(sv_compiler_t *c, sv_ast_t *body) {
  return c->mode == SV_COMPILE_MODULE &&
    c->enclosing && !c->enclosing->enclosing &&
    body && body->type == N_BLOCK;
}

static void emit_import_sync(sv_compiler_t *c, sv_ast_t *node) {
  if (ast_aux(node)->str) emit_atom_op(c, OP_IMPORT_SYNC_TYPE, ast_aux(node)->str, ast_aux(node)->len);
  else emit_op(c, OP_IMPORT_SYNC);
}

void compile_import_decl(sv_compiler_t *c, sv_ast_t *node) {
  if (!ast_right(node)) return;
  bool repl_top = is_repl_top_level(c);

  compile_expr(c, ast_right(node));
  emit_import_sync(c, node);

  if (ast_argc(node) == 0) {
    emit_op(c, OP_POP);
    return;
  }

  int ns_local = add_local(c, "", 0, false, c->scope_depth);
  emit_put_local(c, ns_local);

  for (int i = 0; i < ast_argc(node); i++) {
    sv_ast_t *spec = ast_arg(node, i);
    if (!spec || spec->type != N_IMPORT_SPEC ||
        !ast_right(spec) || ast_right(spec)->type != N_IDENT)
      continue;

    const char *import_name = NULL;
    uint32_t import_name_len = 0;
    uint8_t import_kind = import_spec_binding(spec, &import_name, &import_name_len);

    emit_get_local(c, ns_local);
    if (repl_top) {
      emit_import_binding_resolve(c, import_kind, import_name, import_name_len);
      emit_atom_op(c, OP_INIT_GLOBAL_LEX, ast_str(ast_right(spec)), ast_len(ast_right(spec)));
    } else {
      int idx = ensure_local_at_depth(c, ast_str(ast_right(spec)), ast_len(ast_right(spec)), true, c->scope_depth);
      emit_put_local(c, idx);
      mark_import_binding(c, idx, spec);
    }
  }
}

void compile_export_emit(sv_compiler_t *c, const char *name, uint32_t len) {
  mark_export_binding(c, name, len);
  int local = resolve_local(c, name, len);
  const sv_export_name_t *exports =
    (local >= 0) ? c->locals[local].binding.exports : NULL;

  emit_get_var(c, name, len);
  if (!exports) {
    emit_atom_op(c, OP_EXPORT, name, len);
    return;
  }

  emit_export_writes_from_stack(c, exports);
}

static bool node_is_function_declaration(const sv_ast_t *node) {
  return node && node->type == N_FUNC && !(node->flags & (FN_ARROW | FN_PAREN));
}

static bool function_is_exported(sv_compiler_t *c, const sv_ast_t *name) {
  int local = resolve_local_at_depth(c, ast_str(name), ast_len(name), c->scope_depth);
  return local >= 0 && c->locals[local].exports_function;
}

void compile_default_function(sv_compiler_t *c, sv_ast_t *node) {
  if (node->type != N_EXPORT || !(node->flags & EX_DEFAULT)) return;
  if (!node_is_function_declaration(ast_left(node)) || ast_str(ast_left(node))) return;
  compile_expr_with_inferred_name(c, ast_left(node), "default", 7);
  emit_atom_op(c, OP_EXPORT, "default", 7);
}

static void defer_export(sv_compiler_t *c, const char *name, uint32_t len) {
  if (c->deferred_export_count >= c->deferred_export_cap) {
    sv_deferred_export_t *exports = Silver_Compiler_Grow(
      c, c->deferred_exports, &c->deferred_export_cap, 
      c->deferred_export_count + 1, 8, sizeof(sv_deferred_export_t));
    if (!exports) return;
    c->deferred_exports = exports;
  }
  c->deferred_exports[c->deferred_export_count++] =
    (sv_deferred_export_t){ .name = name, .len = len };
}

static bool defer_export_binding(const sv_ast_t *binding, void *c) {
  defer_export(c, ast_str(binding), ast_len(binding));
  return true;
}

static void defer_export_pattern(sv_compiler_t *c, sv_ast_t *pat) {
  sv_ast_each_binding(pat, defer_export_binding, c);
}

static bool compile_export_binding(const sv_ast_t *binding, void *c) {
  compile_export_emit(c, ast_str(binding), ast_len(binding));
  return true;
}

static void compile_export_pattern(sv_compiler_t *c, sv_ast_t *pat) {
  sv_ast_each_binding(pat, compile_export_binding, c);
}

static bool export_clause_is_metadata_only(sv_compiler_t *c, sv_ast_t *spec) {
  if (!spec || !ast_left(spec) || ast_left(spec)->type != N_IDENT) return false;
  int local = resolve_local_at_depth(c, ast_str(ast_left(spec)), ast_len(ast_left(spec)), c->scope_depth);
  if (local < 0) return false;
  sv_local_t *loc = &c->locals[local];
  return loc->is_tdz && loc->binding.import_kind == SV_IMPORT_BIND_NONE;
}

static void emit_export_from(sv_compiler_t *c, const char *from, uint32_t len, const sv_ast_t *name) {
  emit_atom_op(c, OP_EXPORT_FROM, from, len);
  emit_u32(c, (uint32_t)add_atom(c, ast_str(name), ast_len(name)));
}

static bool emit_imported_export(sv_compiler_t *c, const sv_ast_t *spec) {
  int local = resolve_local(c, ast_str(ast_left(spec)), ast_len(ast_left(spec)));
  if (local < 0) return false;
  const sv_binding_meta_t *binding = &c->locals[local].binding;
  if (binding->import_kind != SV_IMPORT_BIND_NAMED && binding->import_kind != SV_IMPORT_BIND_DEFAULT) return false;
  bool named = binding->import_kind == SV_IMPORT_BIND_NAMED && binding->import_name;
  emit_get_local(c, local);
  emit_export_from(c, named ? binding->import_name : "default", named ? binding->import_name_len : 7, ast_right(spec));
  return true;
}

void compile_export_decl(sv_compiler_t *c, sv_ast_t *node) {
  if (!node) return;

  if (node->flags & EX_DEFAULT) {
    const sv_ast_t *decl = ast_left(node);
    if (node_is_function_declaration(decl)) {
      if (!ast_str(decl) || function_is_exported(c, decl)) return;
      emit_get_var(c, ast_str(decl), ast_len(decl));
      emit_atom_op(c, OP_EXPORT, "default", 7);
      return;
    }
    if (ast_left(node)) compile_expr_with_inferred_name(c, ast_left(node), "default", 7);
    else emit_op(c, OP_UNDEF);
    emit_atom_op(c, OP_EXPORT, "default", 7);
    return;
  }

  if ((node->flags & EX_DECL) && ast_left(node)) {
    sv_ast_t *decl = ast_left(node);
    if (decl->type == N_VAR) {
      for (int i = 0; i < ast_argc(decl); i++) {
        sv_ast_t *var = ast_arg(decl, i);
        if (!var || var->type != N_VARDECL) continue;
        mark_export_pattern(c, ast_left(var));
      }
      compile_var_decl(c, decl);
      bool is_var = decl->var_kind == SV_VAR_VAR;
      for (int i = 0; i < ast_argc(decl); i++) {
        sv_ast_t *var = ast_arg(decl, i);
        if (!var || var->type != N_VARDECL) continue;
        if (is_var && c->mode == SV_COMPILE_MODULE) defer_export_pattern(c, ast_left(var));
        compile_export_pattern(c, ast_left(var));
      }
      return;
    }

    compile_stmt(c, decl);
    if ((decl->type == N_CLASS || (decl->type == N_FUNC && !function_is_exported(c, decl))) &&
        ast_str(decl) && ast_len(decl) > 0) {
      compile_export_emit(c, ast_str(decl), ast_len(decl));
    }
    return;
  }

  if ((node->flags & EX_STAR) && (node->flags & EX_FROM) && ast_right(node)) {
    compile_expr(c, ast_right(node));
    emit_import_sync(c, node);

    if (node->flags & EX_NAMESPACE) {
      if (ast_argc(node) > 0) {
        sv_ast_t *spec = ast_arg(node, 0);
        if (spec && spec->type == N_IMPORT_SPEC &&
            ast_right(spec) && ast_right(spec)->type == N_IDENT) {
          emit_atom_op(c, OP_EXPORT, ast_str(ast_right(spec)), ast_len(ast_right(spec)));
          return;
        }
      }
      emit_op(c, OP_POP);
      return;
    }

    emit_op(c, OP_EXPORT_ALL);
    return;
  }

  if (!(node->flags & EX_NAMED) || ast_argc(node) == 0) return;

  int ns_local = -1;
  if (node->flags & EX_FROM) {
    if (!ast_right(node)) return;
    compile_expr(c, ast_right(node));
    emit_import_sync(c, node);
    ns_local = add_local(c, "", 0, false, c->scope_depth);
    emit_put_local(c, ns_local);
  }

  for (int i = 0; i < ast_argc(node); i++) {
    sv_ast_t *spec = ast_arg(node, i);
    if (!spec || spec->type != N_IMPORT_SPEC || !ast_left(spec) || !ast_right(spec) ||
        ast_left(spec)->type != N_IDENT || ast_right(spec)->type != N_IDENT)
      continue;

    if (node->flags & EX_FROM) {
      emit_get_local(c, ns_local);
      emit_export_from(c, ast_str(ast_left(spec)), ast_len(ast_left(spec)), ast_right(spec));
    } else {
      if (
        c->mode == SV_COMPILE_MODULE && c->enclosing && !c->enclosing->enclosing &&
        resolve_local(c, ast_str(ast_left(spec)), ast_len(ast_left(spec))) < 0 &&
        resolve_spill(c, ast_str(ast_left(spec)), ast_len(ast_left(spec))) < 0
      ) {
        js_mkerr_typed(c->js, JS_ERR_SYNTAX, "Export '%.*s' is not defined in module", (int)ast_len(ast_left(spec)), ast_str(ast_left(spec)));
        return;
      }
      if (export_clause_is_metadata_only(c, spec) || function_is_exported(c, ast_left(spec)))
        continue;
      if (emit_imported_export(c, spec)) continue;
      emit_get_var(c, ast_str(ast_left(spec)), ast_len(ast_left(spec)));
      emit_atom_op(c, OP_EXPORT, ast_str(ast_right(spec)), ast_len(ast_right(spec)));
    }
  }
}
