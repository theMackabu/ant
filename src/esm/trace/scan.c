#include <compat.h> // IWYU pragma: keep

#include <string.h>

#include "tokens.h"
#include "trace_internal.h"

_Pragma("clang attribute push(__attribute__((minsize)), apply_to = function)")

static void scan_node(trace_ctx_t *ctx, const sv_ast_t *node);

static bool scan_bytes_contain(const char *value, uint32_t len, const char *needle) {
  size_t n = strlen(needle);
  if (!value || len < n) return false;
  for (uint32_t i = 0; i + n <= len; i++) if (memcmp(value + i, needle, n) == 0) return true;
  return false;
}

static bool scan_mentions_native_addon(const sv_ast_t *node) {
  if (!node) return false;
  if (node->type == N_STRING &&
      (scan_bytes_contain(ast_str(node), ast_len(node), ".node") || scan_bytes_contain(ast_aux(node)->str, ast_aux(node)->len, ".node")))
    return true;

  const sv_ast_t *child;
  SV_AST_FOR_EACH_CHILD(node, child)
    if (scan_mentions_native_addon(child)) return true;

  return false;
}

static void scan_collect_assigned(trace_ctx_t *ctx, const sv_ast_t *node) {
  if (!node || ctx->oom) return;
  const sv_ast_t *target = NULL;

  if (node->type == N_ASSIGN) target = ast_left(node);
  else if (node->type == N_UPDATE) target = ast_right(node);
  else if ((node->type == N_FOR_IN || node->type == N_FOR_OF || node->type == N_FOR_AWAIT_OF) && ast_left(node) && ast_left(node)->type == N_IDENT)
    target = ast_left(node);

  if (target && target->type == N_IDENT && ast_str(target) && !trace_name_assigned(ctx, ast_str(target), ast_len(target))) {
    trace_name_t *entry = trace_alloc(ctx, sizeof(*entry));
    if (entry) {
      *entry = (trace_name_t){ .name = ast_str(target), .len = ast_len(target) };
      HASH_ADD_KEYPTR(hh, ctx->assigned, entry->name, entry->len, entry);
    }
  }

  const sv_ast_t *child;
  SV_AST_FOR_EACH_CHILD(node, child) scan_collect_assigned(ctx, child);
}

static bool scan_pattern_assigned(trace_ctx_t *ctx, const sv_ast_t *pattern) {
  if (!pattern) return false;
  if (pattern->type == N_IDENT) return ast_str(pattern) && trace_name_assigned(ctx, ast_str(pattern), ast_len(pattern));
  if (scan_pattern_assigned(ctx, ast_left(pattern)) || (pattern->type != N_ASSIGN_PAT && scan_pattern_assigned(ctx, ast_right(pattern)))) return true;
  for (int i = 0; i < ast_argc(pattern); i++) if (scan_pattern_assigned(ctx, ast_arg(pattern, i))) return true;
  return false;
}

static void scan_push_dep(trace_ctx_t *ctx, trace_sink_t sink, const char *spec, uint32_t offset, bool edge) {
  if (!trace_grow((void **)&ctx->deps, ctx->dep_count, &ctx->dep_cap, sizeof(*ctx->deps))) {
    ctx->oom = true;
    return;
  }
  char *copy = trace_strndup(ctx, spec, strlen(spec));
  if (!copy) return;

  ctx->deps[ctx->dep_count++] = (trace_dep_t){
    .spec = copy,
    .offset = offset,
    .sink = sink,
    .is_require = sink == TRACE_SINK_REQUIRE || sink == TRACE_SINK_RESOLVE,
    .lenient = sink != TRACE_SINK_STATIC && sink != TRACE_SINK_IMPORT && sink != TRACE_SINK_REQUIRE,
    .optional = ctx->try_depth > 0,
    .edge = edge,
  };
}

typedef struct {
  trace_sink_t sink;
  uint32_t offset;
} scan_expand_t;

static bool scan_emit_expanded(trace_ctx_t *ctx, const char *spec, bool relative, void *user) {
  scan_expand_t *e = user;
  scan_push_dep(ctx, TRACE_SINK_EXPANDED, spec, e->offset, relative);
  if (ctx->oom) return false;
  ctx->deps[ctx->dep_count - 1].is_require = e->sink == TRACE_SINK_REQUIRE || e->sink == TRACE_SINK_RESOLVE;
  return true;
}

