#include "private/codegen.h"

void mark_char_code_at_binding(sv_compiler_t *c, sv_ast_t *prop) {
  if (!prop || prop->type != N_PROPERTY || (prop->flags & FN_COMPUTED)) return;
  sv_ast_t *key = ast_left(prop);
  sv_ast_t *value = ast_right(prop);
  
  if (!key || !ast_str(key) || !is_ident_str(ast_str(key), ast_len(key), "StringPrototypeCharCodeAt", 25)) return;
  if (value && (value->type == N_ASSIGN_PAT || value->type == N_ASSIGN)) value = ast_left(value);
  if (!value || value->type != N_IDENT) return;
  
  int local = resolve_local(c, ast_str(value), ast_len(value));
  if (local >= 0) c->locals[local].char_code_at_hint = true;
}

static bool call_spread_is_last_only(const sv_ast_t *node) {
  int argc = ast_argc(node);
  if (argc <= 0 || argc > UINT16_MAX) return false;
  
  for (int i = 0; i < argc - 1; i++) {
    sv_ast_t *arg = ast_arg(node, i);
    if (arg && arg->type == N_SPREAD) return false;
  }
  
  sv_ast_t *last = ast_arg(node, argc - 1);
  return last && last->type == N_SPREAD;
}

bool call_has_spread_arg(const sv_ast_t *node) {
  if (!node) return false;
  for (int i = 0; i < ast_argc(node); i++) {
    sv_ast_t *arg = ast_arg(node, i);
    if (arg && arg->type == N_SPREAD) return true;
  }
  return false;
}

void compile_push_arg_to_array(sv_compiler_t *c, sv_ast_t *arg) {
  if (arg && arg->type == N_EMPTY) emit_op(c, OP_EMPTY);
  else compile_expr(c, arg);
  emit_op(c, OP_APPEND);
}

void compile_concat_spread_to_array(sv_compiler_t *c, sv_ast_t *spread_arg) {
  compile_expr(c, ast_right(spread_arg));
  emit_op(c, OP_SPREAD);
}

void compile_call_args_array(sv_compiler_t *c, sv_ast_t *call_node) {
  emit_op(c, OP_ARRAY);
  emit_u16(c, 0);
  for (int i = 0; i < ast_argc(call_node); i++) {
    sv_ast_t *arg = ast_arg(call_node, i);
    if (arg && arg->type == N_SPREAD) compile_concat_spread_to_array(c, arg);
    else compile_push_arg_to_array(c, arg);
  }
}

static inline bool sv_call_kind_has_receiver(sv_call_kind_t kind) {
  return kind == SV_CALL_METHOD || kind == SV_CALL_SUPER;
}

static bool compile_with_identifier_call(
  sv_compiler_t *c, const char *name, uint32_t len
) {
  sv_with_refs_t shadows = {0};
  with_shadows(c, name, len, &shadows);
  if (shadows.count == 0) return false;

  bool any_implicit = false;
  for (int i = 0; i < shadows.count; i++) any_implicit |= shadows.refs[i].implicit;

  sv_patch_list_t found = {0};
  if (!any_implicit) {
    emit_with_tries(c, &shadows, OP_WITH_TRY_CALL, name, len, 2, &found);
    emit_op(c, OP_UNDEF);
    emit_get_var_plain(c, name, len);
    patch_list_resolve(c, &found);
    return true;
  }

  sv_patch_list_t found_implicit = {0};
  for (int i = 0; i < shadows.count; i++) {
    int jump = emit_with_try(c, OP_WITH_TRY_CALL, &shadows.refs[i], name, len);
    patch_list_add(c, shadows.refs[i].implicit ? &found_implicit : &found, jump);
    emit_op(c, OP_POP);
    emit_op(c, OP_POP);
  }
  free(shadows.refs);

  emit_op(c, OP_UNDEF);
  emit_get_var_plain(c, name, len);
  int done = emit_jump(c, OP_JMP);
  patch_list_resolve(c, &found_implicit);
  emit_op(c, OP_NIP);
  emit_op(c, OP_UNDEF);
  emit_op(c, OP_SWAP);
  patch_jump(c, done);
  patch_list_resolve(c, &found);

  return true;
}

static void compile_receiver_property_get(sv_compiler_t *c, sv_ast_t *node) {
  emit_op(c, OP_DUP);
  if (node->flags & 1) {
    compile_expr(c, ast_right(node));
    emit_op(c, OP_GET_ELEM);
  } else if (is_private_name_node(ast_right(node))) {
    emit_private_get(c, ast_right(node), OP_GET_PRIVATE);
  } else {
    emit_srcpos(c, ast_right(node));
    emit_atom_op(c, OP_GET_FIELD, ast_str(ast_right(node)), ast_len(ast_right(node)));
  }
}

