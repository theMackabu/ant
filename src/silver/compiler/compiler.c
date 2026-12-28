#include "private/scope.h"

static bool eval_source_may_mention(const char *source, size_t len, const char *word, size_t word_len) {
  if (len > 64) return true;
  const char *end = source + len;
  
  for (const char *at = source; (size_t)(end - at) >= word_len; at++) {
    at = memchr(at, word[0], (size_t)(end - at) - word_len + 1);
    if (!at) return false;
    if (memcmp(at, word, word_len) == 0) return true;
  }
  
  return false;
}

uint16_t sv_eval_scope_bits(const sv_eval_scope_flags_t *flags) {
  uint16_t bits = 0;
  if (flags->this_binding) bits |= SV_EVAL_SCOPE_THIS_BINDING;
  if (flags->super_binding) bits |= SV_EVAL_SCOPE_SUPER_BINDING;
  if (flags->is_static) bits |= SV_EVAL_SCOPE_STATIC;
  if (flags->no_arguments) bits |= SV_EVAL_SCOPE_NO_ARGUMENTS;
  if (flags->has_with) bits |= SV_EVAL_SCOPE_ENV_BOUND;
  if (flags->has_private) bits |= SV_EVAL_SCOPE_PRIVATE;
  return bits;
}

uint16_t sv_eval_frame_shadow_bits(
  ant_t *js, const sv_frame_t *frame, const sv_eval_scope_t *layout, const char *source, size_t len
) {
  bool escaped = len <= 64 && memchr(source, '\\', len) != NULL;
  uint16_t bits = layout->eval_bits;

  if ((escaped || eval_source_may_mention(source, len, "undefined", 9)) && sv_eval_scope_shadows_global(js, frame, layout, "undefined", 9))
    bits |= SV_EVAL_SHADOWS_UNDEFINED;
  if ((escaped || eval_source_may_mention(source, len, "globalThis", 10)) && sv_eval_scope_shadows_global(js, frame, layout, "globalThis", 10))
    bits |= SV_EVAL_SHADOWS_GLOBAL_THIS;

  return bits;
}

uint16_t sv_eval_shadow_bits(ant_t *js, const js_eval_scope_t *scope, const char *source, size_t len) {
  ant_value_t eval_env = scope->env;
  if (!source || !is_object_type(eval_env) || eval_env == js->global) return 0;
  bool escaped = len <= 64 && memchr(source, '\\', len) != NULL;
  uint16_t bits = scope->layout ? scope->layout->eval_bits : sv_eval_scope_bits(sv_eval_env_flags(eval_env));
  
  if ((escaped || eval_source_may_mention(source, len, "undefined", 9)) && sv_eval_env_shadows_global(js, eval_env, "undefined", 9))
    bits |= SV_EVAL_SHADOWS_UNDEFINED;
  if ((escaped || eval_source_may_mention(source, len, "globalThis", 10)) && sv_eval_env_shadows_global(js, eval_env, "globalThis", 10))
    bits |= SV_EVAL_SHADOWS_GLOBAL_THIS;
  if (__builtin_expect(bits & (SV_EVAL_SCOPE_PRIVATE | SV_EVAL_SCOPE_THIS_BINDING), 0)) {
    if ((bits & SV_EVAL_SCOPE_PRIVATE) && memchr(source, '#', len)) bits |= SV_EVAL_SCOPE_ENV_BOUND;
    if (
      (bits & SV_EVAL_SCOPE_THIS_BINDING) && eval_source_may_mention(source, len, "super", 5) &&
      sv_eval_env_shadows_global(js, eval_env, SV_FIELD_THUNK_NAME, SV_FIELD_THUNK_LEN)
    ) bits |= SV_EVAL_SCOPE_FIELD_THUNK;
  }
    
  return bits & (uint16_t)~SV_EVAL_SCOPE_PRIVATE;
}

static void report_out_of_memory(ant_t *js, const sv_compiler_t *root) {
  if (!root->oom_raised) return;
  Ant_Exception_Clear(js);
  Ant_Error_CreateOutOfMemory(js);
}

