#include "private/codegen.h"

void compile_do_while(sv_compiler_t *c, sv_ast_t *node) {
  emit_set_completion_undefined(c);

  int loop_start = c->code_len;
  push_loop(c, loop_start, NULL, 0, SV_LOOP_ITERATION);
  compile_stmt_region(c, ast_body(node));

  sv_loop_t *loop = loop_top(c);
  for (int i = 0; i < loop->continues.count; i++)
    patch_jump(c, loop->continues.offsets[i]);

  compile_truthy_test_expr(c, ast_cond(node));
  int exit_jump = emit_jump(c, OP_JMP_FALSE);
  emit_loop(c, loop_start);
  patch_jump(c, exit_jump);
  pop_loop(c);
}

static void for_add_slot_unique(sv_compiler_t *c, int **slots, int *count, int *cap, int slot) {
  if (slot < 0) return;
  for (int i = 0; i < *count; i++) {
    if ((*slots)[i] == slot) return;
  }
  if (*count >= *cap) {
    int *new_slots = Silver_Compiler_Grow(c, *slots, cap, *count + 1, 8, sizeof(int));
    if (!new_slots) return;
    *slots = new_slots;
  }
  (*slots)[(*count)++] = slot;
}

typedef struct {
  sv_compiler_t *c;
  int **slots;
  int *count;
  int *cap;
} for_slots_t;

static bool for_collect_binding_slot(const sv_ast_t *binding, void *data) {
  for_slots_t *found = data;
  int slot = resolve_local(found->c, ast_str(binding), ast_len(binding));
  for_add_slot_unique(found->c, found->slots, found->count, found->cap, slot);
  return true;
}

static void for_collect_pattern_slots(sv_compiler_t *c, sv_ast_t *pat, int **slots, int *count, int *cap) {
  for_slots_t found = { .c = c, .slots = slots, .count = count, .cap = cap };
  sv_ast_each_binding(pat, for_collect_binding_slot, &found);
}

static void for_collect_var_decl_slots(sv_compiler_t *c, sv_ast_t *init_var, int **slots, int *count, int *cap) {
  if (!init_var || init_var->type != N_VAR) return;
  for (int i = 0; i < ast_argc(init_var); i++) {
    sv_ast_t *decl = ast_arg(init_var, i);
    if (!decl || decl->type != N_VARDECL || !ast_left(decl)) continue;
    for_collect_pattern_slots(c, ast_left(decl), slots, count, cap);
  }
}

static int for_head_rhs_close_slot(sv_compiler_t *c, sv_ast_t *rhs, const int *slots, int count) {
  int close_slot = -1;
  for (int i = 0; i < count; i++) {
    sv_local_t *local = &c->locals[slots[i]];
    if (!ast_closure_captures_name(rhs, local->name, local->name_len)) continue;
    int slot = local_to_frame_slot(c, slots[i]);
    if (close_slot < 0 || slot < close_slot) close_slot = slot;
  }
  return close_slot;
}

static bool loop_head_reads_own_bindings(sv_compiler_t *c, sv_ast_t *var_node, int lb) {
  for (int i = 0; i < ast_argc(var_node); i++) {
    sv_ast_t *decl = ast_arg(var_node, i);
    if (!decl || decl->type != N_VARDECL) continue;
    if (ast_left(decl) && ast_left(decl)->type != N_IDENT) return true;
    for (int l = lb; l < c->local_count; l++)
      if (ast_mentions_name(ast_right(decl), c->locals[l].name, c->locals[l].name_len)) return true;
  }
  return false;
}

static void hoist_loop_head_lexicals(sv_compiler_t *c, sv_ast_t *var_node, bool always_tdz) {
  bool is_const =
    var_node->var_kind == SV_VAR_CONST ||
    var_node->var_kind == SV_VAR_USING ||
    var_node->var_kind == SV_VAR_AWAIT_USING;
  int lb = c->local_count;
  c->spill_disabled++;
  for (int i = 0; i < ast_argc(var_node); i++) {
    sv_ast_t *decl = ast_arg(var_node, i);
    if (!decl || decl->type != N_VARDECL || !ast_left(decl)) continue;
    hoist_lexical_pattern(c, ast_left(decl), is_const);
  }
  c->spill_disabled--;
  if (!always_tdz && !loop_head_reads_own_bindings(c, var_node, lb)) return;
  for (int i = lb; i < c->local_count; i++) {
    c->locals[i].is_tdz = true;
    set_local_inferred_type(c, i, SV_TI_UNKNOWN);
    emit_op(c, OP_SET_LOCAL_UNDEF);
    emit_u16(c, (uint16_t)(i - c->param_locals));
  }
}

