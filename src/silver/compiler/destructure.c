#include "private/codegen.h"

static void emit_build_object_rest(sv_compiler_t *c, sv_ast_t *pat, int rest_idx, const int *key_locals) {
  emit_op(c, OP_DUP);
  emit_op(c, OP_OBJECT);
  emit_op(c, OP_SWAP);
  
  int named = 0;
  for (int j = 0; j < rest_idx; j++) {
    sv_ast_t *prev = ast_arg(pat, j);
    if (prev && prev->type == N_PROPERTY && ast_left(prev)) named++;
  }
  
  if (named > UINT16_MAX) {
    js_mkerr_typed(c->js, JS_ERR_SYNTAX, "too many properties before the rest element");
    rest_idx = 0;
  }
  
  uint16_t excluded = 0;
  for (int j = 0; j < rest_idx; j++) {
    sv_ast_t *prev = ast_arg(pat, j);
    if (!prev || prev->type != N_PROPERTY || !ast_left(prev)) continue;
    
    if (prev->flags & FN_COMPUTED) emit_get_local(c, key_locals[j]);
    else compile_static_property_key(c, ast_left(prev));
    excluded++;
  }
  
  emit_op(c, OP_COPY_DATA_PROPS);
  emit_u16(c, excluded);
  emit_op(c, OP_POP);
}

static void emit_require_destructurable(sv_compiler_t *c) {
  static const char undef_msg[] = "Cannot destructure 'undefined' as it is undefined.";
  static const char null_msg[] = "Cannot destructure 'null' as it is null.";
  
  int ok = emit_jump(c, OP_JMP_NOT_NULLISH);
  emit_op(c, OP_DUP);
  emit_op(c, OP_IS_UNDEF);
  
  int is_null = emit_jump(c, OP_JMP_FALSE);
  emit_throw_type_error(c, undef_msg, sizeof(undef_msg) - 1);
  
  patch_jump(c, is_null);
  emit_throw_type_error(c, null_msg, sizeof(null_msg) - 1);
  patch_jump(c, ok);
}

static bool destructure_key_needs_coercion(sv_compiler_t *c, sv_ast_t *key) {
  switch (infer_expr_type(c, key)) {
    case SV_TI_NUM:
    case SV_TI_STR:
    case SV_TI_BOOL:
    case SV_TI_NULL:
    case SV_TI_UNDEF: return false;
    default:          return true;
  }
}

bool is_destructure_pattern_node(sv_ast_t *node) {
  return node && (node->type == N_ARRAY || node->type == N_OBJECT);
}

static sv_lhs_ref_t compile_destructure_ref(
  sv_compiler_t *c, sv_ast_t *target, sv_destructure_mode_t mode, bool pinned
) {
  if (mode != DESTRUCTURE_ASSIGN) return (sv_lhs_ref_t){ -1, -1, false };
  return compile_lhs_ref(c, target, pinned);
}

static void compile_destructure_store(sv_compiler_t *c, sv_ast_t *target, sv_destructure_mode_t mode, sv_var_kind_t kind, sv_lhs_ref_t ref) {
  if (!target) return;

  if (ref.active) {
    compile_lhs_ref_set(c, target, ref);
    return;
  }

  if (mode == DESTRUCTURE_ASSIGN) {
    compile_lhs_set(c, target, false);
    return;
  }

  if (target->type == N_IDENT) {
    if ((kind == SV_VAR_LET || kind == SV_VAR_CONST) && is_repl_top_level(c)) {
      emit_atom_op(c, OP_INIT_GLOBAL_LEX, ast_str(target), ast_len(target));
      return;
    }
    bool is_const = (
      kind == SV_VAR_CONST ||
      kind == SV_VAR_USING ||
      kind == SV_VAR_AWAIT_USING
    );
    int spill = resolve_spill(c, ast_str(target), ast_len(target));
    if (spill >= 0 && (kind == SV_VAR_VAR ? resolve_local(c, ast_str(target), ast_len(target)) == -1 : c->spills[spill].depth == c->scope_depth)) {
      emit_spill_define(c, spill);
      return;
    }
    int idx = ensure_local_at_depth(c, ast_str(target), ast_len(target), is_const, c->scope_depth);
    if (kind != SV_VAR_VAR) {
      if (!(c->locals[idx].eval_flags & SV_EVAL_BIND_LEXICAL)) c->eval_scope_shareable = false;
      c->locals[idx].eval_flags |= SV_EVAL_BIND_LEXICAL;
    }
    emit_put_local(c, idx);
    c->locals[idx].is_tdz = false;
    set_local_inferred_type(c, idx, SV_TI_UNKNOWN);
    emit_local_export_writes(c, idx);
    return;
  }

  if (is_destructure_pattern_node(target)) {
    compile_destructure_pattern(c, target, false, true, mode, kind);
    return;
  }

  compile_lhs_set(c, target, false);
}

