#include "private/codegen.h"

typedef enum {
  SELF_APPEND_EXPR,
  SELF_APPEND_TEMPLATE_REST,
} self_append_rhs_kind_t;

typedef struct {
  int local;
  uint16_t slot;
  sv_ast_t *rhs;
  self_append_rhs_kind_t rhs_kind;
} self_append_match_t;

static bool same_ident(const sv_ast_t *a, const sv_ast_t *b) {
  return a && b &&
    a->type == N_IDENT &&
    b->type == N_IDENT &&
    ast_str(a) && ast_str(b) &&
    ast_len(a) == ast_len(b) &&
    memcmp(ast_str(a), ast_str(b), ast_len(a)) == 0;
}

static sv_ast_t *match_binary_self_append(sv_ast_t *lhs, sv_ast_t *rhs) {
  if (!rhs || rhs->type != N_BINARY || rhs->op != TOK_PLUS) return NULL;
  if (!same_ident(ast_left(rhs), lhs)) return NULL;
  return ast_right(rhs);
}

static bool match_template_self_append(
  sv_compiler_t *c, int local, sv_ast_t *lhs, sv_ast_t *rhs
) {
  if (!rhs || rhs->type != N_TEMPLATE || ast_argc(rhs) < 3) return false;
  if (!is_template_segment(ast_arg(rhs, 0)) || ast_len(ast_arg(rhs, 0)) != 0)
    return false;
  if (!same_ident(ast_arg(rhs, 1), lhs)) return false;
  if (!template_has_valid_cooked_segments(rhs)) return false;
  return get_local_inferred_type(c, local) == SV_TI_STR;
}

static bool match_self_append_local(
  sv_compiler_t *c, sv_ast_t *node, self_append_match_t *match
) {
  if (!c || !node || node->type != N_ASSIGN || !ast_left(node) || ast_left(node)->type != N_IDENT)
    return false;
  if (c->with_depth > 0) return false;

  int local = resolve_local(c, ast_str(ast_left(node)), ast_len(ast_left(node)));
  if (local < 0 || c->locals[local].is_const) return false;
  if (c->locals[local].is_tdz || c->locals[local].append_pending) return false;
  if (c->locals[local].depth == -1 && c->arguments_local >= 0) return false;

  sv_ast_t *rhs = NULL;
  self_append_rhs_kind_t rhs_kind = SELF_APPEND_EXPR;
  switch (node->op) {
    case TOK_PLUS_ASSIGN:
      rhs = ast_right(node);
      break;
    case TOK_ASSIGN:
      rhs = match_binary_self_append(ast_left(node), ast_right(node));
      if (!rhs && match_template_self_append(c, local, ast_left(node), ast_right(node))) {
        rhs = ast_right(node);
        rhs_kind = SELF_APPEND_TEMPLATE_REST;
      }
      break;
    default:
      return false;
  }

  if (!rhs) return false;
  uint8_t local_type = get_local_inferred_type(c, local);
  if (rhs_kind == SELF_APPEND_EXPR && local_type != SV_TI_STR && !c->locals[local].str_accumulating) {
    int dep_base = c->types->dep_count;
    uint8_t rhs_type = infer_expr_type(c, rhs);
    c->types->dep_count = dep_base;
    if (rhs_type != SV_TI_STR) return false;
  }

  if (match) {
    match->local = local;
    match->slot = (uint16_t)local_to_frame_slot(c, local);
    match->rhs = rhs;
    match->rhs_kind = rhs_kind;
  }

  return true;
}

static bool is_self_append_inplace_safe_ident(sv_compiler_t *c, sv_ast_t *node) {
  if (!c || !node || node->type != N_IDENT) return false;

  if (resolve_local(c, ast_str(node), ast_len(node)) != -1) return true;
  if (resolve_upvalue(c, ast_str(node), ast_len(node)) != -1) return true;

  if (is_ident_str(ast_str(node), ast_len(node), "arguments", 9) && has_implicit_arguments_obj(c)) return true;

  if (c->is_arrow && is_ident_str(ast_str(node), ast_len(node), "super", 5))
    return resolve_super_upvalue(c) != -1;

  if (has_module_import_binding(c) && is_ident_str(ast_str(node), ast_len(node), "import", 6))
    return true;

  return false;
}