static const char *scan_sink_label(trace_sink_t sink) {
  switch (sink) {
  case TRACE_SINK_REQUIRE: return "require() with a non-constant specifier";
  case TRACE_SINK_IMPORT: return "import() with a non-constant specifier";
  case TRACE_SINK_WORKER: return "new Worker() with a non-constant path";
  case TRACE_SINK_FORK: return "child_process.fork() with a non-constant path";
  default: return NULL;
  }
}

static void scan_warn_untraced(trace_ctx_t *ctx, trace_sink_t sink, uint32_t offset) {
  uint32_t line = trace_source_line(ctx, offset);
  const char *label = scan_sink_label(sink);
  if (!label) return;
  if (ctx->try_depth > 0) trace_warn_deferred(ctx,
    "%s:%u: %s is not traced inside try/catch; it will fail at runtime unless the target is bundled",
    ctx->file, line, label);
  else trace_warn(ctx,
    "%s:%u: %s is not traced; it will fail at runtime unless the target is bundled",
    ctx->file, line, label);
}

static bool scan_try_native(trace_ctx_t *ctx) {
  int native = trace_register_native_package(ctx, ctx->file, false);
  if (native < 0) {
    ctx->oom = true;
    return false;
  }
  if (native > 0) ctx->native_fallback_available = true;
  return native > 0;
}

static void scan_sink(trace_ctx_t *ctx, trace_sink_t sink, trace_value_t value, const sv_ast_t *arg, uint32_t offset) {
  bool loader = sink == TRACE_SINK_REQUIRE || sink == TRACE_SINK_RESOLVE || sink == TRACE_SINK_IMPORT;
  bool resolved = value.kind == TRACE_VALUE_STRING || value.kind == TRACE_VALUE_URL;
  bool native = false;
  bool unresolved = !resolved || value.partial;

  for (uint8_t i = 0; resolved && i < value.count; i++) {
    const char *alt = value.alts[i];
    bool computed_path = value.kind == TRACE_VALUE_URL || value.located;

    if (!trace_alt_has_hole(alt)) {
      scan_push_dep(ctx, sink, alt, offset, !computed_path);
      continue;
    }
    if (loader && trace_has_suffix(alt, ".node")) {
      native = true;
      continue;
    }

    scan_expand_t expand = { sink, offset };
    if (trace_expand_pattern(ctx, alt, scan_emit_expanded, &expand) <= 0) unresolved = true;
  }

  if (!native && unresolved && loader && scan_mentions_native_addon(arg)) native = true;
  if (native && scan_try_native(ctx)) return;
  if (unresolved || native) scan_warn_untraced(ctx, sink, offset);
}

static trace_value_t scan_eval_arg(trace_ctx_t *ctx, const sv_ast_t *call, int index) {
  return ast_argc(call) > index ? trace_eval(ctx, ast_arg(call, index)) : trace_unknown();
}

static void scan_asset(trace_ctx_t *ctx, const sv_ast_t *node) {
  if (ast_argc(node) < 2) return;
  trace_value_t url = trace_eval(ctx, node);
  if (url.kind != TRACE_VALUE_URL || !url.located) return;

  const sv_ast_t *spec = ast_arg(node, 0);
  if (spec && spec->type == N_STRING && ast_str(spec)) {
    trace_value_t literal = trace_string(ctx, ast_str(spec), ast_len(spec));
    scan_sink(ctx, TRACE_SINK_ASSET, literal, spec, node->src_off);
  } else scan_sink(ctx, TRACE_SINK_ASSET, url, spec, node->src_off);
}

static void scan_call_sinks(trace_ctx_t *ctx, const sv_ast_t *node, bool construct) {
  trace_value_t callee = trace_eval(ctx, ast_left(node));
  if (callee.kind != TRACE_VALUE_FUNC) return;
  trace_sink_t sink = trace_func_sink(callee.id);

  switch (sink) {
  case TRACE_SINK_REQUIRE:
  case TRACE_SINK_RESOLVE:
  case TRACE_SINK_FORK:
    if (!construct && ast_argc(node)) scan_sink(ctx, sink, scan_eval_arg(ctx, node, 0), ast_arg(node, 0), node->src_off);
    break;
  case TRACE_SINK_WORKER:
    if (construct && ast_argc(node)) scan_sink(ctx, sink, scan_eval_arg(ctx, node, 0), ast_arg(node, 0), node->src_off);
    break;
  case TRACE_SINK_ASSET:
    if (construct) scan_asset(ctx, node);
    break;
  default:
    break;
  }
}