void compile_destructure_pattern(
  sv_compiler_t *c, sv_ast_t *pat,
  bool keep, bool consume_source,
  sv_destructure_mode_t mode,
  sv_var_kind_t kind
) {
  if (!pat) return;
  if (keep) emit_op(c, OP_DUP);

  if (pat->type == N_ARRAY) {
    if (!consume_source && !keep) emit_op(c, OP_DUP);
    emit_op(c, OP_DESTRUCTURE_INIT);
    
    int err_local = add_local(c, "", 0, false, c->scope_depth);
    int try_jump = emit_jump(c, OP_TRY_PUSH);
    c->try_depth++;
    
    for (int i = 0; i < ast_argc(pat); i++) {
      sv_ast_t *elem = ast_arg(pat, i);
      if (!elem || elem->type == N_EMPTY) {
        emit_op(c, OP_DESTRUCTURE_NEXT);
        emit_op(c, OP_POP);
        continue;
      }
      
      if (elem->type == N_REST || elem->type == N_SPREAD) {
        sv_lhs_ref_t ref = compile_destructure_ref(c, ast_right(elem), mode, false);
        emit_op(c, OP_DESTRUCTURE_REST);
        compile_destructure_store(c, ast_right(elem), mode, kind, ref);
        continue;
      }
      
      sv_ast_t *target = elem;
      sv_ast_t *default_val = NULL;
      if (elem->type == N_ASSIGN_PAT ||
          (elem->type == N_ASSIGN && elem->op == TOK_ASSIGN)) {
        target = ast_left(elem);
        default_val = ast_right(elem);
      }
      
      sv_lhs_ref_t ref = compile_destructure_ref(c, target, mode, default_val != NULL);
      emit_op(c, OP_DESTRUCTURE_NEXT);
      
      if (default_val) {
        emit_op(c, OP_DUP);
        emit_op(c, OP_IS_UNDEF);
        int skip = emit_jump(c, OP_JMP_FALSE);
        emit_op(c, OP_POP);
        if (target && target->type == N_IDENT) compile_expr_with_inferred_name(c, default_val, ast_str(target), ast_len(target));
        else compile_expr(c, default_val);
        patch_jump(c, skip);
      }
      
      compile_destructure_store(c, target, mode, kind, ref);
    }

    emit_op(c, OP_TRY_POP);
    emit_op(c, OP_DESTRUCTURE_CLOSE);
    emit(c, 0);
    int end_jump = emit_jump(c, OP_JMP);

    patch_jump(c, try_jump);
    int catch_tag = emit_jump(c, c->is_generator ? OP_CATCH_CLEANUP : OP_CATCH);
    
    emit_put_local(c, err_local);
    emit_op(c, OP_DESTRUCTURE_CLOSE);
    emit(c, 1);
    emit_get_local(c, err_local);
    emit_op(c, OP_THROW);
    patch_jump(c, catch_tag);

    if (c->is_generator) {
      emit_put_local(c, err_local);
      emit_op(c, OP_DESTRUCTURE_CLOSE);
      emit(c, 0);
      emit_get_local(c, err_local);
      emit_op(c, OP_RETURN);
    }
    
    patch_jump(c, end_jump);
    c->try_depth--;
    
    return;
  } else if (pat->type == N_OBJECT) {
    sv_ast_t *last = ast_argc(pat) ? ast_arg(pat, ast_argc(pat) - 1) : NULL;
    bool has_rest = last && (last->type == N_REST || last->type == N_SPREAD);
    
    bool reads_property = false;
    for (int i = 0; i < ast_argc(pat) && !reads_property; i++)
      reads_property = ast_arg(pat, i) && ast_arg(pat, i)->type == N_PROPERTY;
    
    if (!reads_property) emit_require_destructurable(c);
    int key_locals[has_rest ? ast_argc(pat) : 1];
    
    for (int i = 0; i < ast_argc(pat); i++) {
      sv_ast_t *prop = ast_arg(pat, i);
      if (!prop) continue;

      if (prop->type == N_REST || prop->type == N_SPREAD) {
        sv_lhs_ref_t ref = compile_destructure_ref(c, ast_right(prop), mode, false);
        emit_build_object_rest(c, pat, i, key_locals);
        compile_destructure_store(c, ast_right(prop), mode, kind, ref);
        continue;
      }
      if (prop->type != N_PROPERTY) continue;

      sv_ast_t *key = ast_left(prop);
      sv_ast_t *value = ast_right(prop);
      sv_ast_t *default_val = NULL;
      if (value && (value->type == N_ASSIGN_PAT ||
                    (value->type == N_ASSIGN && value->op == TOK_ASSIGN))) {
        default_val = ast_right(value);
        value = ast_left(value);
      }

      bool computed = (prop->flags & FN_COMPUTED) != 0;
      sv_lhs_ref_t ref = { -1, -1, false };
      if (!computed) ref = compile_destructure_ref(c, value, mode, default_val != NULL);

      emit_op(c, OP_DUP);
      if (computed) {
        bool early_key = mode == DESTRUCTURE_ASSIGN && !lhs_ref_stable(c, value) && destructure_key_needs_coercion(c, key);
        compile_expr(c, key);
        if (has_rest || early_key) emit_op(c, OP_TO_PROPKEY);
        if (has_rest) {
          key_locals[i] = add_local(c, "", 0, false, c->scope_depth);
          emit_op(c, OP_DUP);
          emit_put_local(c, key_locals[i]);
        }
        ref = compile_destructure_ref(c, value, mode, default_val != NULL);
        emit_op(c, OP_GET_ELEM);
      } else if (key->type == N_IDENT) emit_atom_op(c, OP_GET_FIELD, ast_str(key), ast_len(key));
      else {
        compile_expr(c, key);
        emit_op(c, OP_GET_ELEM);
      }

      if (default_val) {
        emit_op(c, OP_DUP);
        emit_op(c, OP_IS_UNDEF);
        int skip = emit_jump(c, OP_JMP_FALSE);
        emit_op(c, OP_POP);
        if (value && value->type == N_IDENT) compile_expr_with_inferred_name(c, default_val, ast_str(value), ast_len(value));
        else compile_expr(c, default_val);
        patch_jump(c, skip);
      }

      compile_destructure_store(c, value, mode, kind, ref);
    }
  }

  if (consume_source) emit_op(c, OP_POP);
}

void compile_array_destructure(sv_compiler_t *c, sv_ast_t *pat, bool keep) {
  compile_destructure_pattern(c, pat, keep, true, DESTRUCTURE_ASSIGN, SV_VAR_LET);
}

void compile_object_destructure(sv_compiler_t *c, sv_ast_t *pat, bool keep) {
  compile_destructure_pattern(c, pat, keep, true, DESTRUCTURE_ASSIGN, SV_VAR_LET);
}