static bool member_call_needs_optional_base_guard(const sv_ast_t *member) {
  if (!member || !ast_right(member)) return false;
  if (member->type == N_OPTIONAL) return true;
  return member->type == N_MEMBER &&
    sv_node_has_optional_base(ast_left(member));
}

int capture_field_local(sv_compiler_t *c, sv_compiler_t *owner, int local) {
  if (c->enclosing == owner) {
    owner->locals[local].captured = true;
    return add_upvalue(c, (uint16_t)local_to_frame_slot(owner, local), true, false);
  }
  int uv = capture_field_local(c->enclosing, owner, local);
  return add_upvalue(c, (uint16_t)uv, false, false);
}

static bool field_key_is_atom(const sv_ast_t *m) {
  const sv_ast_t *key = ast_left(m);
  if ((m->flags & FN_COMPUTED) || !key) return false;
  if (key->type != N_IDENT && key->type != N_STRING) return false;
  if (key->type == N_IDENT && is_quoted_ident_key(key)) return !ant_key_may_be_numeric(ast_str(key) + 1, ast_len(key) - 2);
  return !ant_key_may_be_numeric(ast_str(key), ast_len(key));
}

void emit_field_inits(
  sv_compiler_t *c, sv_compiler_t *owner, sv_ast_t **fields, int count
) {
  bool outer = c->in_field_init;
  c->in_field_init = true;
  class_scope_enter(c, owner);
  bool lone_method = owner->private_method_count == 1;

  for (int i = 0; i < count; i++) {
    sv_ast_t *m = fields[i];
    if (!is_class_method_def(m) || !private_name_uses_brand(c, ast_left(m))) continue;

    emit_this(c);
    emit_private_token(c, ast_left(m));
    emit_op(c, OP_UNDEF);
    emit_op(c, OP_DEF_PRIVATE);
    emit(c, SV_COMP_PRIVATE_METHOD);
    emit_op(c, OP_POP);
    break;
  }

  for (int i = 0; i < count && owner->private_method_count > 0; i++) {
    sv_ast_t *m = fields[i];
    if (!is_class_method_def(m) || private_name_uses_brand(c, ast_left(m))) continue;

    emit_this(c);
    if (lone_method) emit_private_token(c, ast_left(m));
    else emit_op(c, OP_UNDEF);
    emit_op(c, OP_GET_UPVAL);
    emit_u16(c, (uint16_t)capture_field_local(c, owner, owner->private_methods_local));
    emit_op(c, OP_DEF_PRIVATE);
    emit(c, lone_method ? private_method_kind(m) : SV_COMP_PRIVATE_METHODS);
    emit_op(c, OP_POP);
    break;
  }

  for (int i = 0; i < count; i++) {
    sv_ast_t *m = fields[i];
    if (is_class_method_def(m)) continue;
    if (is_private_name_node(ast_left(m))) {
      emit_this(c);
      emit_private_token(c, ast_left(m));
      if (ast_right(m)) compile_field_initializer(c, ast_right(m), ast_left(m));
      else emit_op(c, OP_UNDEF);
      emit_op(c, OP_DEF_PRIVATE);
      emit(c, SV_COMP_PRIVATE_FIELD);
      emit_op(c, OP_POP);
      continue;
    }

    emit_this(c);
    int key_upval = (m->flags & FN_COMPUTED) ? capture_field_local(c, owner, owner->field_locals[i]) : -1;
    if (key_upval >= 0 && ast_right(m) && ast_right(m)->type == N_CLASS) c->inferred_key_upval = key_upval + 1;
    if (ast_right(m)) compile_field_initializer(c, ast_right(m), field_static_key(m));
    else emit_op(c, OP_UNDEF);
    c->inferred_key_upval = 0;
    if (field_key_is_atom(m)) {
      sv_ast_t *key = ast_left(m);
      if (key->type == N_STRING) emit_atom_op(c, OP_INIT_FIELD, ast_str(key) ? ast_str(key) : "", ast_len(key));
      else if (is_quoted_ident_key(key)) emit_atom_op(c, OP_INIT_FIELD, ast_str(key) + 1, ast_len(key) - 2);
      else emit_atom_op(c, OP_INIT_FIELD, ast_str(key), ast_len(key));
      continue;
    }
    if (m->flags & FN_COMPUTED) {
      emit_op(c, OP_GET_UPVAL);
      emit_u16(c, (uint16_t)key_upval);
    } else {
      compile_static_property_key(c, ast_left(m));
    }
    emit_op(c, OP_SWAP);
    emit_op(c, OP_DEFINE_METHOD_COMP);
    emit(c, field_define_flags(m));
    emit_op(c, OP_POP);
  }
  class_scope_leave(c, owner);
  c->in_field_init = outer;
}