static bool for_captures_name(sv_ast_t *node, const char *name, uint32_t len) {
  return
    ast_closure_captures_name(ast_init(node), name, len)   || ast_closure_captures_name(ast_cond(node), name, len) ||
    ast_closure_captures_name(ast_update(node), name, len) || ast_closure_captures_name(ast_body(node), name, len);
}

static int for_iteration_close_slot(sv_compiler_t *c, sv_ast_t *node) {
  sv_var_kind_t kind = ast_init(node)->var_kind;
  if (kind != SV_VAR_LET && kind != SV_VAR_CONST) return -1;

  int *iter_slots = NULL;
  int iter_count = 0, iter_cap = 0;
  for_collect_var_decl_slots(c, ast_init(node), &iter_slots, &iter_count, &iter_cap);

  int close_slot = -1;
  for (int i = 0; i < iter_count; i++) {
    sv_local_t *local = &c->locals[iter_slots[i]];
    if (!for_captures_name(node, local->name, local->name_len)) continue;
    int slot = local_to_frame_slot(c, iter_slots[i]);
    if (close_slot < 0 || slot < close_slot) close_slot = slot;
  }
  free(iter_slots);
  return close_slot;
}

static int compile_for_init(sv_compiler_t *c, sv_ast_t *node) {
  if (!ast_init(node)) return -1;
  if (ast_init(node)->type != N_VAR) {
    compile_expr(c, ast_init(node));
    emit_op(c, OP_POP);
    return -1;
  }
  if (ast_init(node)->var_kind != SV_VAR_VAR) hoist_loop_head_lexicals(c, ast_init(node), false);
  compile_var_decl(c, ast_init(node));
  return for_iteration_close_slot(c, node);
}

static void compile_for_update(sv_compiler_t *c, sv_ast_t *upd) {
  if (!upd) return;
  int slot = -1;
  bool local_step =
    upd->type == N_UPDATE && ast_right(upd) && ast_right(upd)->type == N_IDENT &&
    (slot = resolve_local_slot(c, ast_str(ast_right(upd)), ast_len(ast_right(upd)))) >= 0 &&
    !c->locals[c->param_locals + slot].captured &&
    !local_with_shadowed(c, ast_str(ast_right(upd)), ast_len(ast_right(upd)));
  if (!local_step) {
    compile_expr(c, upd);
    emit_op(c, OP_POP);
    return;
  }
  emit_op(c, upd->op == TOK_POSTINC ? OP_INC_LOCAL : OP_DEC_LOCAL);
  emit(c, (uint8_t)slot);
  uint8_t stored = c->locals[c->param_locals + slot].inferred_type == SV_TI_NUM ? SV_TI_NUM : SV_TI_UNKNOWN;
  set_local_stored_type(c, c->param_locals + slot, stored, c->types->dep_count);
}

void compile_for(sv_compiler_t *c, sv_ast_t *node) {
  emit_set_completion_undefined(c);
  check_for_head_declarations(c, ast_init(node), ast_body(node));
  begin_scope(c);

  sv_ast_t *init = ast_init(node);
  bool using_head = init && init->type == N_VAR &&
    (init->var_kind == SV_VAR_USING || init->var_kind == SV_VAR_AWAIT_USING);
  
  sv_using_scope_t using_scope;
  if (using_head) using_scope_begin(c, &using_scope, init->var_kind == SV_VAR_AWAIT_USING);

  int close_slot = compile_for_init(c, node);
  if (close_slot >= 0) emit_slot_op(c, OP_CLOSE_UPVAL, (uint16_t)close_slot);

  int loop_start = c->code_len;
  push_loop(c, loop_start, NULL, 0, SV_LOOP_ITERATION);

  int exit_jump = -1;
  if (ast_cond(node)) {
    compile_truthy_test_expr(c, ast_cond(node));
    exit_jump = emit_jump(c, OP_JMP_FALSE);
  }

  compile_stmt_region(c, ast_body(node));
  sv_loop_t *loop = loop_top(c);
  for (int i = 0; i < loop->continues.count; i++)
    patch_jump(c, loop->continues.offsets[i]);

  if (close_slot >= 0) emit_slot_op(c, OP_CLOSE_UPVAL, (uint16_t)close_slot);
  compile_for_update(c, ast_update(node));

  emit_loop(c, loop_start);
  if (exit_jump >= 0) patch_jump(c, exit_jump);
  pop_loop(c);
  
  if (using_head) using_scope_end(c, &using_scope);
  end_scope(c);
}