static bool is_self_append_inplace_safe_expr(sv_compiler_t *c, int local, sv_ast_t *node) {
  if (!node) return false;

  switch (node->type) {
    case N_NUMBER:
    case N_STRING:
    case N_BIGINT:
    case N_BOOL:
    case N_NULL:
    case N_UNDEF:
      return true;

    case N_IDENT:
      return is_self_append_inplace_safe_ident(c, node);

    case N_BINARY: return 
      is_self_append_inplace_safe_expr(c, local, ast_left(node)) &&
      is_self_append_inplace_safe_expr(c, local, ast_right(node)) &&
      !local_written_by_closure(c, local);
      
    case N_UNARY:
    case N_TYPEOF:
    case N_VOID: return
      is_self_append_inplace_safe_expr(c, local, ast_left(node)) &&
      !local_written_by_closure(c, local);

    default:
      return false;
  }
}

void compile_template_items(sv_compiler_t *c, sv_ast_t *node, int start) {
  bool has_value = false;
  for (int i = start; i < ast_argc(node); i++) {
    sv_ast_t *item = ast_arg(node, i);
    if (is_template_segment(item) && ast_len(item) == 0) continue;
    compile_expr(c, item);
    if (!is_template_segment(item)) emit_op(c, OP_TO_STRING);
    if (has_value) emit_op(c, OP_ADD);
    has_value = true;
  }
  if (!has_value) emit_constant(c, sv_const_str(c, "", 0));
}

static void compile_self_append_rhs(
  sv_compiler_t *c, const self_append_match_t *match
) {
  c->locals[match->local].append_pending = true;
  if (match->rhs_kind == SELF_APPEND_TEMPLATE_REST)
    compile_template_items(c, match->rhs, 2);
  else
    compile_expr(c, match->rhs);
  c->locals[match->local].append_pending = false;
}

static void compile_self_append(
  sv_compiler_t *c, const self_append_match_t *match
) {
  if (match->rhs_kind == SELF_APPEND_TEMPLATE_REST) {
    emit_slot_op(c, OP_GET_SLOT_RAW, match->slot);
    emit_op(c, OP_TO_STRING);
    compile_self_append_rhs(c, match);
    emit_slot_op(c, OP_STR_ALC_SNAPSHOT, match->slot);
    set_local_inferred_type(c, match->local, SV_TI_STR);
    return;
  }
  if (is_self_append_inplace_safe_expr(c, match->local, match->rhs)) {
    compile_self_append_rhs(c, match);
    emit_slot_op(c, OP_STR_APPEND_LOCAL, match->slot);
  } else {
    emit_slot_op(c, OP_GET_SLOT_RAW, match->slot);
    compile_self_append_rhs(c, match);
    emit_slot_op(c, OP_STR_ALC_SNAPSHOT, match->slot);
  }
  set_local_inferred_type(c, match->local, SV_TI_UNKNOWN);
  c->locals[match->local].str_accumulating = true;
}

bool compile_self_append_stmt(sv_compiler_t *c, sv_ast_t *node) {
  self_append_match_t match;
  if (!match_self_append_local(c, node, &match)) return false;
  compile_self_append(c, &match);
  return true;
}

static sv_op_t compound_assign_op(uint8_t op) {
  switch (op) {
    case TOK_PLUS_ASSIGN:  return OP_ADD;
    case TOK_MINUS_ASSIGN: return OP_SUB;
    case TOK_MUL_ASSIGN:   return OP_MUL;
    case TOK_DIV_ASSIGN:   return OP_DIV;
    case TOK_REM_ASSIGN:   return OP_MOD;
    case TOK_SHL_ASSIGN:   return OP_SHL;
    case TOK_SHR_ASSIGN:   return OP_SHR;
    case TOK_ZSHR_ASSIGN:  return OP_USHR;
    case TOK_AND_ASSIGN:   return OP_BAND;
    case TOK_XOR_ASSIGN:   return OP_BXOR;
    case TOK_OR_ASSIGN:    return OP_BOR;
    case TOK_EXP_ASSIGN:   return OP_EXP;
    default:               return OP_INVALID;
  }
}