void emit_derived_field_inits(sv_compiler_t *c) {
  sv_compiler_t *owner = c->derived_field_owner;
  if (owner && owner->field_init_count > 0) {
    emit_field_inits(c, owner, owner->field_inits, owner->field_init_count);
    return;
  }
  
  const sv_compiler_t *scope = lexical_owner(c);
  if (!scope->eval_field_thunk) return;
  
  emit_get_var(c, SV_FIELD_THUNK_NAME, SV_FIELD_THUNK_LEN);
  emit_op(c, OP_CALL);
  emit_u16(c, 0);
  emit_op(c, OP_POP);
}

void emit_call_srcpos(sv_compiler_t *c, sv_ast_t *node) {
  sv_ast_t *callee = ast_left(node);
  if (callee && (callee->type == N_MEMBER || callee->type == N_OPTIONAL) && ast_right(callee)) callee = ast_right(callee);
  emit_srcpos(c, callee ? callee : node);
}

static void compile_call_emit_invoke(
  sv_compiler_t *c, sv_ast_t *node,
  sv_call_kind_t kind, bool has_spread
) {
  int argc = ast_argc(node);
  if (has_spread) {
    if (kind == SV_CALL_METHOD) emit_op(c, OP_SWAP);
    else if (kind == SV_CALL_DIRECT) emit_op(c, OP_UNDEF);
    
    if (call_spread_is_last_only(node)) {
      for (int i = 0; i < argc - 1; i++) compile_expr(c, ast_arg(node, i));
      compile_expr(c, ast_right(ast_arg(node, argc - 1)));
      
      emit_call_srcpos(c, node);
      emit_op(c, kind == SV_CALL_SUPER ? OP_SUPER_SPREAD : OP_CALL_SPREAD);
      emit_argc(c, argc);
      
      if (kind == SV_CALL_SUPER) {
        emit_this_store(c);
        emit_derived_field_inits(c);
      }
      
      return;
    }
    
    compile_call_args_array(c, node);
    emit_call_srcpos(c, node);
    emit_op(c, kind == SV_CALL_SUPER ? OP_SUPER_APPLY : OP_APPLY);
    emit_u16(c, 1);
    
    if (kind == SV_CALL_SUPER) {
      emit_this_store(c);
      emit_derived_field_inits(c);
    }
    
    return;
  }

  for (int i = 0; i < argc; i++)
    compile_expr(c, ast_arg(node, i));
  emit_call_srcpos(c, node);
  emit_op(c,
    kind == SV_CALL_SUPER ? OP_CALL_SUPER :
    kind == SV_CALL_METHOD ? OP_CALL_METHOD : OP_CALL);
  emit_argc(c, argc);
  if (kind == SV_CALL_SUPER) {
    emit_this_store(c);
    emit_derived_field_inits(c);
  }
}

sv_call_kind_t compile_call_setup_non_optional(sv_compiler_t *c, sv_ast_t *callee) {
  if (is_ident_name(callee, "super")) {
    if (reject_misplaced_super_call(c)) return SV_CALL_DIRECT;
    emit_super_receiver(c);
    emit_super(c);
    emit_new_target(c);
    return SV_CALL_SUPER;
  }

  if (callee->type == N_MEMBER && is_ident_name(ast_left(callee), "super")) {
    if (reject_super_private(c, callee)) return SV_CALL_DIRECT;
    emit_this(c);
    emit_super_reference(c, callee);
    emit_super_get(c, callee);
    return SV_CALL_METHOD;
  }

  if (callee->type == N_MEMBER) {
    compile_expr(c, ast_left(callee));
    compile_receiver_property_get(c, callee);
    return SV_CALL_METHOD;
  }

  if (
    callee->type == N_IDENT &&
    compile_with_identifier_call(c, ast_str(callee), ast_len(callee))
  ) return SV_CALL_METHOD;

  compile_expr(c, callee);
  return SV_CALL_DIRECT;
}

sv_call_kind_t compile_tag_setup(sv_compiler_t *c, sv_ast_t *tag) {
  if (!ast_right(tag) || is_ident_name(ast_left(tag), "super") || !member_call_needs_optional_base_guard(tag))
    return compile_call_setup_non_optional(c, tag);

  sv_patch_list_t chain = {0};
  compile_chain_base(c, ast_left(tag), &chain);
  int present = emit_jump(c, tag->type == N_OPTIONAL ? OP_JMP_NOT_NULLISH : OP_JMP);
  patch_list_resolve(c, &chain);
  emit_op(c, OP_UNDEF);
  int done = emit_jump(c, OP_JMP);
  patch_jump(c, present);
  compile_receiver_property_get(c, tag);
  patch_jump(c, done);
  return SV_CALL_METHOD;
}