static bool program_uses_new_target(const sv_ast_t *program) {
  if (program->flags & FN_SCOPE_FACTS) {
    if (program->flags & FN_DIRECT_EVAL) return true;
  } else if (ast_contains_direct_eval(program)) return true;
  return
    sv_program_has_syntax(program, SV_PROGRAM_NEW_TARGET | SV_PROGRAM_SUPER) &&
    ast_references_new_target(program);
}

sv_func_t *sv_compile(
  ant_t *js, sv_ast_t *program, sv_compile_mode_t mode,
  const char *source, ant_offset_t source_len, uint16_t eval_shadows, ant_value_t eval_env
) {
  if (!program || program->type != N_PROGRAM) return NULL;
  if (
    mode != SV_COMPILE_EVAL_FUNCTION && sv_program_has_syntax(program, SV_PROGRAM_NEW_TARGET) &&
    ast_contains_lexical_new_target(program)
  ) {
    js_mkerr_typed(js, JS_ERR_SYNTAX, "new.target is only valid in functions");
    return NULL;
  }

  if (sv_compile_mode_is_eval(mode) && sv_program_has_syntax(program, SV_PROGRAM_SUSPEND)) {
    const sv_ast_t *offender = NULL;
    for (int i = 0; i < ast_argc(program); i++)
      if (ast_contains_direct_suspend(ast_arg(program, i), &offender)) break;

    if (offender) {
      js_mkerr_typed(js, JS_ERR_SYNTAX,
        offender->type == N_AWAIT ? "await is only valid in async functions and the top level bodies of modules" :
        offender->type == N_FOR_AWAIT_OF ? "Unexpected reserved word" :
        "yield is only valid in generator functions");
      return NULL;
    }
  }
  
  if (sv_debug_unlikely(SV_DEBUG_COMPILE)) fprintf(
    stderr, "[compile] start kind=program mode=%d len=%u body=%d strict=%d\n",
    (int)mode, (unsigned)source_len,
    ast_argc(program), (program->flags & FN_PARSE_STRICT) != 0 ? 1 : 0
  );
  
  static const char *k_top_name_script = "<script>";
  static const char *k_top_name_module = "<module>";
  static const char *k_top_name_eval   = "<eval>";
  static const char *k_top_name_repl   = "<repl>";
  const        char *top_name          = k_top_name_script;
  
  switch (mode) {
    case SV_COMPILE_MODULE: top_name = k_top_name_module; break;
    case SV_COMPILE_EVAL_FUNCTION:
    case SV_COMPILE_EVAL:   top_name = k_top_name_eval; break;
    case SV_COMPILE_REPL:   top_name = k_top_name_repl; break;
    case SV_COMPILE_SCRIPT:
    default:                top_name = k_top_name_script; break;
  }

  sv_ast_t *top_fn = sv_ast_new(js, N_FUNC);
  if (!top_fn) return NULL;

  ast_set_text(top_fn, top_name, (uint32_t)strlen(top_name));
  top_fn->src_off = 0;
  top_fn->src_end = (source_len > 0) ? (uint32_t)source_len : 0;
  ast_set_body(top_fn, sv_ast_new(js, N_BLOCK));
  *ast_args_mut(ast_body(top_fn)) = *ast_args(program);
  top_fn->flags |= program->flags & (FN_SCOPE_FACTS | FN_DIRECT_EVAL | FN_OWN_YIELD);
  
  if (sv_compile_mode_is_eval(mode) && program_uses_new_target(program)) top_fn->flags |= FN_USES_NEW_TARGET;

  sv_code_unit_t *unit = sv_compile_mode_is_eval(mode) || mode == SV_COMPILE_REPL ? sv_code_unit_begin(js) : NULL;
  const char *text = copy_source_text(js, source, source_len);
  
  if (!text && source && source_len > 0) {
    sv_code_unit_finish(unit);
    sv_code_unit_unpin(unit);
    return NULL;
  }

  sv_compiler_t root;
  sv_type_seed_t type_seed;
  sv_compile_ctx_init_root(
    &root, js, js->filename, text,
    source_len, mode,
    (program->flags & FN_PARSE_STRICT) != 0, NULL
  );
  root.type_seed = &type_seed;
  
  root.eval_shadows_undefined = (eval_shadows & SV_EVAL_SHADOWS_UNDEFINED) != 0;
  root.eval_shadows_global_this = (eval_shadows & SV_EVAL_SHADOWS_GLOBAL_THIS) != 0;
  root.eval_this_binding = (eval_shadows & SV_EVAL_SCOPE_THIS_BINDING) != 0;
  root.eval_field_thunk = (eval_shadows & SV_EVAL_SCOPE_FIELD_THUNK) != 0;
  root.eval_super_binding = (eval_shadows & SV_EVAL_SCOPE_SUPER_BINDING) != 0;
  root.is_static = (eval_shadows & SV_EVAL_SCOPE_STATIC) != 0;
  root.eval_no_arguments = (eval_shadows & SV_EVAL_SCOPE_NO_ARGUMENTS) != 0;
  root.pauses = mode == SV_COMPILE_MODULE && sv_program_has_syntax(program, SV_PROGRAM_PAUSES);
  if (sv_compile_mode_is_eval(mode)) {
    root.eval_env = eval_env;
    const sv_eval_scope_flags_t *scope_flags = sv_eval_env_flags(eval_env);
    root.eval_with = scope_flags->has_with;
    root.eval_private = scope_flags->has_private;
  }
  
  root.line_table = sv_compile_ctx_build_line_table(root.source, source_len);
  sv_func_t *func = compile_function_body(&root, top_fn, mode);
  report_out_of_memory(js, &root);
  if (func && unit) {
    sv_func_metadata_t *metadata = sv_func_metadata(func);
    unit->eval_arguments = (uint8_t)(
      (root.eval_reads_arguments ? SV_EVAL_READS_ARGUMENTS : 0) |
      (root.eval_writes_names ? SV_EVAL_WRITES_NAMES : 0));
    unit->eval_leaf =
      sv_compile_mode_is_eval(mode) && !root.eval_reads_arguments && unit->funcs == func && !func->unit_next &&
      (!metadata || !metadata->eval_var_count);
  }
  free(root.line_table);
  sv_code_unit_finish(unit);
  
  if (sv_debug_unlikely(SV_DEBUG_COMPILE)) fprintf(
    stderr, "[compile] end kind=program mode=%d thrown=%d func=%p\n",
    (int)mode, Ant_Exception_Pending(js) ? 1 : 0, (void *)func
  );
  
  if (Ant_Exception_Pending(js) || !func) {
    sv_code_unit_unpin(unit);
    return NULL;
  }
  return func;
}