static void scan_list(trace_ctx_t *ctx, const sv_ast_list_t *list) {
  for (int i = 0; i < list->count; i++) scan_node(ctx, list->items[i]);
}

static void scan_children(trace_ctx_t *ctx, const sv_ast_t *node) {
  scan_node(ctx, ast_left(node));
  scan_node(ctx, ast_right(node));
  scan_node(ctx, ast_cond(node));
  scan_node(ctx, ast_body(node));
  scan_node(ctx, ast_init(node));
  scan_node(ctx, ast_update(node));
  scan_list(ctx, ast_args(node));
}

static trace_scope_t *scan_var_scope(trace_ctx_t *ctx, const sv_ast_t *var) {
  return var->var_kind == SV_VAR_VAR ? trace_function_scope(ctx) : ctx->scope;
}

static void scan_bind_var(trace_ctx_t *ctx, const sv_ast_t *var) {
  trace_scope_t *scope = scan_var_scope(ctx, var);
  for (int i = 0; i < ast_argc(var); i++) {
    const sv_ast_t *decl = ast_arg(var, i);
    if (!decl || decl->type != N_VARDECL) continue;
    bool stable = var->var_kind == SV_VAR_CONST || !scan_pattern_assigned(ctx, ast_left(decl));
    trace_value_t value = stable && ast_right(decl) ? trace_eval(ctx, ast_right(decl)) : trace_unknown();
    trace_bind_pattern(ctx, scope, ast_left(decl), value);
  }
}

static void scan_bind_import(trace_ctx_t *ctx, const sv_ast_t *decl) {
  const sv_ast_t *source = ast_right(decl);
  trace_value_t module = source && source->type == N_STRING && ast_str(source)
    ? trace_import_value(ctx, ast_str(source), ast_len(source))
    : trace_unknown();

  for (int i = 0; i < ast_argc(decl); i++) {
    const sv_ast_t *spec = ast_arg(decl, i);
    if (!spec || !ast_right(spec)) continue;
    trace_value_t value = trace_unknown();
    if (spec->flags & 3) value = module;
    else if (ast_left(spec) && ast_str(ast_left(spec))) value = trace_member(ctx, module, ast_str(ast_left(spec)), ast_len(ast_left(spec)));
    trace_bind_pattern(ctx, ctx->scope, ast_right(spec), value);
  }
}

static const sv_ast_t *scan_declaration(const sv_ast_t *stmt) {
  if (stmt && stmt->type == N_EXPORT && (stmt->flags & (EX_DECL | EX_DEFAULT))) return ast_left(stmt);
  return stmt;
}

static void scan_hoist_vars(trace_ctx_t *ctx, trace_scope_t *scope, const sv_ast_t *node) {
  if (!node || node->type == N_FUNC || node->type == N_CLASS) return;
  if (node->type == N_VAR && node->var_kind == SV_VAR_VAR)
    for (int i = 0; i < ast_argc(node); i++) {
      const sv_ast_t *decl = ast_arg(node, i);
      if (decl && decl->type == N_VARDECL) trace_bind_pattern(ctx, scope, ast_left(decl), trace_unknown());
    }

  const sv_ast_t *children[] = { ast_left(node), ast_right(node), ast_body(node), ast_init(node), ast_catch_body(node), ast_finally_body(node) };
  for (size_t i = 0; i < sizeof(children) / sizeof(*children); i++) scan_hoist_vars(ctx, scope, children[i]);
  if (node->type != N_CALL && node->type != N_NEW) for (int i = 0; i < ast_argc(node); i++) scan_hoist_vars(ctx, scope, ast_arg(node, i));
}

static void scan_predeclare(trace_ctx_t *ctx, const sv_ast_list_t *body) {
  for (int i = 0; i < body->count; i++) {
    const sv_ast_t *stmt = scan_declaration(body->items[i]);
    if (!stmt) continue;
    if ((stmt->type == N_FUNC || stmt->type == N_CLASS) && ast_str(stmt) && ast_len(stmt))
      trace_declare(ctx, ctx->scope, ast_str(stmt), ast_len(stmt), trace_unknown());
    else if (stmt->type == N_VAR && stmt->var_kind != SV_VAR_VAR)
      for (int j = 0; j < ast_argc(stmt); j++) {
        const sv_ast_t *decl = ast_arg(stmt, j);
        if (decl && decl->type == N_VARDECL) trace_bind_pattern(ctx, ctx->scope, ast_left(decl), trace_unknown());
      }
  }

  for (int i = 0; i < body->count; i++) {
    const sv_ast_t *stmt = scan_declaration(body->items[i]);
    if (!stmt) continue;
    if (stmt->type == N_VAR) scan_bind_var(ctx, stmt);
    else if (stmt->type == N_IMPORT_DECL) scan_bind_import(ctx, stmt);
  }
}