static bool compile_call_is_proto_intrinsic(
  sv_compiler_t *c, sv_ast_t *node, bool has_spread
) {
  if (!node || has_spread || ast_argc(node) != 1) return false;
  sv_ast_t *callee = ast_left(node);
  if (!callee || callee->type != N_MEMBER) return false;
  if ((callee->flags & 1) || !ast_right(callee) || !ast_str(ast_right(callee))) return false;
  if (is_ident_name(ast_left(callee), "super")) return false;
  if (!is_ident_str(ast_str(ast_right(callee)), ast_len(ast_right(callee)), "isPrototypeOf", 13))
    return false;

  compile_expr(c, ast_left(callee));
  compile_receiver_property_get(c, callee);
  compile_expr(c, ast_arg(node, 0));
  emit_op(c, OP_CALL_IS_PROTO);
  emit_u16(c, alloc_ic_idx(c));
  return true;
}

static bool compile_call_array_includes_intrinsic(
  sv_compiler_t *c, sv_ast_t *node, bool has_spread
) {
  if (!node || has_spread || ast_argc(node) > UINT16_MAX) return false;
  sv_ast_t *callee = ast_left(node);
  
  if (!callee || callee->type != N_MEMBER) return false;
  if ((callee->flags & 1) || !ast_right(callee) || !ast_str(ast_right(callee))) return false;
  if (is_ident_name(ast_left(callee), "super")) return false;
  if (!is_ident_str(ast_str(ast_right(callee)), ast_len(ast_right(callee)), "includes", 8))
    return false;

  compile_expr(c, ast_left(callee));
  compile_receiver_property_get(c, callee);
  for (int i = 0; i < ast_argc(node); i++)
    compile_expr(c, ast_arg(node, i));
  emit_op(c, OP_CALL_ARRAY_INCLUDES);
  emit_u16(c, (uint16_t)ast_argc(node));
  
  return true;
}

static bool is_char_code_at_binding(sv_compiler_t *c, sv_ast_t *callee) {
  if (!callee || callee->type != N_IDENT) return false;
  for (sv_compiler_t *scope = c; scope; scope = scope->enclosing) {
    int local = resolve_local(scope, ast_str(callee), ast_len(callee));
    if (local >= 0) return scope->locals[local].char_code_at_hint;
  }
  return false;
}

static bool compile_call_char_code_at_intrinsic(
  sv_compiler_t *c, sv_ast_t *node, bool has_spread
) {
  if (!node || has_spread || ast_argc(node) > UINT16_MAX) return false;
  sv_ast_t *callee = ast_left(node);
  
  if (!callee) return false;
  if (callee->type == N_MEMBER) {
    if (member_call_needs_optional_base_guard(callee)) return false;
    if ((callee->flags & 1) || !ast_right(callee) || !ast_str(ast_right(callee))) return false;
    if (is_ident_name(ast_left(callee), "super")) return false;
    if (!is_ident_str(ast_str(ast_right(callee)), ast_len(ast_right(callee)), "charCodeAt", 10)) return false;
  } else if (!is_char_code_at_binding(c, callee)) return false;

  sv_call_kind_t kind = compile_call_setup_non_optional(c, callee);
  if (kind == SV_CALL_DIRECT) {
    emit_op(c, OP_UNDEF);
    emit_op(c, OP_SWAP);
  }
  
  for (int i = 0; i < ast_argc(node); i++) compile_expr(c, ast_arg(node, i));
  emit_op(c, OP_CALL_CHAR_CODE_AT);
  emit_u16(c, (uint16_t)ast_argc(node));
  
  return true;
}

static bool compile_call_string_intrinsic(
  sv_compiler_t *c, sv_ast_t *node, bool has_spread
) {
  if (!node || has_spread || ast_argc(node) > UINT16_MAX) return false;
  sv_ast_t *callee = ast_left(node);

  if (!callee || callee->type != N_MEMBER) return false;
  if (member_call_needs_optional_base_guard(callee)) return false;
  if ((callee->flags & 1) || !ast_right(callee) || !ast_str(ast_right(callee))) return false;
  if (is_ident_name(ast_left(callee), "super")) return false;

  ant_string_intrinsic_kind_t kind;
  if (is_ident_str(ast_str(ast_right(callee)), ast_len(ast_right(callee)), "indexOf", 7))
    kind = ANT_STRING_INTRINSIC_INDEX_OF;
  else if (is_ident_str(ast_str(ast_right(callee)), ast_len(ast_right(callee)), "substring", 9))
    kind = ANT_STRING_INTRINSIC_SUBSTRING;
  else return false;

  compile_expr(c, ast_left(callee));
  compile_receiver_property_get(c, callee);
  for (int i = 0; i < ast_argc(node); i++)
    compile_expr(c, ast_arg(node, i));

  emit_op(c, OP_CALL_STRING_INTRINSIC);
  emit(c, (uint8_t)kind);
  emit_u16(c, (uint16_t)ast_argc(node));

  return true;
}