static void compile_for_each(sv_compiler_t *c, sv_ast_t *node, bool is_for_of);

void compile_for_in(sv_compiler_t *c, sv_ast_t *node) {
  compile_for_each(c, node, false);
}

void compile_for_of(sv_compiler_t *c, sv_ast_t *node) {
  compile_for_each(c, node, true);
}

static void compile_for_each_assign_target(sv_compiler_t *c, sv_ast_t *lhs) {
  if (!lhs) return;
  if (lhs->type == N_VAR && ast_argc(lhs) > 0) {
    sv_ast_t *decl = ast_arg(lhs, 0);
    sv_ast_t *target = ast_left(decl) ? ast_left(decl) : decl;
    if (target->type == N_IDENT) {
      if (lhs->var_kind == SV_VAR_VAR && (is_sloppy_eval(c) || local_with_shadowed(c, ast_str(target), ast_len(target)))) {
        emit_set_var(c, ast_str(target), ast_len(target), false);
        return;
      }
      int loc = resolve_local(c, ast_str(target), ast_len(target));
      if (loc >= 0 && loc < c->param_locals) {
        emit_set_var(c, ast_str(target), ast_len(target), false);
        return;
      }
      if (loc == -1) {
        bool is_const = (lhs->var_kind == SV_VAR_CONST ||
                         lhs->var_kind == SV_VAR_USING ||
                         lhs->var_kind == SV_VAR_AWAIT_USING);
        loc = add_local(c, ast_str(target), ast_len(target), is_const, c->scope_depth);
      }
      emit_put_local(c, loc);
    } else {
      if (lhs->var_kind == SV_VAR_VAR) {
        compile_lhs_set(c, target, false);
      } else {
        compile_destructure_binding(c, target, lhs->var_kind);
        emit_op(c, OP_POP);
      }
    }
    return;
  }
  if (lhs->type == N_IDENT) {
    emit_set_var(c, ast_str(lhs), ast_len(lhs), false);
    return;
  }
  compile_lhs_set(c, lhs, false);
}

static void compile_using_dispose_target(sv_compiler_t *c, sv_ast_t *lhs) {
  if (!lhs || lhs->type != N_VAR) return;
  bool is_await_using = lhs->var_kind == SV_VAR_AWAIT_USING;
  if (lhs->var_kind != SV_VAR_USING && !is_await_using) return;
  if (ast_argc(lhs) == 0) return;

  sv_ast_t *decl = ast_arg(lhs, 0);
  if (!decl || decl->type != N_VARDECL || !ast_left(decl) || ast_left(decl)->type != N_IDENT) return;

  emit_get_var(c, ast_str(ast_left(decl)), ast_len(ast_left(decl)));
  emit_dispose_resource(c, is_await_using);
  emit_op(c, OP_POP);
}

static bool compile_using_push_target(sv_compiler_t *c, sv_ast_t *lhs, int stack_local) {
  if (!lhs || lhs->type != N_VAR) return false;
  bool is_await_using = lhs->var_kind == SV_VAR_AWAIT_USING;
  if (lhs->var_kind != SV_VAR_USING && !is_await_using) return false;
  if (ast_argc(lhs) == 0) return false;

  sv_ast_t *decl = ast_arg(lhs, 0);
  if (!decl || decl->type != N_VARDECL || !ast_left(decl) || ast_left(decl)->type != N_IDENT) return false;

  emit_get_local(c, stack_local);
  emit_get_var(c, ast_str(ast_left(decl)), ast_len(ast_left(decl)));
  emit_using_push(c, is_await_using);
  emit_op(c, OP_POP);
  
  return true;
}