static void emit_compound_assign_op(sv_compiler_t *c, uint8_t op) {
  sv_op_t aop = compound_assign_op(op);
  if (aop != OP_INVALID) emit_op(c, aop);
}

static bool is_super_member(const sv_ast_t *target) {
  return target && target->type == N_MEMBER && is_ident_name(ast_left(target), "super");
}

bool reject_super_private(sv_compiler_t *c, const sv_ast_t *member) {
  if ((member->flags & 1) || !is_private_name_node(ast_right(member))) return false;
  js_mkerr_typed(c->js, JS_ERR_SYNTAX, "Cannot access private member through super");
  emit_op(c, OP_UNDEF);
  return true;
}

static bool super_uses_field(const sv_ast_t *member) {
  return !(member->flags & 1) && !is_ident_str(ast_str(ast_right(member)), ast_len(ast_right(member)), "length", 6);
}

void emit_super_key(sv_compiler_t *c, sv_ast_t *member) {
  if (super_uses_field(member)) return;
  if (member->flags & 1) compile_expr(c, ast_right(member));
  else emit_constant(c, sv_const_str(c, ast_str(ast_right(member)), ast_len(ast_right(member))));
}

void emit_super_reference(sv_compiler_t *c, sv_ast_t *member) {
  emit_this(c);
  emit_super(c);
  emit_super_key(c, member);
}

void emit_super_get(sv_compiler_t *c, sv_ast_t *member) {
  if (super_uses_field(member)) emit_atom_op(c, OP_GET_SUPER_FIELD, ast_str(ast_right(member)), ast_len(ast_right(member)));
  else emit_op(c, OP_GET_SUPER_VAL);
}

static void emit_super_put(sv_compiler_t *c, sv_ast_t *member) {
  if (super_uses_field(member)) emit_atom_op(c, OP_PUT_SUPER_FIELD, ast_str(ast_right(member)), ast_len(ast_right(member)));
  else emit_op(c, OP_PUT_SUPER_VAL);
}

static void emit_super_reference_read(sv_compiler_t *c, sv_ast_t *member) {
  if (super_uses_field(member)) {
    emit_op(c, OP_DUP2);
  } else {
    emit_op(c, OP_DUP2);
    emit_this(c);
    emit_op(c, OP_ROT3R);
  }
  emit_super_get(c, member);
}

static void compile_super_update(sv_compiler_t *c, sv_ast_t *target, bool prefix, bool is_inc) {
  if (reject_super_private(c, target)) return;
  emit_super_reference(c, target);
  emit_super_reference_read(c, target);
  
  if (prefix) {
    emit_op(c, is_inc ? OP_INC : OP_DEC);
    emit_super_put(c, target);
    return;
  }
  
  int old_local = reserve_hidden_locals(c, 1);
  emit_op(c, is_inc ? OP_POST_INC : OP_POST_DEC);
  emit_op(c, OP_SWAP);
  emit_put_local(c, old_local);
  emit_super_put(c, target);
  emit_op(c, OP_POP);
  emit_get_local(c, old_local);
}

static void compile_super_assign(sv_compiler_t *c, sv_ast_t *node) {
  sv_ast_t *target = ast_left(node);
  uint8_t op = node->op;
  if (reject_super_private(c, target)) return;
  emit_super_reference(c, target);
  
  if (op == TOK_ASSIGN) {
    compile_expr(c, ast_right(node));
    emit_super_put(c, target);
    return;
  }
  
  emit_super_reference_read(c, target);
  
  if (op == TOK_LOR_ASSIGN || op == TOK_LAND_ASSIGN || op == TOK_NULLISH_ASSIGN) {
    int skip = emit_jump(c,
      op == TOK_LOR_ASSIGN ? OP_JMP_TRUE_PEEK :
      op == TOK_LAND_ASSIGN ? OP_JMP_FALSE_PEEK : OP_JMP_NOT_NULLISH);
    emit_op(c, OP_POP);
    compile_expr(c, ast_right(node));
    emit_super_put(c, target);
    int end = emit_jump(c, OP_JMP);
    patch_jump(c, skip);
    emit_op(c, OP_NIP);
    emit_op(c, OP_NIP);
    if (!super_uses_field(target)) emit_op(c, OP_NIP);
    patch_jump(c, end);
    return;
  }
  
  compile_expr(c, ast_right(node));
  emit_compound_assign_op(c, op);
  emit_super_put(c, target);
}