bool compile_call_map_template_intrinsic(
  sv_compiler_t *c, sv_ast_t *node, bool has_spread, bool is_tail
) {
  if (!node || has_spread || ast_argc(node) != 1) return false;
  if (is_tail && (c->is_class_ctor || c->try_depth > 0 || c->using_cleanup_count > 0))
    return false;
  sv_ast_t *callee = ast_left(node);
  
  if (!callee || callee->type != N_MEMBER) return false;
  if (member_call_needs_optional_base_guard(callee)) return false;
  if ((callee->flags & 1) || !ast_right(callee) || !ast_str(ast_right(callee))) return false;
  if (is_ident_name(ast_left(callee), "super")) return false;
  
  sv_map_template_operation_t operation;
  if (is_ident_str(ast_str(ast_right(callee)), ast_len(ast_right(callee)), "get", 3))
    operation = SV_MAP_TEMPLATE_GET;
  else if (is_ident_str(ast_str(ast_right(callee)), ast_len(ast_right(callee)), "has", 3))
    operation = SV_MAP_TEMPLATE_HAS;
  else return false;

  sv_ast_t *tpl = ast_arg(node, 0);
  if (!tpl || tpl->type != N_TEMPLATE || ast_argc(tpl) < 3 ||
      ast_argc(tpl) > 2 * SV_MAP_TEMPLATE_MAX_SUBSTITUTIONS + 1 ||
      (ast_argc(tpl) & 1) == 0 ||
      !template_has_valid_cooked_segments(tpl))
    return false;

  uint8_t substitution_count = (uint8_t)((ast_argc(tpl) - 1) / 2);
  for (uint8_t i = 0; i <= substitution_count; i++)
    if (!is_template_segment(ast_arg(tpl, i * 2))) return false;

  uint32_t desc_idx = add_map_template_desc(
    c, operation, tpl, substitution_count);

  compile_expr(c, ast_left(callee));
  compile_receiver_property_get(c, callee);
  for (uint8_t i = 0; i < substitution_count; i++) {
    compile_expr(c, ast_arg(tpl, i * 2 + 1));
    if (i + 1 < substitution_count)
      emit_op(c, OP_TO_STRING_DEFER_NUMBER);
  }
  
  if (is_tail) emit_close_upvals(c);
  emit_op(c, is_tail ? OP_TAIL_MAP_TEMPLATE : OP_CALL_MAP_TEMPLATE);
  emit_u32(c, desc_idx);
  
  return true;
}

static bool compile_call_stable_builtin(
  sv_compiler_t *c, sv_ast_t *node, bool has_spread
) {
  if (!node || has_spread || ast_argc(node) != 1) return false;
  sv_ast_t *callee = ast_left(node);
  if (!callee || callee->type != N_MEMBER) return false;
  if ((callee->flags & 1) || !ast_right(callee) || !ast_str(ast_right(callee))) return false;
  
  // TODO: (feat) to be expanded into more builtins as needed
  if (!is_ident_name(ast_left(callee), "Promise")) return false;
  if (!is_ident_str(ast_str(ast_right(callee)), ast_len(ast_right(callee)), "resolve", 7))
    return false;

  bool can_load_intrinsic =
    !has_active_with_scope(c) && !c->inherits_eval_env &&
    resolve_local(c, "Promise", 7) == -1 &&
    resolve_upvalue(c, "Promise", 7) == -1;

  if (can_load_intrinsic) {
    emit_op(c, OP_LOAD_STABLE_BUILTIN);
    emit(c, SV_STABLE_BUILTIN_PROMISE_RESOLVE);
  } else {
    compile_expr(c, ast_left(callee));
    compile_receiver_property_get(c, callee);
  }

  compile_expr(c, ast_arg(node, 0));
  emit_op(c, OP_CALL_STABLE_BUILTIN);
  emit(c, SV_STABLE_BUILTIN_PROMISE_RESOLVE);
  emit_u16(c, 1);
  
  return true;
}

static bool regexp_literal_exec_arg_is_simple(sv_compiler_t *c, sv_ast_t *node) {
  if (!node) return false;
  switch (node->type) {
    case N_STRING:
    case N_NUMBER:
    case N_BOOL:
    case N_NULL:
    case N_UNDEF:
    case N_THIS:
      return true;
    case N_IDENT:
      return resolve_local(c, ast_str(node), ast_len(node)) >= 0 ||
             resolve_upvalue(c, ast_str(node), ast_len(node)) >= 0;
    default:
      return false;
  }
}

static bool compile_regexp_literal_exec_intrinsic(
  sv_compiler_t *c, sv_ast_t *node, bool has_spread
) {
  if (!node || has_spread || ast_argc(node) != 1) return false;
  if (c->regexp_exec_write_seen) return false;

  sv_ast_t *callee = ast_left(node);
  if (!callee || callee->type != N_MEMBER) return false;
  if ((callee->flags & 1) || !ast_right(callee) || !ast_str(ast_right(callee))) return false;
  if (!is_ident_str(ast_str(ast_right(callee)), ast_len(ast_right(callee)), "exec", 4)) return false;
  if (!ast_left(callee) || ast_left(callee)->type != N_REGEXP) return false;
  if (!regexp_literal_exec_arg_is_simple(c, ast_arg(node, 0))) return false;

  sv_ast_t *rx = ast_left(callee);
  emit_constant(c, sv_const_str(c, ast_str(rx) ? ast_str(rx) : "", ast_len(rx)));
  emit_constant(c, sv_const_str(c, ast_aux(rx)->str ? ast_aux(rx)->str : "", ast_aux(rx)->len));
  compile_expr(c, ast_arg(node, 0));
  emit_op(c, OP_RE_LITERAL_EXEC);
  return true;
}