sv_func_t *sv_compile_function(ant_t *js, const sv_function_parts_t *parts) {
  if (sv_debug_unlikely(SV_DEBUG_COMPILE)) fprintf(
    stderr, "[compile] start kind=function len=%u async=%d generator=%d\n",
    (unsigned)parts->len, parts->is_async ? 1 : 0, parts->is_generator ? 1 : 0
  );

  code_arena_mark_t parse_mark = parse_arena_mark(js);
  sv_ast_t *func_node = sv_parse_function_parts(js, parts);
  if (!func_node) {
    parse_arena_rewind(js, parse_mark);
    return NULL;
  }

  sv_code_unit_t *unit = sv_code_unit_begin(js);
  const char *text = copy_source_text(js, parts->text, parts->len);
  
  if (!text) {
    sv_code_unit_finish(unit);
    sv_code_unit_unpin(unit);
    parse_arena_rewind(js, parse_mark);
    return NULL;
  }

  sv_compiler_t root;
  sv_type_seed_t type_seed;
  sv_compile_ctx_init_root(&root, js, js->filename, text, parts->len, SV_COMPILE_SCRIPT, false, NULL);
  root.type_seed = &type_seed;
  
  root.allows_new_target = true;
  root.function_ctor_root = true;
  root.line_table = sv_compile_ctx_build_line_table(root.source, parts->len);
  sv_func_t *func = compile_function_body(&root, func_node, SV_COMPILE_SCRIPT);
  report_out_of_memory(js, &root);
  
  free(root.line_table);
  sv_code_unit_finish(unit);
  parse_arena_rewind(js, parse_mark);

  if (sv_debug_unlikely(SV_DEBUG_COMPILE)) fprintf(
    stderr, "[compile] end kind=function thrown=%d func=%p\n",
    Ant_Exception_Pending(js) ? 1 : 0, (void *)func
  );
    
  if (Ant_Exception_Pending(js) || !func) {
    sv_code_unit_unpin(unit);
    return NULL;
  }
  return func;
}