void compile_update(sv_compiler_t *c, sv_ast_t *node) {
  bool prefix = (node->flags & 1);
  bool is_inc = (node->op == TOK_POSTINC);
  sv_ast_t *target = ast_right(node);

  if (is_super_member(target)) {
    compile_super_update(c, target, prefix, is_inc);
    return;
  }

  if (target->type == N_IDENT) {
    emit_get_var(c, ast_str(target), ast_len(target));
    c->store_type = SV_TI_NUM;
    c->store_dep_base = c->types->dep_count;
    if (prefix) {
      emit_op(c, is_inc ? OP_INC : OP_DEC);
      emit_set_var(c, ast_str(target), ast_len(target), true);
    } else {
      emit_op(c, is_inc ? OP_POST_INC : OP_POST_DEC);
      emit_set_var(c, ast_str(target), ast_len(target), false);
    }
    c->store_type = SV_TI_UNKNOWN;
  } else if (target->type == N_MEMBER && !(target->flags & 1) && is_private_name_node(ast_right(target))) {
    compile_expr(c, ast_left(target));
    emit_op(c, OP_DUP);
    emit_private_get(c, ast_right(target), OP_GET_PRIVATE);
    if (prefix) {
      emit_op(c, is_inc ? OP_INC : OP_DEC);
      emit_private_token(c, ast_right(target));
      emit_op(c, OP_PUT_PRIVATE);
    } else {
      emit_op(c, is_inc ? OP_POST_INC : OP_POST_DEC);
      emit_op(c, OP_SWAP_UNDER);
      emit_private_token(c, ast_right(target));
      emit_op(c, OP_PUT_PRIVATE);
      emit_op(c, OP_POP);
    }
  } else if (target->type == N_MEMBER && !(target->flags & 1)) {
    compile_expr(c, ast_left(target));
    emit_op(c, OP_DUP);
    int atom = add_atom(c, ast_str(ast_right(target)), ast_len(ast_right(target)));
    emit_atom_idx_op(c, OP_GET_FIELD, (uint32_t)atom);
    if (prefix) {
      emit_op(c, is_inc ? OP_INC : OP_DEC);
      emit_op(c, OP_INSERT2);
      emit_atom_idx_op(c, OP_PUT_FIELD, (uint32_t)atom);
    } else {
      emit_op(c, is_inc ? OP_POST_INC : OP_POST_DEC);
      emit_op(c, OP_SWAP_UNDER);
      emit_atom_idx_op(c, OP_PUT_FIELD, (uint32_t)atom);
    }
  } else if (target->type == N_MEMBER && (target->flags & 1)) {
    compile_expr(c, ast_left(target));
    compile_expr(c, ast_right(target));
    emit_op(c, OP_DUP2);
    emit_op(c, OP_GET_ELEM);
    if (prefix) {
      emit_op(c, is_inc ? OP_INC : OP_DEC);
      emit_op(c, OP_INSERT3);
      emit_op(c, OP_PUT_ELEM);
    } else {
      emit_op(c, is_inc ? OP_POST_INC : OP_POST_DEC);
      emit_op(c, OP_ROT4_UNDER);
      emit_op(c, OP_PUT_ELEM);
    }
  } else {
    emit_op(c, OP_UNDEF);
  }
}