static bool compile_string_regexp_literal_replace_intrinsic(
  sv_compiler_t *c, sv_ast_t *node, bool has_spread
) {
  if (!node || has_spread || ast_argc(node) != 2) return false;
  if (c->regexp_replace_write_seen || c->regexp_exec_write_seen) return false;

  sv_ast_t *callee = ast_left(node);
  if (!callee || callee->type != N_MEMBER) return false;
  if ((callee->flags & 1) || !ast_right(callee) || !ast_str(ast_right(callee))) return false;
  if (!is_ident_str(ast_str(ast_right(callee)), ast_len(ast_right(callee)), "replace", 7)) return false;
  if (!regexp_literal_exec_arg_is_simple(c, ast_left(callee))) return false;

  sv_ast_t *rx = ast_arg(node, 0);
  sv_ast_t *replacement = ast_arg(node, 1);
  if (!rx || rx->type != N_REGEXP || !replacement || replacement->type != N_STRING) return false;
  if (ast_str(replacement) && memchr(ast_str(replacement), '$', ast_len(replacement))) return false;

  compile_expr(c, ast_left(callee));
  emit_constant(c, sv_const_str(c, ast_str(rx) ? ast_str(rx) : "", ast_len(rx)));
  emit_constant(c, sv_const_str(c, ast_aux(rx)->str ? ast_aux(rx)->str : "", ast_aux(rx)->len));
  compile_expr(c, replacement);
  emit_op(c, OP_STR_RE_LITERAL_REPLACE);
  return true;
}

static bool compile_regexp_exec_truthy_intrinsic(
  sv_compiler_t *c, sv_ast_t *node
) {
  if (!node || node->type != N_CALL || call_has_spread_arg(node) || ast_argc(node) != 1)
    return false;
    
  sv_ast_t *callee = ast_left(node);
  if (!callee || callee->type != N_MEMBER) return false;
  if (member_call_needs_optional_base_guard(callee)) return false;
  if ((callee->flags & 1) || !ast_right(callee) || !ast_str(ast_right(callee))) return false;
  if (is_ident_name(ast_left(callee), "super")) return false;
  if (!is_ident_str(ast_str(ast_right(callee)), ast_len(ast_right(callee)), "exec", 4))
    return false;

  compile_expr(c, ast_left(callee));
  compile_receiver_property_get(c, callee);
  compile_expr(c, ast_arg(node, 0));
  emit_op(c, OP_RE_EXEC_TRUTHY);
  
  return true;
}

bool compile_regexp_exec_discard_intrinsic(
  sv_compiler_t *c, sv_ast_t *node
) {
  if (!node || node->type != N_CALL || call_has_spread_arg(node) ||
      ast_argc(node) != 1)
    return false;

  sv_ast_t *callee = ast_left(node);
  if (!callee || callee->type != N_MEMBER) return false;
  if (member_call_needs_optional_base_guard(callee)) return false;
  if ((callee->flags & 1) || !ast_right(callee) || !ast_str(ast_right(callee))) return false;
  if (is_ident_name(ast_left(callee), "super")) return false;
  if (!is_ident_str(ast_str(ast_right(callee)), ast_len(ast_right(callee)), "exec", 4))
    return false;

  compile_expr(c, ast_left(callee));
  compile_receiver_property_get(c, callee);
  compile_expr(c, ast_arg(node, 0));
  emit_op(c, OP_RE_EXEC_DISCARD);
  return true;
}

void compile_truthy_test_expr(sv_compiler_t *c, sv_ast_t *node) {
  if (compile_regexp_exec_truthy_intrinsic(c, node)) return;
  compile_expr(c, node);
}

static void compile_optional_call_after_setup(
  sv_compiler_t *c, sv_ast_t *call_node,
  sv_call_kind_t kind, bool has_spread, sv_patch_list_t *chain
) {
  int j_do_call = emit_jump(c, OP_JMP_NOT_NULLISH);
  emit_op(c, OP_POP);
  if (sv_call_kind_has_receiver(kind))
    emit_op(c, OP_POP);
  emit_op(c, OP_UNDEF);
  patch_list_add(c, chain, emit_jump(c, OP_JMP));
  patch_jump(c, j_do_call);
  compile_call_emit_invoke(c, call_node, kind, has_spread);
}