sv_func_t *sv_compile_function_with_params(
  ant_t *js,
  const sv_param_t *params,
  int param_count,
  const char *body,
  size_t body_len,
  bool is_async
) {
  if (sv_debug_unlikely(SV_DEBUG_COMPILE)) fprintf(
    stderr, "[compile] start kind=function-with-params len=%u params=%d async=%d\n",
    (unsigned)body_len, param_count, is_async ? 1 : 0
  );

  if (!body) {
    body = "";
    body_len = 0;
  }

  bool parse_strict = sv_vm_is_strict(js->vm);
  code_arena_mark_t parse_mark = parse_arena_mark(js);
  sv_ast_t *program = sv_parse_function_body(js, body, (ant_offset_t)body_len, parse_strict);
  
  if (!program) {
    parse_arena_rewind(js, parse_mark);
    return NULL;
  }

  if (program->flags & FN_MODULE_SYNTAX) {
    js_mkerr_typed(js, JS_ERR_SYNTAX, "Cannot use import/export syntax in CommonJS");
    parse_arena_rewind(js, parse_mark);
    return NULL;
  }

  static const char *k_top_name_function = "<function>";
  static const char *k_top_name_async_function = "<async function>";
  const char *top_name = is_async ? k_top_name_async_function : k_top_name_function;

  sv_ast_t *top_fn = sv_ast_new(js, N_FUNC);
  if (!top_fn) {
    parse_arena_rewind(js, parse_mark);
    return NULL;
  }

  ast_set_text(top_fn, top_name, (uint32_t)strlen(top_name));
  top_fn->src_off = 0;
  top_fn->src_end = (body_len > 0) ? (uint32_t)body_len : 0;
  if (is_async) top_fn->flags |= FN_ASYNC;

  for (int i = 0; i < param_count; i++) {
    const char *name = (params && params[i].name) ? params[i].name : "";
    size_t name_len = 0;
    if (params && params[i].name) {
      name_len = params[i].len ? params[i].len : strlen(name);
    }

    sv_ast_t *ident = sv_ast_new(js, N_IDENT);
    if (!ident) {
      parse_arena_rewind(js, parse_mark);
      return NULL;
    }

    ast_set_text(ident, name, (uint32_t)name_len);
    sv_ast_list_push(js, ast_args_mut(top_fn), ident);
  }

  ast_set_body(top_fn, sv_ast_new(js, N_BLOCK));
  if (!ast_body(top_fn)) {
    parse_arena_rewind(js, parse_mark);
    return NULL;
  }
  
  *ast_args_mut(ast_body(top_fn)) = *ast_args(program);
  top_fn->flags |= program->flags & (FN_SCOPE_FACTS | FN_DIRECT_EVAL | FN_OWN_YIELD | FN_USES_ARGS);
  const char *text = copy_source_text(js, body, (ant_offset_t)body_len);
  if (!text && body && body_len > 0) {
    parse_arena_rewind(js, parse_mark);
    return NULL;
  }

  sv_compiler_t root;
  sv_type_seed_t type_seed;
  
  sv_compile_ctx_init_root(
    &root, js, js->filename, text,
    (ant_offset_t)body_len, SV_COMPILE_SCRIPT,
    (program->flags & FN_PARSE_STRICT) != 0, NULL
  );
  root.type_seed = &type_seed;
  
  root.allows_new_target = true;
  root.line_table = sv_compile_ctx_build_line_table(root.source, (ant_offset_t)body_len);
  if ((top_fn->flags & FN_DIRECT_EVAL) && ast_literal_eval_mentions_arguments(&root, ast_body(top_fn))) top_fn->flags |= FN_USES_ARGS;
  sv_func_t *func = compile_function_body(&root, top_fn, SV_COMPILE_SCRIPT);
  report_out_of_memory(js, &root);
  
  free(root.line_table);
  parse_arena_rewind(js, parse_mark);
  
  if (sv_debug_unlikely(SV_DEBUG_COMPILE)) fprintf(
    stderr, "[compile] end kind=function-with-params thrown=%d func=%p\n",
    Ant_Exception_Pending(js) ? 1 : 0, (void *)func
  );
  
  if (Ant_Exception_Pending(js) || !func) return NULL;
  return func;
}