void compile_assign(sv_compiler_t *c, sv_ast_t *node) {
  sv_ast_t *target = ast_left(node);
  uint8_t op = node->op;
  if (is_super_member(target)) {
    compile_super_assign(c, node);
    return;
  }
  
  if (target->type == N_UNDEF && undefined_shadowed(c)) {
    sv_ast_retype(target, N_IDENT);
    ast_set_text(target, "undefined", 9);
  }

  if (target->type == N_UNDEF && op != TOK_ASSIGN) {
    static const char message[] = "Cannot assign to read only property 'undefined' of object '#<Object>'";
    emit_op(c, OP_UNDEF);
    if (op == TOK_LAND_ASSIGN) return;
    if (op == TOK_LOR_ASSIGN || op == TOK_NULLISH_ASSIGN) {
      emit_op(c, OP_POP);
      compile_expr(c, ast_right(node));
    } else {
      compile_expr(c, ast_right(node));
      emit_compound_assign_op(c, op);
    }
    if (c->is_strict) emit_throw_type_error(c, message, sizeof(message) - 1);
    return;
  }

  self_append_match_t append;
  bool can_append_builder = match_self_append_local(c, node, &append);

  if (op == TOK_ASSIGN) {
    if (
      target->type == N_MEMBER && !(target->flags & 1) &&
      ast_right(target) && ast_str(ast_right(target)) &&
      is_ident_str(ast_str(ast_right(target)), ast_len(ast_right(target)), "exec", 4)
    ) c->regexp_exec_write_seen = true;
    if (
      target->type == N_MEMBER && !(target->flags & 1) &&
      ast_right(target) && ast_str(ast_right(target)) &&
      is_ident_str(ast_str(ast_right(target)), ast_len(ast_right(target)), "replace", 7)
    ) c->regexp_replace_write_seen = true;

    if (target->type == N_MEMBER && !(target->flags & 1) && is_private_name_node(ast_right(target))) {
      compile_expr(c, ast_left(target));
      compile_expr(c, ast_right(node));
      emit_private_token(c, ast_right(target));
      emit_op(c, OP_PUT_PRIVATE);
      return;
    }

    if (target->type == N_MEMBER && !(target->flags & 1)) {
      int atom = add_atom(c, ast_str(ast_right(target)), ast_len(ast_right(target)));
      compile_expr(c, ast_left(target));
      compile_expr(c, ast_right(node));
      emit_op(c, OP_INSERT2);
      emit_atom_idx_op(c, OP_PUT_FIELD, (uint32_t)atom);
      return;
    }
    
    if (target->type == N_MEMBER && (target->flags & 1)) {
      compile_expr(c, ast_left(target));
      compile_expr(c, ast_right(target));
      compile_expr(c, ast_right(node));
      emit_op(c, OP_INSERT3);
      emit_op(c, OP_PUT_ELEM);
      return;
    }
    
    if (can_append_builder) {
      compile_self_append(c, &append);
      emit_get_var(c, ast_str(target), ast_len(target));
      return;
    }

    if (target->type == N_IDENT) {
      if (target->flags & FN_PAREN) compile_expr(c, ast_right(node));
      else compile_expr_with_inferred_name(c, ast_right(node), ast_str(target), ast_len(target));
      c->store_node = ast_right(node);
    } else compile_expr(c, ast_right(node));
    compile_lhs_set(c, target, true);
    c->store_node = NULL;
    return;
  }

  if (reject_super_identifier(c, target)) return;

  if (target->type == N_IDENT) {
    bool shadowed = local_with_shadowed(c, ast_str(target), ast_len(target));
    int lhs_local = shadowed ? -1 : resolve_local(c, ast_str(target), ast_len(target));
    uint8_t lhs_type = (lhs_local >= 0) ? get_local_inferred_type(c, lhs_local) : SV_TI_UNKNOWN;

    if (can_append_builder) {
      compile_self_append(c, &append);
      emit_get_var(c, ast_str(target), ast_len(target));
      return;
    }

    if (op == TOK_PLUS_ASSIGN && !shadowed) {
      int slot = resolve_local_slot(c, ast_str(target), ast_len(target));
      if (slot >= 0 && !c->locals[slot + c->param_locals].is_const) {
        sv_ast_t *rhs = ast_right(node);
        bool rhs_pure = rhs && (
          rhs->type == N_NUMBER || rhs->type == N_STRING ||
          rhs->type == N_BOOL || rhs->type == N_NULL ||
          rhs->type == N_UNDEF || rhs->type == N_IDENT
        );
        if (rhs_pure) {
          compile_expr(c, rhs);
          emit_op(c, OP_ADD_LOCAL);
          emit(c, (uint8_t)slot);
          emit_get_local(c, c->param_locals + slot);
          int dep_base = c->types->dep_count;
          uint8_t stored = lhs_type == SV_TI_NUM ? infer_expr_type(c, rhs) : SV_TI_UNKNOWN;
          set_local_stored_type(c, c->param_locals + slot, stored == SV_TI_NUM ? stored : SV_TI_UNKNOWN, dep_base);
          c->types->dep_count = dep_base;
          return;
        }
      }
    }

    if (op == TOK_LOR_ASSIGN || op == TOK_LAND_ASSIGN ||
        op == TOK_NULLISH_ASSIGN) {
      emit_get_var(c, ast_str(target), ast_len(target));
      int skip = emit_jump(c,
        op == TOK_LOR_ASSIGN ? OP_JMP_TRUE_PEEK :
        op == TOK_LAND_ASSIGN ? OP_JMP_FALSE_PEEK : OP_JMP_NOT_NULLISH);
      emit_op(c, OP_POP);
      if (target->flags & FN_PAREN) compile_expr(c, ast_right(node));
      else compile_expr_with_inferred_name(c, ast_right(node), ast_str(target), ast_len(target));
      c->store_node = ast_right(node);
      emit_set_var(c, ast_str(target), ast_len(target), true);
      c->store_node = NULL;
      patch_jump(c, skip);
      return;
    }

    emit_get_var(c, ast_str(target), ast_len(target));
    int dep_base = c->types->dep_count;
    if (lhs_type == SV_TI_NUM && c->type_loop_depth) type_dep_add(c, lhs_local);
    compile_expr(c, ast_right(node));
    bool numeric = lhs_type == SV_TI_NUM && infer_expr_type(c, ast_right(node)) == SV_TI_NUM &&
      type_deps_live(c, dep_base) && type_use_op(c, dep_base, c->code_len);
    switch (op) {
      case TOK_PLUS_ASSIGN:  emit_op(c, numeric ? OP_ADD_NUM : OP_ADD); break;
      case TOK_MINUS_ASSIGN: emit_op(c, numeric ? OP_SUB_NUM : OP_SUB); break;
      case TOK_MUL_ASSIGN:   emit_op(c, numeric ? OP_MUL_NUM : OP_MUL); break;
      case TOK_DIV_ASSIGN:   emit_op(c, numeric ? OP_DIV_NUM : OP_DIV); break;
      default:               emit_compound_assign_op(c, op); break;
    }
    if (numeric || (lhs_type == SV_TI_NUM && op != TOK_PLUS_ASSIGN && compound_assign_op(op) != OP_INVALID)) {
      c->store_type = SV_TI_NUM;
      c->store_dep_base = numeric && op == TOK_PLUS_ASSIGN ? dep_base : c->types->dep_count;
    }
    emit_set_var(c, ast_str(target), ast_len(target), true);
    c->store_type = SV_TI_UNKNOWN;
    c->types->dep_count = dep_base;
  } else if (target->type == N_MEMBER && !(target->flags & 1) && is_private_name_node(ast_right(target))) {
    if (op == TOK_LOR_ASSIGN || op == TOK_LAND_ASSIGN ||
        op == TOK_NULLISH_ASSIGN) {
      compile_expr(c, ast_left(target));
      emit_op(c, OP_DUP);
      emit_private_get(c, ast_right(target), OP_GET_PRIVATE);
      int skip = emit_jump(c,
        op == TOK_LOR_ASSIGN ? OP_JMP_TRUE_PEEK :
        op == TOK_LAND_ASSIGN ? OP_JMP_FALSE_PEEK : OP_JMP_NOT_NULLISH);
      emit_op(c, OP_POP);
      compile_expr(c, ast_right(node));
      emit_private_token(c, ast_right(target));
      emit_op(c, OP_PUT_PRIVATE);
      int end = emit_jump(c, OP_JMP);
      patch_jump(c, skip);
      emit_op(c, OP_NIP);
      patch_jump(c, end);
      return;
    }

    compile_expr(c, ast_left(target));
    emit_op(c, OP_DUP);
    emit_private_get(c, ast_right(target), OP_GET_PRIVATE);
    compile_expr(c, ast_right(node));
    emit_compound_assign_op(c, op);
    emit_private_token(c, ast_right(target));
    emit_op(c, OP_PUT_PRIVATE);
  } else if (target->type == N_MEMBER && !(target->flags & 1)) {
    int atom = add_atom(c, ast_str(ast_right(target)), ast_len(ast_right(target)));

    if (op == TOK_LOR_ASSIGN || op == TOK_LAND_ASSIGN ||
        op == TOK_NULLISH_ASSIGN) {
      compile_expr(c, ast_left(target));
      emit_op(c, OP_DUP);
      emit_atom_idx_op(c, OP_GET_FIELD, (uint32_t)atom);
      int skip = emit_jump(c,
        op == TOK_LOR_ASSIGN ? OP_JMP_TRUE_PEEK :
        op == TOK_LAND_ASSIGN ? OP_JMP_FALSE_PEEK : OP_JMP_NOT_NULLISH);
      emit_op(c, OP_POP);
      compile_expr(c, ast_right(node));
      emit_op(c, OP_INSERT2);
      emit_atom_idx_op(c, OP_PUT_FIELD, (uint32_t)atom);
      int end = emit_jump(c, OP_JMP);
      patch_jump(c, skip);
      emit_op(c, OP_NIP);
      patch_jump(c, end);
      return;
    }

    compile_expr(c, ast_left(target));
    emit_op(c, OP_DUP);
    emit_atom_idx_op(c, OP_GET_FIELD, (uint32_t)atom);
    compile_expr(c, ast_right(node));
    emit_compound_assign_op(c, op);
    emit_op(c, OP_INSERT2);
    emit_atom_idx_op(c, OP_PUT_FIELD, (uint32_t)atom);
  } else if (target->type == N_MEMBER && (target->flags & 1)) {

    if (op == TOK_LOR_ASSIGN || op == TOK_LAND_ASSIGN ||
        op == TOK_NULLISH_ASSIGN) {
      compile_expr(c, ast_left(target));
      compile_expr(c, ast_right(target));
      emit_op(c, OP_DUP2);
      emit_op(c, OP_GET_ELEM);
      int skip = emit_jump(c,
        op == TOK_LOR_ASSIGN ? OP_JMP_TRUE_PEEK :
        op == TOK_LAND_ASSIGN ? OP_JMP_FALSE_PEEK : OP_JMP_NOT_NULLISH);
      emit_op(c, OP_POP);
      compile_expr(c, ast_right(node));
      emit_op(c, OP_INSERT3);
      emit_op(c, OP_PUT_ELEM);
      int end = emit_jump(c, OP_JMP);
      patch_jump(c, skip);
      emit_op(c, OP_NIP2);
      patch_jump(c, end);
      return;
    }

    compile_expr(c, ast_left(target));
    compile_expr(c, ast_right(target));
    emit_op(c, OP_DUP2);
    emit_op(c, OP_GET_ELEM);
    compile_expr(c, ast_right(node));
    emit_compound_assign_op(c, op);
    emit_op(c, OP_INSERT3);
    emit_op(c, OP_PUT_ELEM);
  } else {
    compile_expr(c, ast_right(node));
  }
}