static void scan_body(trace_ctx_t *ctx, const sv_ast_list_t *body, bool function) {
  if (function) for (int i = 0; i < body->count; i++) scan_hoist_vars(ctx, ctx->scope, body->items[i]);
  scan_predeclare(ctx, body);
  scan_list(ctx, body);
}

static void scan_block(trace_ctx_t *ctx, const sv_ast_list_t *body) {
  trace_scope_push(ctx, false);
  scan_body(ctx, body, false);
  trace_scope_pop(ctx);
}

static void scan_function(trace_ctx_t *ctx, const sv_ast_t *fn) {
  trace_scope_push(ctx, true);
  if (ast_str(fn) && ast_len(fn) && !(fn->flags & FN_ARROW)) trace_declare(ctx, ctx->scope, ast_str(fn), ast_len(fn), trace_unknown());

  for (int i = 0; i < ast_argc(fn); i++) {
    const sv_ast_t *param = ast_arg(fn, i);
    trace_bind_pattern(ctx, ctx->scope, param, trace_unknown());
    if (param && param->type == N_ASSIGN_PAT) scan_node(ctx, ast_right(param));
  }

  if (ast_body(fn) && ast_body(fn)->type == N_BLOCK) scan_body(ctx, ast_args(ast_body(fn)), true);
  else scan_node(ctx, ast_body(fn));

  trace_scope_pop(ctx);
}

static void scan_branch(trace_ctx_t *ctx, const sv_ast_t *cond, const sv_ast_t *then, const sv_ast_t *otherwise) {
  scan_node(ctx, cond);
  trace_value_t v = trace_eval(ctx, cond);
  bool truth;

  if (trace_value_truthy(&v, &truth)) {
    scan_node(ctx, truth ? then : otherwise);
    return;
  }

  scan_node(ctx, then);
  scan_node(ctx, otherwise);
}

static void scan_logical(trace_ctx_t *ctx, const sv_ast_t *node) {
  scan_node(ctx, ast_left(node));
  if (node->op == TOK_LAND || node->op == TOK_LOR) {
    trace_value_t left = trace_eval(ctx, ast_left(node));
    bool truth;
    if (trace_value_truthy(&left, &truth) && truth == (node->op == TOK_LOR)) return;
  }
  scan_node(ctx, ast_right(node));
}

static void scan_for_of(trace_ctx_t *ctx, const sv_ast_t *node) {
  trace_scope_push(ctx, false);
  scan_node(ctx, ast_right(node));

  trace_value_t items = trace_eval(ctx, ast_right(node));
  trace_value_t item = items.kind == TRACE_VALUE_LIST ? items : trace_unknown();
  if (item.kind == TRACE_VALUE_LIST) item.kind = TRACE_VALUE_STRING;

  const sv_ast_t *left = ast_left(node);
  if (left && left->type == N_VAR) {
    bool stable = left->var_kind == SV_VAR_CONST;
    for (int i = 0; i < ast_argc(left); i++) {
      const sv_ast_t *decl = ast_arg(left, i);
      if (decl && decl->type == N_VARDECL)
        trace_bind_pattern(ctx, scan_var_scope(ctx, left), ast_left(decl), node->type == N_FOR_OF && stable ? item : trace_unknown());
    }
  }

  scan_node(ctx, ast_body(node));
  trace_scope_pop(ctx);
}

static void scan_try(trace_ctx_t *ctx, const sv_ast_t *node) {
  ctx->try_depth++;
  scan_node(ctx, ast_body(node));
  ctx->try_depth--;

  trace_scope_push(ctx, false);
  trace_bind_pattern(ctx, ctx->scope, ast_catch_param(node), trace_unknown());
  scan_node(ctx, ast_catch_body(node));
  trace_scope_pop(ctx);

  scan_node(ctx, ast_finally_body(node));
}