static void compile_for_each(sv_compiler_t *c, sv_ast_t *node, bool is_for_of) {
  emit_set_completion_undefined(c);
  check_for_head_declarations(c, ast_left(node), ast_body(node));
  begin_scope(c);

  int *iter_slots = NULL;
  int iter_count = 0;
  int iter_cap = 0;

  if (ast_left(node) && ast_left(node)->type == N_VAR &&
      ast_left(node)->var_kind != SV_VAR_VAR) {
    hoist_loop_head_lexicals(c, ast_left(node), true);
    for_collect_var_decl_slots(c, ast_left(node), &iter_slots, &iter_count, &iter_cap);
  }

  if (!is_for_of && ast_left(node) && ast_left(node)->type == N_VAR &&
      ast_left(node)->var_kind == SV_VAR_VAR && ast_argc(ast_left(node)) > 0) {
    sv_ast_t *decl = ast_arg(ast_left(node), 0);
    if (decl && ast_right(decl)) {
      compile_expr(c, ast_right(decl));
      sv_ast_t *target = ast_left(decl) ? ast_left(decl) : decl;
      if (target->type == N_IDENT && !is_sloppy_eval(c) && !local_with_shadowed(c, ast_str(target), ast_len(target))) {
        int loc = resolve_local(c, ast_str(target), ast_len(target));
        if (loc >= 0 && loc < c->param_locals) emit_set_var(c, ast_str(target), ast_len(target), false);
        else {
          if (loc == -1) loc = add_local(c, ast_str(target), ast_len(target), false, c->scope_depth);
          emit_put_local(c, loc);
        }
      } else {
        compile_lhs_set(c, target, false);
      }
    }
  }

  int iter_local = -1;
  int idx_local = -1;
  int exit_jump = -1;
  int try_jump_for_of = -1;
  int iter_err_local = -1;
  int break_close_slot = -1;
  int iter_inner_start = -1;
  int using_stack_local = -1;

  bool is_for_await = (node->type == N_FOR_AWAIT_OF);
  if (is_for_await && !await_allowed(c))
    js_mkerr_typed(c->js, JS_ERR_SYNTAX, "Unexpected reserved word");
  bool is_using_loop = ast_left(node) && ast_left(node)->type == N_VAR &&
    (ast_left(node)->var_kind == SV_VAR_USING || ast_left(node)->var_kind == SV_VAR_AWAIT_USING);
  bool is_await_using_loop = is_using_loop && ast_left(node)->var_kind == SV_VAR_AWAIT_USING;
  if (is_await_using_loop && !await_allowed(c))
    js_mkerr_typed(c->js, JS_ERR_SYNTAX, "await using is only valid in async functions and the top level bodies of modules");
  int old_using_stack = c->using_stack_local;
  bool old_using_async = c->using_stack_async;
  uint8_t iter_hint = 0;
  if (is_for_of && !is_for_await) {
    int dep_base = c->types->dep_count;
    iter_hint = iter_hint_for_type(infer_expr_type(c, ast_right(node)));
    c->types->dep_count = dep_base;
  }

  if (is_using_loop) {
    emit_empty_disposal_stack(c);
    using_stack_local = add_local(c, "", 0, false, c->scope_depth);
    emit_put_local(c, using_stack_local);
  }

  compile_expr(c, ast_right(node));
  int rhs_close_slot = for_head_rhs_close_slot(c, ast_right(node), iter_slots, iter_count);
  if (rhs_close_slot >= 0) emit_slot_op(c, OP_CLOSE_UPVAL, (uint16_t)rhs_close_slot);

  if (is_for_of) {
    emit_op(c, is_for_await ? OP_FOR_AWAIT_OF : OP_FOR_OF);
    iter_err_local = add_local(c, "", 0, false, c->scope_depth);
    try_jump_for_of = emit_jump(c, OP_TRY_PUSH);
    unwind_push(c, UNW_TRY_CATCH);
    c->try_depth++;
  } else {
    emit_op(c, OP_FOR_IN);  
    iter_local = add_local(c, "", 0, false, c->scope_depth);
    emit_put_local(c, iter_local);

    emit_number(c, 0);
    idx_local = add_local(c, "", 0, false, c->scope_depth);
    emit_put_local(c, idx_local);
  }

  int loop_start = c->code_len;
  push_loop(c, loop_start, NULL, 0, SV_LOOP_ITERATION);
  
  if (is_for_of) {
    sv_loop_t *loop = loop_top(c);
    loop->iter_unwind_index = c->unwind_count - 1;
    loop->iter_completion_local = iter_err_local;
    loop->iter_async = is_for_await;
  }

  if (is_using_loop) {
    emit_empty_disposal_stack(c);
    emit_put_local(c, using_stack_local);
  }

  if (is_for_of) {
    if (is_for_await) {
      int settled = emit_jump(c, OP_AWAIT_ITER_NEXT);
      emit_op(c, OP_AWAIT);
      emit_op(c, OP_AWAIT_ITER_RESULT);
      patch_jump(c, settled);
    } else {
      emit_op(c, OP_ITER_NEXT);
      emit(c, iter_hint);
    }
    exit_jump = emit_jump(c, OP_JMP_TRUE);  
  } else {
    emit_get_local(c, idx_local);
    emit_get_local(c, iter_local);
    emit_get_length(c);
    emit_op(c, OP_LT);
    exit_jump = emit_jump(c, OP_JMP_FALSE);

    emit_get_local(c, iter_local);
    emit_get_local(c, idx_local);
    emit_op(c, OP_GET_ELEM);
  }

  compile_for_each_assign_target(c, ast_left(node));

  if (iter_count > 0) {
    begin_scope(c);
    iter_inner_start = c->local_count;
    for (int i = 0; i < iter_count; i++) {
      int outer_idx = iter_slots[i];
      sv_local_t outer = c->locals[outer_idx];
      emit_get_local(c, outer_idx);
      int inner_idx = add_local(c, outer.name, outer.name_len,
                                outer.is_const, c->scope_depth);
      c->locals[inner_idx].eval_flags = outer.eval_flags;
      emit_put_local(c, inner_idx);
    }
  }

  if (is_using_loop) {
    c->using_stack_local = using_stack_local;
    c->using_stack_async = is_await_using_loop;
    push_using_cleanup(c, using_stack_local, -1, c->scope_depth, is_await_using_loop);
    compile_using_push_target(c, ast_left(node), using_stack_local);
  }

  compile_stmt_region(c, ast_body(node));
  sv_loop_t *loop = loop_top(c);
  for (int i = 0; i < loop->continues.count; i++)
    patch_jump(c, loop->continues.offsets[i]);

  if (is_using_loop) {
    emit_using_dispose_call(c, using_stack_local, -1, is_await_using_loop, false);
    emit_op(c, OP_POP);

    c->using_stack_local = old_using_stack;
    c->using_stack_async = old_using_async;
    pop_using_cleanup(c);
  } else compile_using_dispose_target(c, ast_left(node));

  if (iter_count > 0) {
    for (int i = 0; i < iter_count; i++) {
      int inner_idx = iter_inner_start + i;
      if (inner_idx >= c->local_count) break;
      if (!c->locals[inner_idx].captured) continue;
      int slot = local_to_frame_slot(c, inner_idx);
      if (break_close_slot < 0 || slot < break_close_slot)
        break_close_slot = slot;
    }
    end_scope(c);
  }

  if (!is_for_of) {
    emit_get_local(c, idx_local);
    emit_op(c, OP_INC);
    emit_put_local(c, idx_local);
  }

  emit_loop(c, loop_start);
  patch_jump(c, exit_jump);

  if (is_for_of) {
    emit_op(c, OP_POP);
    emit_op(c, OP_TRY_POP);
    unwind_pop(c);

    emit_op(c, OP_POP);
    emit_op(c, OP_POP);
    emit_op(c, OP_POP);
    int normal_end_jump = emit_jump(c, OP_JMP);

    pop_loop(c);
    if (break_close_slot >= 0) {
      emit_op(c, OP_CLOSE_UPVAL);
      emit_u16(c, (uint16_t)break_close_slot);
    }
    emit_op(c, OP_TRY_POP);
    if (is_for_await) emit_iter_close_seq(c, true);
    else { emit_op(c, OP_ITER_CLOSE); emit(c, 0); }
    int end_jump = emit_jump(c, OP_JMP);

    patch_jump(c, try_jump_for_of);
    int catch_tag = emit_jump(c, c->is_generator ? OP_CATCH_CLEANUP : OP_CATCH);
    emit_put_local(c, iter_err_local);
    
    if (is_using_loop) {
      int dispose_try = -1;
      if (is_await_using_loop) dispose_try = emit_jump(c, OP_TRY_PUSH);
      emit_using_dispose_call(c, using_stack_local, iter_err_local, is_await_using_loop, true);
      if (is_await_using_loop) {
        emit_op(c, OP_TRY_POP);
        int disposed = emit_jump(c, OP_JMP);
        patch_jump(c, dispose_try);
        int dispose_catch = emit_jump(c, OP_CATCH);
        patch_jump(c, dispose_catch);
        patch_jump(c, disposed);
      }
      emit_put_local(c, iter_err_local);
    }
    
    int close_on_throw = c->code_len;
    if (is_for_await) {
      int close_try = emit_jump(c, OP_TRY_PUSH);
      emit_iter_close_seq(c, true);
      emit_op(c, OP_TRY_POP);
      int close_end = emit_jump(c, OP_JMP);

      patch_jump(c, close_try);
      int close_catch_tag = emit_jump(c, OP_CATCH);
      emit_op(c, OP_POP);
      patch_jump(c, close_catch_tag);
      patch_jump(c, close_end);
    } else { emit_op(c, OP_ITER_CLOSE); emit(c, 1); }
    emit_get_local(c, iter_err_local);  
    emit_op(c, OP_THROW);              
    patch_jump(c, catch_tag);

    if (c->is_generator) {
      emit_put_local(c, iter_err_local);
      if (is_using_loop) {
        int dispose_try = emit_jump(c, OP_TRY_PUSH);
        emit_using_dispose_call(c, using_stack_local, -1, is_await_using_loop, false);
        emit_op(c, OP_POP);
        emit_op(c, OP_TRY_POP);
        int disposed = emit_jump(c, OP_JMP);

        patch_jump(c, dispose_try);
        int dispose_catch = emit_jump(c, OP_CATCH);
        emit_put_local(c, iter_err_local);
        emit_loop(c, close_on_throw);
        patch_jump(c, dispose_catch);
        patch_jump(c, disposed);
      }
      emit_iter_close_seq(c, is_for_await);
      emit_get_local(c, iter_err_local);
      emit_op(c, OP_RETURN);
    }

    patch_jump(c, end_jump);
    patch_jump(c, normal_end_jump);
    c->try_depth--;
  } else {
    int skip_break_cleanup = -1;
    if (break_close_slot >= 0)
      skip_break_cleanup = emit_jump(c, OP_JMP);

    pop_loop(c);
    if (break_close_slot >= 0) {
      emit_op(c, OP_CLOSE_UPVAL);
      emit_u16(c, (uint16_t)break_close_slot);
      patch_jump(c, skip_break_cleanup);
    }
  }

  free(iter_slots);
  end_scope(c);
}