void compile_lhs_set(sv_compiler_t *c, sv_ast_t *target, bool keep) {
  if (is_super_member(target)) {
    if (reject_super_private(c, target)) return;
    emit_this(c);
    emit_op(c, OP_SWAP);
    emit_super(c);
    emit_op(c, OP_SWAP);
    if (!super_uses_field(target)) {
      emit_super_key(c, target);
      emit_op(c, OP_SWAP);
    }
    emit_super_put(c, target);
    if (!keep) emit_op(c, OP_POP);
  } else if (target->type == N_IDENT) {
    emit_set_var(c, ast_str(target), ast_len(target), keep);
  } else if (target->type == N_UNDEF && undefined_shadowed(c)) {
    emit_set_var(c, "undefined", 9, keep);
  } else if (target->type == N_UNDEF && c->is_strict) {
    static const char message[] = "Cannot assign to read only property 'undefined' of object '#<Object>'";
    emit_throw_type_error(c, message, sizeof(message) - 1);
  } else if (target->type == N_MEMBER && !(target->flags & 1) && is_private_name_node(ast_right(target))) {
    compile_expr(c, ast_left(target));
    emit_op(c, OP_SWAP);
    emit_private_token(c, ast_right(target));
    emit_op(c, OP_PUT_PRIVATE);
    if (!keep) emit_op(c, OP_POP);
  } else if (target->type == N_MEMBER && !(target->flags & 1)) {
    if (keep) emit_op(c, OP_DUP);
    compile_expr(c, ast_left(target));
    emit_op(c, OP_SWAP);
    emit_atom_op(c, OP_PUT_FIELD, ast_str(ast_right(target)), ast_len(ast_right(target)));
  } else if (target->type == N_MEMBER && (target->flags & 1)) {
    if (keep) emit_op(c, OP_DUP);
    compile_expr(c, ast_left(target));
    compile_expr(c, ast_right(target));
    emit_op(c, OP_ROT3L);
    emit_op(c, OP_PUT_ELEM);
  } else if (target->type == N_ARRAY) {
    compile_array_destructure(c, target, keep);
  } else if (target->type == N_OBJECT) {
    compile_object_destructure(c, target, keep);
  } else if (!keep) emit_op(c, OP_POP);
}