static void scan_class(trace_ctx_t *ctx, const sv_ast_t *node) {
  scan_node(ctx, ast_left(node));
  for (int i = 0; i < ast_argc(node); i++) {
    const sv_ast_t *member = ast_arg(node, i);
    if (!member) continue;
    if (member->type == N_STATIC_BLOCK) scan_block(ctx, ast_args(member));
    else {
      if (member->flags & FN_COMPUTED) scan_node(ctx, ast_left(member));
      scan_node(ctx, ast_right(member));
    }
  }
}

static void scan_static_source(trace_ctx_t *ctx, const sv_ast_t *source, uint32_t offset) {
  if (source && source->type == N_STRING && ast_str(source)) {
    trace_value_t literal = trace_string(ctx, ast_str(source), ast_len(source));
    const char *text;
    if (trace_value_exact(&literal, &text)) scan_push_dep(ctx, TRACE_SINK_STATIC, text, offset, true);
  }
}

static void scan_node(trace_ctx_t *ctx, const sv_ast_t *node) {
  if (!node || ctx->oom) return;

  switch (node->type) {
  case N_FUNC:
    scan_function(ctx, node);
    return;
  case N_CLASS:
    scan_class(ctx, node);
    return;
  case N_BLOCK:
    scan_block(ctx, ast_args(node));
    return;
  case N_VAR:
    scan_bind_var(ctx, node);
    for (int i = 0; i < ast_argc(node); i++) if (ast_arg(node, i)) scan_node(ctx, ast_right(ast_arg(node, i)));
    return;
  case N_IF:
    scan_branch(ctx, ast_cond(node), ast_left(node), ast_right(node));
    return;
  case N_TERNARY:
    scan_branch(ctx, ast_cond(node), ast_left(node), ast_right(node));
    return;
  case N_BINARY:
    scan_logical(ctx, node);
    return;
  case N_TRY:
    scan_try(ctx, node);
    return;
  case N_FOR_IN:
  case N_FOR_OF:
  case N_FOR_AWAIT_OF:
    scan_for_of(ctx, node);
    return;
  case N_FOR:
    trace_scope_push(ctx, false);
    scan_children(ctx, node);
    trace_scope_pop(ctx);
    return;
  case N_SWITCH:
    scan_node(ctx, ast_cond(node));
    trace_scope_push(ctx, false);
    for (int i = 0; i < ast_argc(node); i++) {
      const sv_ast_t *c = ast_arg(node, i);
      if (!c) continue;
      scan_node(ctx, ast_left(c));
      scan_body(ctx, ast_args(c), false);
    }
    trace_scope_pop(ctx);
    return;
  case N_IMPORT_DECL:
    scan_static_source(ctx, ast_right(node), node->src_off);
    return;
  case N_EXPORT:
    if (node->flags & EX_FROM) scan_static_source(ctx, ast_right(node), node->src_off);
    scan_node(ctx, ast_left(node));
    return;
  case N_IMPORT:
    if (ast_right(node)) scan_sink(ctx, TRACE_SINK_IMPORT, trace_eval(ctx, ast_right(node)), ast_right(node), node->src_off);
    scan_children(ctx, node);
    return;
  case N_CALL:
    scan_call_sinks(ctx, node, false);
    scan_children(ctx, node);
    return;
  case N_NEW:
    scan_call_sinks(ctx, node, true);
    scan_children(ctx, node);
    return;
  default:
    scan_children(ctx, node);
    scan_node(ctx, ast_catch_param(node));
    scan_node(ctx, ast_catch_body(node));
    scan_node(ctx, ast_finally_body(node));
    return;
  }
}

static const sv_ast_list_t *scan_program_body(const sv_ast_t *program, bool cjs_wrapped) {
  if (!cjs_wrapped || ast_argc(program) < 1) return ast_args(program);
  const sv_ast_t *wrapper = ast_arg(program, 0);
  if (wrapper && wrapper->type == N_FUNC && ast_body(wrapper) && ast_body(wrapper)->type == N_BLOCK) return ast_args(ast_body(wrapper));
  return ast_args(program);
}

bool trace_scan_module(trace_ctx_t *ctx, const sv_ast_t *program, bool cjs_wrapped) {
  ctx->scope = NULL;
  ctx->assigned = NULL;
  ctx->try_depth = 0;

  scan_collect_assigned(ctx, program);
  trace_scope_push(ctx, true);
  scan_body(ctx, scan_program_body(program, cjs_wrapped), true);
  trace_scope_pop(ctx);

  HASH_CLEAR(hh, ctx->assigned);
  ctx->scope = NULL;

  return !ctx->oom;
}

#pragma clang attribute pop