static void compile_guarded_member_call(
  sv_compiler_t *c, sv_ast_t *call_node,
  sv_ast_t *member, bool has_spread, bool optional_callee, sv_patch_list_t *chain
) {
  compile_chain_base(c, ast_left(member), chain);
  if (member->type == N_OPTIONAL) emit_chain_short_circuit(c, chain);
  compile_receiver_property_get(c, member);
  if (optional_callee)
    compile_optional_call_after_setup(
      c, call_node, SV_CALL_METHOD, has_spread, chain);
  else
    compile_call_emit_invoke(
      c, call_node, SV_CALL_METHOD, has_spread);
}

static void compile_call_optional(
  sv_compiler_t *c, sv_ast_t *node,
  sv_ast_t *opt_callee, bool has_spread, sv_patch_list_t *chain
) {
  if (ast_right(opt_callee)) {
    compile_guarded_member_call(
      c, node, opt_callee, has_spread, false, chain);
    return;
  }

  sv_ast_t *target = ast_left(opt_callee);
  if (member_call_needs_optional_base_guard(target)) {
    compile_guarded_member_call(
      c, node, target, has_spread, true, chain);
    return;
  }

  if (sv_node_has_optional_base(target)) c->optional_chain = chain;
  sv_call_kind_t kind = compile_call_setup_non_optional(c, target);
  c->optional_chain = NULL;
  compile_optional_call_after_setup(c, node, kind, has_spread, chain);
}

static bool fusion_arg_is_effect_free(sv_compiler_t *c, sv_ast_t *a) {
  if (!a) return false;
  switch (a->type) {
    case N_NUMBER:
    case N_STRING:
    case N_BIGINT:
    case N_BOOL:
    case N_NULL:
    case N_UNDEF:
      return true;
    case N_IDENT: {
      int l = resolve_local(c, ast_str(a), ast_len(a));
      return l >= 0 && c->locals[l].is_const && !c->locals[l].is_tdz;
    }
    default:
      return false;
  }
}

static int fusion_arg_deferred_slot(sv_compiler_t *c, sv_ast_t *a) {
  if (!a || a->type != N_IDENT) return -1;
  int l = resolve_local(c, ast_str(a), ast_len(a));
  if (l < 0 || c->locals[l].is_tdz || c->locals[l].is_const) return -1;
  int slot = local_to_frame_slot(c, l);
  return slot <= UINT16_MAX ? slot : -1;
}

static bool compile_call_try_fused_chain(
  sv_compiler_t *c, sv_ast_t *node, sv_ast_t *callee, bool has_spread
) {
  if (has_spread || c->with_depth != 0) return false;
  if (callee->type != N_CALL) return false;
  if (call_has_spread_arg(callee)) return false;
  if (ast_argc(callee) != 1) return false;
  if (ast_argc(node) > SV_JIT_ARGS_BUF_CAP - 2) return false;
  if (!ast_left(callee)) return false;
  if (ast_left(callee)->type == N_MEMBER || ast_left(callee)->type == N_OPTIONAL) return false;
  if (is_ident_name(ast_left(callee), "super") || is_ident_name(ast_left(callee), "eval")) return false;
  int deferred_slot = -1;
  if (ast_argc(node) == 1)
    deferred_slot = fusion_arg_deferred_slot(c, ast_arg(node, 0));
  if (deferred_slot < 0) {
    for (int i = 0; i < ast_argc(node); i++)
      if (!fusion_arg_is_effect_free(c, ast_arg(node, i))) return false;
  }

  compile_expr(c, ast_left(callee));
  compile_expr(c, ast_arg(callee, 0));
  if (deferred_slot >= 0) {
    emit_op(c, OP_CALL_CALL_SLOT);
    emit_u16(c, (uint16_t)deferred_slot);
    return true;
  }
  for (int i = 0; i < ast_argc(node); i++)
    compile_expr(c, ast_arg(node, i));
  emit_op(c, OP_CALL_CALL);
  emit(c, 1);
  emit(c, (uint8_t)ast_argc(node));
  return true;
}

static bool compile_with_shadowed_eval_call(sv_compiler_t *c, sv_ast_t *node, bool has_spread) {
  if (!has_active_with_scope(c) || !is_ident_name(ast_left(node), "eval")) return false;
  if (resolve_local(c, "eval", 4) != -1 || resolve_upvalue_raw(c, "eval", 4) != -1) return false;

  sv_with_refs_t shadows = {0};
  with_shadows(c, "eval", 4, &shadows);
  if (shadows.count == 0) return false;

  sv_patch_list_t found = {0};
  emit_with_tries(c, &shadows, OP_WITH_TRY_CALL, "eval", 4, 2, &found);
  if (!compile_direct_eval_call(c, node, has_spread)) {
    emit_op(c, OP_UNDEF);
    emit_get_var_plain(c, "eval", 4);
    patch_list_resolve(c, &found);
    compile_call_emit_invoke(c, node, SV_CALL_METHOD, has_spread);
    return true;
  }

  int end_jump = emit_jump(c, OP_JMP);
  patch_list_resolve(c, &found);
  compile_call_emit_invoke(c, node, SV_CALL_METHOD, has_spread);
  patch_jump(c, end_jump);
  return true;
}