static bool lhs_operand_stable(sv_compiler_t *c, sv_ast_t *node) {
  if (!node) return false;
  if (node->type == N_NUMBER || node->type == N_STRING) return true;
  if (node->type == N_THIS) return this_read_is_plain(c);
  if (node->type != N_IDENT || local_with_shadowed(c, ast_str(node), ast_len(node))) return false;

  int local = resolve_local(c, ast_str(node), ast_len(node));
  if (local < 0 || c->locals[local].is_tdz) return false;
  return c->locals[local].is_const || local_written_only_by_owner(c, local);
}

bool lhs_ref_stable(sv_compiler_t *c, sv_ast_t *target) {
  if (!target || target->type != N_MEMBER || is_super_member(target)) return true;
  if (!lhs_operand_stable(c, ast_left(target))) return false;
  return !(target->flags & 1) || lhs_operand_stable(c, ast_right(target));
}

static int compile_lhs_operand(sv_compiler_t *c, sv_ast_t *node, bool pinned) {
  if (!pinned && lhs_operand_stable(c, node)) return -1;
  compile_expr(c, node);
  int local = add_local(c, "", 0, false, c->scope_depth);
  emit_put_local(c, local);
  return local;
}

sv_lhs_ref_t compile_lhs_ref(sv_compiler_t *c, sv_ast_t *target, bool pinned) {
  sv_lhs_ref_t ref = { -1, -1, false };
  if (!target || target->type != N_MEMBER || is_super_member(target)) return ref;
  if (!pinned && lhs_ref_stable(c, target)) return ref;

  ref.active = true;
  ref.object = compile_lhs_operand(c, ast_left(target), true);
  if (target->flags & 1) ref.key = compile_lhs_operand(c, ast_right(target), pinned);
  return ref;
}

static void emit_lhs_operand(sv_compiler_t *c, sv_ast_t *node, int local) {
  if (local >= 0) emit_get_local(c, local);
  else compile_expr(c, node);
}

void compile_lhs_ref_set(sv_compiler_t *c, sv_ast_t *target, sv_lhs_ref_t ref) {
  emit_lhs_operand(c, ast_left(target), ref.object);
  if (target->flags & 1) {
    emit_lhs_operand(c, ast_right(target), ref.key);
    emit_op(c, OP_ROT3L);
    emit_op(c, OP_PUT_ELEM);
    return;
  }

  emit_op(c, OP_SWAP);
  if (is_private_name_node(ast_right(target))) {
    emit_private_token(c, ast_right(target));
    emit_op(c, OP_PUT_PRIVATE);
    emit_op(c, OP_POP);
    return;
  }
  emit_atom_op(c, OP_PUT_FIELD, ast_str(ast_right(target)), ast_len(ast_right(target)));
}