void emit_break_to_loop(sv_compiler_t *c, int target) {
  if (target >= c->loop_count) return;
  emit_loop_exit_jump(c, &c->loops[target], &c->loops[target].breaks);
}

static int find_label_target(sv_compiler_t *c, const sv_ast_t *node) {
  int target = find_loop_label(c, ast_str(node), ast_len(node));
  if (target < 0) js_mkerr_typed(c->js, JS_ERR_SYNTAX, "Undefined label '%.*s'", (int)ast_len(node), ast_str(node));
  return target;
}

void compile_break(sv_compiler_t *c, sv_ast_t *node) {
  int target = -1;
  
  if (ast_str(node)) target = find_label_target(c, node);
  else {
    for (int i = c->loop_count - 1; i >= 0 && target < 0; i--)
      if (!c->loops[i].is_block) target = i;
    if (target < 0) js_mkerr_typed(c->js, JS_ERR_SYNTAX, "Illegal break statement");
  }

  if (target >= 0) emit_break_to_loop(c, target);
}

void compile_continue(sv_compiler_t *c, sv_ast_t *node) {
  int target = -1;

  if (ast_str(node)) {
    target = find_label_target(c, node);
    if (target < 0) return;
    
    bool reaches_loop = !c->loops[target].is_block || c->loops[target].labels_loop;
    while (reaches_loop && target < c->loop_count && c->loops[target].is_block) target++;
    
    if (!reaches_loop || target >= c->loop_count || c->loops[target].is_switch) {
      js_mkerr_typed(
        c->js, JS_ERR_SYNTAX, "Illegal continue statement: '%.*s' does not denote an iteration statement",
        (int)ast_len(node), ast_str(node)
      );
      return;
    }
  } else {
    for (int i = c->loop_count - 1; i >= 0 && target < 0; i--)
      if (!c->loops[i].is_switch && !c->loops[i].is_block) target = i;
    
    if (target < 0) {
      js_mkerr_typed(c->js, JS_ERR_SYNTAX, "Illegal continue statement: no surrounding iteration statement");
      return;
    }
  }

  emit_loop_exit_jump(c, &c->loops[target], &c->loops[target].continues);
}