void compile_call(sv_compiler_t *c, sv_ast_t *node) {
  sv_patch_list_t *outer = optional_chain_take(c);
  sv_patch_list_t own = {0};
  sv_ast_t *callee = ast_left(node);
  bool has_spread = call_has_spread_arg(node);

  if ((callee->flags & FN_PAREN) && ast_right(callee) && member_call_needs_optional_base_guard(callee)) {
    compile_chain_base(c, ast_left(callee), &own);
    int present = emit_jump(c, callee->type == N_OPTIONAL ? OP_JMP_NOT_NULLISH : OP_JMP);
    patch_list_resolve(c, &own);
    emit_op(c, OP_POP);
    emit_op(c, OP_UNDEF);
    emit_op(c, OP_UNDEF);
    int done = emit_jump(c, OP_JMP);
    patch_jump(c, present);
    compile_receiver_property_get(c, callee);
    patch_jump(c, done);
    compile_call_emit_invoke(c, node, SV_CALL_METHOD, has_spread);
    return;
  }

  if (callee->type == N_OPTIONAL) {
    compile_call_optional(c, node, callee, has_spread, outer ? outer : &own);
    if (own.count) patch_list_resolve(c, &own);
    return;
  }

  if (member_call_needs_optional_base_guard(callee)) {
    compile_guarded_member_call(
      c, node, callee, has_spread, false, outer ? outer : &own);
    if (own.count) patch_list_resolve(c, &own);
    return;
  }

  if (sv_node_has_optional_base(callee)) {
    compile_chain_base(c, callee, outer ? outer : &own);
    compile_call_emit_invoke(c, node, SV_CALL_DIRECT, has_spread);
    if (own.count) patch_list_resolve(c, &own);
    return;
  }

  if (compile_call_is_proto_intrinsic(c, node, has_spread))
    return;

  if (compile_call_array_includes_intrinsic(c, node, has_spread))
    return;

  if (compile_call_char_code_at_intrinsic(c, node, has_spread))
    return;

  if (compile_call_string_intrinsic(c, node, has_spread))
    return;

  if (compile_call_map_template_intrinsic(c, node, has_spread, false))
    return;

  if (compile_call_stable_builtin(c, node, has_spread))
    return;

  if (compile_regexp_literal_exec_intrinsic(c, node, has_spread))
    return;

  if (compile_string_regexp_literal_replace_intrinsic(c, node, has_spread))
    return;

  if (!has_spread && sv_ast_is_match_call(node) && resolve_local(c, "Ant", 3) == -1) {
    sv_ast_t *obj = ast_arg(node, 1);
    sv_ast_t *param = sv_ast_new(c->js, N_IDENT);
    
    ast_set_text(param, "$", 1);
    sv_ast_t *arrow = sv_ast_new(c->js, N_FUNC);
    
    arrow->flags = FN_ARROW;
    ast_set_body(arrow, obj);
    arrow->src_off = obj->src_off; arrow->src_end = obj->src_end;
    
    sv_ast_list_push(c->js, ast_args_mut(arrow), param);
    ast_args_mut(node)->items[1] = arrow;
  }

  if (compile_with_shadowed_eval_call(c, node, has_spread)) return;
  if (compile_direct_eval_call(c, node, has_spread)) return;
  if (compile_call_try_fused_chain(c, node, callee, has_spread)) return;

  sv_call_kind_t kind = compile_call_setup_non_optional(c, callee);
  compile_call_emit_invoke(c, node, kind, has_spread);
}

void compile_new(sv_compiler_t *c, sv_ast_t *node) {
  compile_expr(c, ast_left(node));
  emit_op(c, OP_DUP);
  if (call_spread_is_last_only(node)) {
    int argc = ast_argc(node);
    for (int i = 0; i < argc - 1; i++) compile_expr(c, ast_arg(node, i));
    compile_expr(c, ast_right(ast_arg(node, argc - 1)));
    emit_srcpos(c, node);
    emit_op(c, OP_NEW_SPREAD);
    emit_argc(c, argc);
  } else if (call_has_spread_arg(node)) {
    compile_call_args_array(c, node);
    emit_srcpos(c, node);
    emit_op(c, OP_NEW_APPLY);
    emit_u16(c, 1);
  } else {
    int argc = ast_argc(node);
    for (int i = 0; i < argc; i++)
      compile_expr(c, ast_arg(node, i));
    emit_srcpos(c, node);
    emit_op(c, OP_NEW);
    emit_argc(c, argc);
  }
}
