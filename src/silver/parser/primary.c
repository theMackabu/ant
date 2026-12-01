#include "numbers.h"
#include "parser_internal.h"

static void template_set_raw(sv_parser_t *p, sv_ast_t *s, const uint8_t *in, size_t start, size_t end) {
  ast_set_aux(s, (const char *)&in[start], (uint32_t)(end - start));
  if (!memchr(in + start, '\r', end - start)) return;

  uint8_t *raw = parse_arena_bump(p->js, end - start);
  if (!raw) {
    (void)SV_MKERR(p->js, "oom");
    return;
  }

  size_t n = 0;
  for (size_t i = start; i < end; i++) {
    raw[n++] = in[i] == '\r' ? '\n' : in[i];
    if (in[i] == '\r' && i + 1 < end && in[i + 1] == '\n') i++;
  }
  
  ast_set_aux(s, (const char *)raw, (uint32_t)n);
}

static sv_tpl_cooked_t decode_template_segment(sv_parser_t *p, const uint8_t *in, size_t start, size_t end) {
  sv_tpl_cooked_t outv = { .str = NULL, .len = 0, .ok = true, .valid_cooked = true };
  size_t raw_len = (end > start) ? (end - start) : 0;
  
  if (raw_len == 0) {
    outv.str = "";
    return outv;
  }

  uint8_t *out = parse_arena_bump(p->js, raw_len);
  if (!out) {
    (void)SV_MKERR(p->js, "oom");
    outv.ok = false;
    return outv;
  }

  size_t out_len = 0;
  for (size_t i = start; i < end; i++) {
    if (in[i] == '\r') {
      out[out_len++] = '\n';
      if (i + 1 < end && in[i + 1] == '\n') i++;
      continue;
    }
    
    if (in[i] != '\\' || i + 1 >= end) {
      out[out_len++] = in[i];
      continue;
    }
    
    uint8_t flags = 0;
    uint8_t escape_char = in[i + 1];
    i += 1 + decode_escape(in, i, end, out, &out_len, '`', &flags);
    
    if (flags) {
      outv.valid_cooked = false;
      outv.error = escape_error_message(flags, escape_char, ESCAPE_CONTEXT_TEMPLATE);
      return outv;
    }
  }

  outv.str = (const char *)out;
  outv.len = (uint32_t)out_len;
  
  return outv;
}

sv_ast_t *parse_primary(sv_parser_t *p) {
  sv_lexer_next(&p->lx);

  static const void *dispatch[TOK_MAX] = {
    [TOK_NUMBER]     = &&l_number,
    [TOK_STRING]     = &&l_string,
    [TOK_BIGINT]     = &&l_bigint,
    [TOK_TRUE]       = &&l_true,
    [TOK_FALSE]      = &&l_false,
    [TOK_NULL]       = &&l_null,
    [TOK_UNDEF]      = &&l_undef,
    [TOK_THIS]       = &&l_this,
    [TOK_IDENTIFIER] = &&l_ident,
    [TOK_AS]         = &&l_ident,
    [TOK_FROM]       = &&l_ident,
    [TOK_OF]         = &&l_ident,
    [TOK_USING]      = &&l_ident,
    [TOK_LET]        = &&l_sloppy_ident,
    [TOK_STATIC]     = &&l_sloppy_ident,
    [TOK_ASYNC]      = &&l_async,
    [TOK_LPAREN]     = &&l_paren,
    [TOK_LBRACKET]   = &&l_array,
    [TOK_LBRACE]     = &&l_object,
    [TOK_FUNC]       = &&l_func,
    [TOK_CLASS]      = &&l_class,
    [TOK_TEMPLATE]   = &&l_template,
    [TOK_NEW]        = &&l_new,
    [TOK_TYPEOF]     = &&l_typeof,
    [TOK_VOID]       = &&l_void,
    [TOK_DELETE]     = &&l_delete,
    [TOK_YIELD]      = &&l_yield,
    [TOK_AWAIT]      = &&l_await,
    [TOK_SUPER]      = &&l_super,
    [TOK_IMPORT]     = &&l_import_expr,
    [TOK_DIV]        = &&l_regex,
    [TOK_DIV_ASSIGN] = &&l_regex,
    [TOK_GLOBAL_THIS]= &&l_globalthis,
    [TOK_WINDOW]     = &&l_ident,
    [TOK_HASH]       = &&l_private_name,
  };

  if (p->lx.st.tok < TOK_MAX && dispatch[p->lx.st.tok])
    goto *dispatch[p->lx.st.tok];

  sv_parse_unexpected_token(p);
  return mk(N_EMPTY);

  l_number: {
    p->lx.st.consumed = 1;
    return mk_num(p, Ant_Value_AsNumberUnchecked(p->lx.st.tval));
  }

  l_string: {
    sv_ast_t *n = mk(N_STRING);
    sv_ast_set_string(n, sv_lexer_str_literal(&p->lx));
    n->src_end = (uint32_t)(p->lx.st.toff + p->lx.st.tlen);
    p->lx.st.consumed = 1;
    return n;
  }

  l_bigint: {
    p->lx.st.consumed = 1;
    sv_ast_t *n = mk(N_BIGINT);
    ast_set_text(n, tok_str(p), (uint32_t)p->lx.st.tlen);
    n->src_end = (uint32_t)(p->lx.st.toff + p->lx.st.tlen);
    return n;
  }

  l_true: {
    p->lx.st.consumed = 1;
    sv_ast_t *n = mk(N_BOOL);
    ast_numeric_mut(n)->value = 1;
    n->src_end = (uint32_t)(p->lx.st.toff + p->lx.st.tlen);
    return n;
  }

  l_false: {
    p->lx.st.consumed = 1;
    sv_ast_t *n = mk(N_BOOL);
    ast_numeric_mut(n)->value = 0;
    n->src_end = (uint32_t)(p->lx.st.toff + p->lx.st.tlen);
    return n;
  }

  l_null: {
    p->lx.st.consumed = 1;
    sv_ast_t *n = mk(N_NULL);
    n->src_end = (uint32_t)(p->lx.st.toff + p->lx.st.tlen);
    return n;
  }

  l_undef: {
    p->lx.st.consumed = 1;
    sv_ast_t *n = mk(N_UNDEF);
    ast_set_text(n, tok_str(p), (uint32_t)p->lx.st.tlen);
    n->src_end = (uint32_t)(p->lx.st.toff + p->lx.st.tlen);
    return n;
  }

  l_this: {
    p->lx.st.consumed = 1;
    sv_ast_t *n = mk(N_THIS);
    n->src_end = (uint32_t)(p->lx.st.toff + p->lx.st.tlen);
    return n;
  }

  l_globalthis: {
    p->lx.st.consumed = 1;
    sv_ast_t *n = mk(N_GLOBAL_THIS);
    ast_set_text(n, tok_str(p), (uint32_t)p->lx.st.tlen);
    n->src_end = (uint32_t)(p->lx.st.toff + p->lx.st.tlen);
    return n;
  }

  l_sloppy_ident: {
    if (p->lx.strict) {
      SV_MKERR_TYPED(p->js, JS_ERR_SYNTAX, "Unexpected strict mode reserved word");
      return mk(N_EMPTY);
    }
    goto l_ident;
  }

  l_ident: {
    p->lx.st.consumed = 1;
    sv_ast_t *n = mk_ident_from_tok(p);
    if (sv_reject_ident_name(p, ast_str(n), ast_len(n))) return mk(N_EMPTY);
    return n;
  }

  l_paren: {
    uint32_t paren_off = (uint32_t)p->lx.st.toff;
    p->lx.st.consumed = 1;
    if (sv_lexer_next(&p->lx) == TOK_RPAREN) {
      p->lx.st.consumed = 1;
      if (sv_lexer_next(&p->lx) != TOK_ARROW) {
        sv_parse_unexpected_token(p);
        return mk(N_EMPTY);
      }
      sv_ast_t *n = mk(N_UNDEF);
      n->flags |= FN_PAREN;
      n->src_off = paren_off;
      return n;
    }
    bool outer_no_in = p->no_in;
    p->no_in = false;
    sv_ast_t *expr = parse_paren_expr(p);
    p->no_in = outer_no_in;
    expect(p, TOK_RPAREN);
    if ((expr->flags & FN_PAREN) && expr->type != N_FUNC && expr->type != N_CLASS && sv_lexer_next(&p->lx) == TOK_ARROW) {
      SV_MKERR_TYPED(p->js, JS_ERR_SYNTAX, "Invalid destructuring assignment target");
      return mk(N_EMPTY);
    }
    if (expr->type == N_IDENT && is_private_name_node(expr)) {
      sv_parse_unexpected_token(p);
      return mk(N_EMPTY);
    }
    expr->flags |= FN_PAREN;
    if (expr->type != N_FUNC && expr->type != N_CLASS) expr->src_off = paren_off;
    if (expr->type != N_FUNC && expr->type != N_CLASS) expr->src_end = (uint32_t)(p->lx.st.toff + p->lx.st.tlen);
    return expr;
  }

  l_array:  return parse_with_in(p, parse_array);
  l_object: return parse_with_in(p, parse_object);
  l_func:   { p->lx.st.consumed = 1; return parse_func(p, false); }

  l_class: {
    uint32_t class_off = (uint32_t)p->lx.st.toff;
    p->lx.st.consumed = 1;
    sv_ast_t *cls = parse_with_in(p, parse_class);
    cls->src_off = class_off;
    return cls;
  }

  l_async: {
    uint32_t async_off = (uint32_t)p->lx.st.toff;
    p->lx.st.consumed = 1;
    bool has_line_term = lookahead_crosses_line_terminator(p);
    if (!has_line_term && sv_lexer_lookahead(&p->lx) == TOK_FUNC) {
      sv_lexer_next(&p->lx); p->lx.st.consumed = 1;
      sv_ast_t *fn = parse_func(p, true);
      fn->flags |= FN_ASYNC;
      fn->src_off = async_off;
      return fn;
    }
    if (has_line_term) return mk_ident_from_tok(p);
    sv_ast_t *arrow = try_parse_async_arrow(p);
    if (arrow) return arrow;
    return mk_ident_from_tok(p);
  }

  l_template: {
    p->lx.st.consumed = 1;
    bool tagged = p->tagged_template;
    p->tagged_template = false;
    sv_ast_t *n = mk(N_TEMPLATE);
    n->src_end = (uint32_t)(p->lx.st.toff + p->lx.st.tlen);
    
    const uint8_t *in = (const uint8_t *)&p->lx.code[p->lx.st.toff];
    const uint32_t tpl_off = (uint32_t)p->lx.st.toff;
    
    size_t tpl_len = p->lx.st.tlen;
    size_t i = 1;

    for (;;) {
      size_t seg_start = i;
      while (i < tpl_len - 1) {
        if (in[i] == '\\' && i + 1 < tpl_len - 1) { i += 2; continue; }
        if (in[i] == '$' && i + 1 < tpl_len - 1 && in[i + 1] == '{') break;
        i++;
      }
      sv_ast_t *s = mk(N_STRING);
      s->flags |= FN_TEMPLATE_SEGMENT;
      template_set_raw(p, s, in, seg_start, i);
      sv_tpl_cooked_t cooked = decode_template_segment(p, in, seg_start, i);
      if (cooked.ok && cooked.valid_cooked) {
        ast_set_text(s, cooked.str, cooked.len);
      } else if (cooked.ok && !tagged) {
        SV_MKERR_TYPED(p->js, JS_ERR_SYNTAX, "%s", cooked.error);
        return n;
      } else if (cooked.ok) s->flags |= FN_INVALID_COOKED;
      
      sv_ast_list_push(p->js, ast_args_mut(n), s);
      if (i >= tpl_len - 1 || in[i] != '$') break;

      i += 2;
      size_t expr_start = i;
      size_t expr_max_len = (
        tpl_len > 0 && expr_start < tpl_len - 1)
        ? (tpl_len - 1 - expr_start) : 0;

      const uint32_t expr_off = tpl_off + (uint32_t)expr_start;
      sv_lexer_checkpoint_t cp;
      
      sv_lexer_push_source(
        &p->lx, &cp, p->lx.code,
        (ant_offset_t)expr_off, (ant_offset_t)(expr_off + expr_max_len)
      );

      sv_ast_t *expr = parse_with_in(p, parse_expr);
      sv_ast_list_push(p->js, ast_args_mut(n), expr);

      if (sv_lexer_next(&p->lx) != TOK_RBRACE) {
        SV_MKERR_TYPED(p->js, JS_ERR_SYNTAX, "Unterminated template expression");
        sv_lexer_pop_source(&p->lx, &cp);
        return n;
      }
      p->lx.st.consumed = 1;

      size_t consumed_expr = (size_t)p->lx.st.pos - expr_off;
      sv_lexer_pop_source(&p->lx, &cp);

      if (consumed_expr == 0) {
        SV_MKERR_TYPED(p->js, JS_ERR_SYNTAX, "Unterminated template expression");
        return n;
      } i = expr_start + consumed_expr;
    }
    return n;
  }

  l_new: {
    if (sv_parse_stack_overflow(p)) return mk(N_EMPTY);
    uint32_t new_off = (uint32_t)p->lx.st.toff;
    p->lx.st.consumed = 1;

    if (sv_lexer_next(&p->lx) == TOK_DOT) {
      p->lx.st.consumed = 1;
      if (sv_lexer_next(&p->lx) == TOK_IDENTIFIER && p->lx.st.tlen == 6 && memcmp(tok_str(p), "target", 6) == 0) {
        p->lx.st.consumed = 1;
        sv_ast_t *target = mk(N_NEW_TARGET);
        p->program_syntax |= SV_PROGRAM_NEW_TARGET;
        target->src_off = new_off;
        target->src_end = (uint32_t)(p->lx.st.toff + p->lx.st.tlen);
        return target;
      }
      sv_parse_unexpected_token(p);
      return mk(N_EMPTY);
    }

    sv_ast_t *n = mk(N_NEW);
    n->src_off = new_off;
    sv_ast_t *callee = parse_primary(p);
    if (callee->type == N_IMPORT && !(callee->flags & FN_PAREN)) {
      SV_MKERR_TYPED(p->js, JS_ERR_SYNTAX, "Cannot use new with import");
      return mk(N_EMPTY);
    }
    
    uint32_t links = 0;
    for (;;) {
      uint8_t la = sv_lexer_next(&p->lx);
      if (la == TOK_DOT || la == TOK_LBRACKET) callee = parse_member_suffix(p, callee, la);
      else if (la == TOK_TEMPLATE) callee = parse_tagged_template(p, callee);
      else break;
      if (callee && callee->type == N_EMPTY) return callee;
      if (sv_parse_chain_link(p, &links)) return mk(N_EMPTY);
    }
    sv_parse_chain_end(p, links);
    ast_set_left(n, callee);

    if (sv_lexer_next(&p->lx) == TOK_OPTIONAL_CHAIN) {
      SV_MKERR_TYPED(p->js, JS_ERR_SYNTAX, "Invalid optional chain from new expression");
      return mk(N_EMPTY);
    }

    if (p->lx.st.tok == TOK_LPAREN) {
      p->lx.st.consumed = 1;
      while (sv_lexer_next(&p->lx) != TOK_RPAREN && p->lx.st.tok != TOK_EOF) {
        if (p->lx.st.tok == TOK_REST) {
          p->lx.st.consumed = 1;
          sv_ast_t *spread = mk(N_SPREAD);
          ast_set_right(spread, parse_with_in(p, parse_assign));
          sv_ast_list_push(p->js, ast_args_mut(n), spread);
        } else sv_ast_list_push(p->js, ast_args_mut(n), parse_with_in(p, parse_assign));
        if (sv_lexer_next(&p->lx) == TOK_COMMA) p->lx.st.consumed = 1;
        else break;
      } expect(p, TOK_RPAREN);
      n->src_end = (uint32_t)(p->lx.st.toff + p->lx.st.tlen);
    }
    if (n->src_end <= n->src_off && ast_left(n)) n->src_end = ast_left(n)->src_end;
    return n;
  }

  l_typeof: {
    p->lx.st.consumed = 1;
    sv_ast_t *n = mk(N_TYPEOF);
    ast_set_right(n, parse_unary(p));
    return n;
  }

  l_void: {
    p->lx.st.consumed = 1;
    sv_ast_t *n = mk(N_VOID);
    ast_set_right(n, parse_unary(p));
    return n;
  }

  l_delete: {
    p->lx.st.consumed = 1;
    sv_ast_t *n = mk(N_DELETE);
    ast_set_right(n, parse_unary(p));
    if (p->lx.strict && ast_right(n) && (ast_right(n)->type == N_IDENT || ast_right(n)->type == N_UNDEF || ast_right(n)->type == N_GLOBAL_THIS)) {
      SV_MKERR_TYPED(p->js, JS_ERR_SYNTAX, "cannot delete bindings in strict mode");
      return mk(N_EMPTY);
    }
    return n;
  }

  l_yield: {
    if (!p->in_generator) {
      if (!p->lx.strict) goto l_ident;
      SV_MKERR_TYPED(p->js, JS_ERR_SYNTAX, "Unexpected strict mode reserved word");
      return mk(N_EMPTY);
    }
    sv_parse_unexpected_token(p);
    return mk(N_EMPTY);
  }

  l_await: {
    if (!sv_await_reserved(p)) {
      if (sv_reject_ident_name(p, tok_str(p), (uint32_t)p->lx.st.tlen)) return mk(N_EMPTY);
      uint8_t la = sv_lexer_lookahead(&p->lx);
      bool starts_operand = !lookahead_crosses_line_terminator(p) && (
        la == TOK_IDENTIFIER || la == TOK_NUMBER || la == TOK_STRING ||
        la == TOK_THIS || la == TOK_NEW || la == TOK_FUNC || la == TOK_CLASS
      );
      if (starts_operand) {
        SV_MKERR_TYPED(p->js, JS_ERR_SYNTAX, "await is only valid in async functions and the top level bodies of modules");
        return mk(N_EMPTY);
      }
      p->lx.st.consumed = 1;
      return mk_ident_from_tok(p);
    }
    p->lx.st.consumed = 1;
    sv_ast_t *n = mk(N_AWAIT);
    p->program_syntax |= SV_PROGRAM_SUSPEND;
    ast_set_right(n, parse_unary(p));
    return n;
  }

  l_super: {
    sv_ast_t *n = mk_ident(p, "super", 5);
    p->program_syntax |= SV_PROGRAM_SUPER;
    n->src_off = (uint32_t)p->lx.st.toff;
    n->src_end = (uint32_t)(p->lx.st.toff + p->lx.st.tlen);
    p->lx.st.consumed = 1;
    uint8_t after = sv_lexer_next(&p->lx);
    if (after != TOK_DOT && after != TOK_LBRACKET && after != TOK_LPAREN) {
      SV_MKERR_TYPED(p->js, JS_ERR_SYNTAX, "'super' keyword unexpected here");
      return mk(N_EMPTY);
    }
    return n;
  }

  l_import_expr: {
    uint32_t import_off = (uint32_t)p->lx.st.toff;
    p->lx.st.consumed = 1;
    if (sv_lexer_next(&p->lx) == TOK_DOT && p->goal == SV_PARSE_DETECT) {
      p->wants_module = true;
      sv_parse_stop(p);
      return mk(N_EMPTY);
    }
    if (p->lx.st.tok == TOK_DOT) {
      p->lx.st.consumed = 1;
      bool meta = sv_lexer_next(&p->lx) == TOK_IDENTIFIER && p->lx.st.tlen == 4 && memcmp(tok_str(p), "meta", 4) == 0;
      bool source = !meta && p->lx.st.tok == TOK_IDENTIFIER && p->lx.st.tlen == 6 && memcmp(tok_str(p), "source", 6) == 0;
      if (source) {
        p->lx.st.consumed = 1;
        if (sv_lexer_next(&p->lx) != TOK_LPAREN) {
          sv_parse_unexpected_token(p);
          return mk(N_EMPTY);
        }
        p->lx.st.consumed = 1;
        if (sv_lexer_next(&p->lx) == TOK_REST) {
          sv_parse_unexpected_token(p);
          return mk(N_EMPTY);
        }
        sv_ast_t *n = mk(N_IMPORT);
        n->flags |= 1;
        ast_set_right(n, parse_assign(p));
        expect(p, TOK_RPAREN);
        return n;
      }
      if (!meta) {
        sv_parse_unexpected_token(p);
        return mk(N_EMPTY);
      }
      sv_ast_t *mem = mk(N_MEMBER);
      ast_set_left(mem, mk_ident(p, "import", 6));
      ast_left(mem)->src_off = import_off;
      ast_left(mem)->src_end = import_off + 6;
      ast_set_right(mem, parse_dot_property_name(p));
      mem->src_off = import_off;
      mem->src_end = ast_right(mem)->src_end;
      return mem;
    }
    if (p->lx.st.tok != TOK_LPAREN) {
      sv_parse_unexpected_token(p);
      return mk(N_EMPTY);
    }
    p->lx.st.consumed = 1;
    if (sv_lexer_next(&p->lx) == TOK_REST) {
      sv_parse_unexpected_token(p);
      return mk(N_EMPTY);
    }
    sv_ast_t *n = mk(N_IMPORT);
    ast_set_right(n, parse_assign(p));
    if (sv_lexer_next(&p->lx) == TOK_COMMA && (p->lx.st.consumed = 1, sv_lexer_next(&p->lx) != TOK_RPAREN)) {
      ast_set_left(n, parse_assign(p));
      if (sv_lexer_next(&p->lx) == TOK_COMMA) p->lx.st.consumed = 1;
    }
    expect(p, TOK_RPAREN);
    return n;
  }

  l_regex: {
    p->lx.st.consumed = 1;
    ant_offset_t pattern_start = (p->lx.st.tok == TOK_DIV_ASSIGN) ? (p->lx.st.toff + 1) : p->lx.st.pos;
    if (p->lx.st.tok == TOK_DIV_ASSIGN) p->lx.st.pos = pattern_start;
    bool in_class = false;

    while (p->lx.st.pos < p->lx.clen && !regex_line_terminator_at(p->lx.code, p->lx.clen, p->lx.st.pos)) {
      char c = p->lx.code[p->lx.st.pos];
      if (c == '\\' && p->lx.st.pos + 1 < p->lx.clen && !regex_line_terminator_at(p->lx.code, p->lx.clen, p->lx.st.pos + 1)) {
        p->lx.st.pos += 2;
        continue;
      }
      
      if (c == '[') in_class = true;
      else if (c == ']') in_class = false;
      else if (c == '/' && !in_class) break;
      
      p->lx.st.pos++;
    }

    if (p->lx.st.pos >= p->lx.clen || p->lx.code[p->lx.st.pos] != '/') {
      SV_MKERR_TYPED(p->js, JS_ERR_SYNTAX, "Invalid regular expression: missing /");
      return mk(N_EMPTY);
    }

    ant_offset_t pattern_end = p->lx.st.pos++;
    ant_offset_t flags_start = p->lx.st.pos;
    
    while (p->lx.st.pos < p->lx.clen && is_ident_continue((unsigned char)p->lx.code[p->lx.st.pos])) {
      const char *rest = &p->lx.code[p->lx.st.pos];
      if ((unsigned char)*rest >= 0x80 && ant_js_trim_prefix_len(rest, p->lx.clen - p->lx.st.pos)) break;
      p->lx.st.pos++;
    }
    
    ant_offset_t flags_end = p->lx.st.pos;
    if (!regexp_flags_valid(&p->lx.code[flags_start], flags_end - flags_start)) {
      SV_MKERR_TYPED(p->js, JS_ERR_SYNTAX, "Invalid regular expression flags");
      return mk(N_EMPTY);
    }
    
    const char *pattern_error = regexp_literal_syntax_error(
      &p->lx.code[pattern_start], pattern_end - pattern_start,
      &p->lx.code[flags_start], flags_end - flags_start
    );
    
    if (pattern_error) {
      SV_MKERR_TYPED(
        p->js, JS_ERR_SYNTAX, "Invalid regular expression: /%.*s/%.*s: %s",
        (int)(pattern_end - pattern_start), &p->lx.code[pattern_start],
        (int)(flags_end - flags_start), &p->lx.code[flags_start], pattern_error
      );
      return mk(N_EMPTY);
    }
    
    sv_ast_t *n = mk(N_REGEXP);
    ast_set_text(n, &p->lx.code[pattern_start], (uint32_t)(pattern_end - pattern_start));
    ast_set_aux(n, &p->lx.code[flags_start], (uint32_t)(flags_end - flags_start));
    n->src_end = (uint32_t)flags_end;
    
    p->lx.st.consumed = 1;
    return n;
  }

  l_private_name: {
    p->lx.st.consumed = 1;
    sv_lexer_next(&p->lx);
    if (!is_private_ident_like_tok(p->lx.st.tok)) {
      SV_MKERR_TYPED(p->js, JS_ERR_SYNTAX, "private field name expected");
      return mk(N_EMPTY);
    }
    sv_ast_t *n = mk_private_ident_from_tok(p);
    p->lx.st.consumed = 1;
    return n;
  }
}

sv_ast_t *parse_array(sv_parser_t *p) {
  p->lx.st.consumed = 1;
  sv_ast_t *n = mk(N_ARRAY);
  while (sv_lexer_next(&p->lx) != TOK_RBRACKET && p->lx.st.tok != TOK_EOF) {
    if (p->lx.st.tok == TOK_COMMA) {
      p->lx.st.consumed = 1;
      sv_ast_list_push(p->js, ast_args_mut(n), mk(N_EMPTY));
      continue;
    }
    if (p->lx.st.tok == TOK_REST) {
      p->lx.st.consumed = 1;
      sv_ast_t *spread = mk(N_SPREAD);
      ast_set_right(spread, parse_assign(p));
      sv_ast_list_push(p->js, ast_args_mut(n), spread);
      if (sv_lexer_next(&p->lx) == TOK_COMMA) n->flags |= FN_REST_COMMA;
    } else {
      sv_ast_list_push(p->js, ast_args_mut(n), parse_assign(p));
    }
    if (sv_lexer_next(&p->lx) == TOK_COMMA) p->lx.st.consumed = 1;
    else break;
  }
  expect(p, TOK_RBRACKET);
  n->src_end = (uint32_t)(p->lx.st.toff + p->lx.st.tlen);
  return n;
}

bool validate_accessor_params(sv_parser_t *p, sv_ast_t *fn, uint32_t flags) {
  if (!(flags & (FN_GETTER | FN_SETTER)) || !fn) return true;

  if ((flags & FN_GETTER) && ast_argc(fn) != 0) {
    SV_MKERR_TYPED(p->js, JS_ERR_SYNTAX, "Getter must not have parameters");
    return false;
  }

  if (
    (flags & FN_SETTER) && (
    ast_argc(fn) != 1 ||
    (ast_argc(fn) == 1 && ast_arg(fn, 0) && ast_arg(fn, 0)->type == N_REST))
  ) {
    SV_MKERR_TYPED(p->js, JS_ERR_SYNTAX, "Setter must have exactly one non-rest parameter");
    return false;
  }

  return true;
}

sv_ast_t *parse_property_key(sv_parser_t *p, uint32_t *flags) {
  sv_ast_t *key;
  if (p->lx.st.tok == TOK_LBRACKET) {
    p->lx.st.consumed = 1;
    key = parse_with_in(p, parse_assign);
    expect(p, TOK_RBRACKET);
    *flags |= FN_COMPUTED;
  } else if (p->lx.st.tok == TOK_NUMBER) {
    p->lx.st.consumed = 1;
    key = mk_num(p, Ant_Value_AsNumberUnchecked(p->lx.st.tval));
    const char *raw = tok_str(p);
    ant_offset_t raw_len = p->lx.st.tlen;
    bool leading_zero_decimal = raw_len >= 2 && raw_len <= 10 && raw[0] == '0' && (raw[1] == '8' || raw[1] == '9');
    for (ant_offset_t i = 2; leading_zero_decimal && i < raw_len; i++) leading_zero_decimal = raw[i] >= '0' && raw[i] <= '9';
    if (leading_zero_decimal) {
      ast_set_text(key, raw, (uint32_t)raw_len);
    }
  } else if (p->lx.st.tok == TOK_STRING) {
    key = mk(N_STRING);
    sv_ast_set_string(key, sv_lexer_str_literal(&p->lx));
    key->src_end = (uint32_t)(p->lx.st.toff + p->lx.st.tlen);
    p->lx.st.consumed = 1;
  } else if (p->lx.st.tok == TOK_BIGINT || is_private_ident_like_tok(p->lx.st.tok)) {
    key = mk_ident_from_tok(p);
    p->lx.st.consumed = 1;
  } else {
    sv_parse_unexpected_token(p);
    return NULL;
  }
  return key;
}

static bool property_modifier_here(sv_parser_t *p) {
  uint8_t la = sv_lexer_lookahead(&p->lx);
  return la != TOK_COLON && la != TOK_LPAREN && la != TOK_COMMA && la != TOK_RBRACE && la != TOK_ASSIGN && la != TOK_EOF;
}

static bool tok_is_name(sv_parser_t *p, const char *name, size_t len) {
  return p->lx.st.tok == TOK_IDENTIFIER && p->lx.st.tlen == (ant_offset_t)len && memcmp(tok_str(p), name, len) == 0;
}

sv_ast_t *parse_object(sv_parser_t *p) {
  p->lx.st.consumed = 1;
  sv_ast_t *n = mk(N_OBJECT);
  bool proto_set = false;
  while (sv_lexer_next(&p->lx) != TOK_RBRACE && p->lx.st.tok != TOK_EOF) {
    sv_ast_t *prop = mk(N_PROPERTY);

    if (p->lx.st.tok == TOK_REST) {
      p->lx.st.consumed = 1;
      sv_ast_t *spread = mk(N_SPREAD);
      ast_set_right(spread, parse_with_in(p, parse_assign));
      sv_ast_list_push(p->js, ast_args_mut(n), spread);
      if (sv_lexer_next(&p->lx) == TOK_COMMA) {
        p->lx.st.consumed = 1;
        n->flags |= FN_REST_COMMA;
        continue;
      }
      break;
    }

    uint32_t modifiers = 0;
    if (p->lx.st.tok == TOK_ASYNC && property_modifier_here(p)) {
      if (lookahead_crosses_line_terminator(p)) {
        p->lx.st.consumed = 1;
        sv_lexer_next(&p->lx);
        sv_parse_unexpected_token(p);
        return n;
      }
      modifiers |= FN_ASYNC;
      p->lx.st.consumed = 1;
      sv_lexer_next(&p->lx);
    }
    if (p->lx.st.tok == TOK_MUL) {
      modifiers |= FN_GENERATOR;
      p->lx.st.consumed = 1;
      sv_lexer_next(&p->lx);
    }
    if (!modifiers && (tok_is_name(p, "get", 3) || tok_is_name(p, "set", 3)) && property_modifier_here(p)) {
      modifiers |= tok_str(p)[0] == 'g' ? FN_GETTER : FN_SETTER;
      p->lx.st.consumed = 1;
      sv_lexer_next(&p->lx);
    }

    uint8_t key_tok = p->lx.st.tok;
    uint32_t key_flags = 0;
    ast_set_left(prop, parse_property_key(p, &key_flags));
    if (!ast_left(prop)) return n;
    prop->flags |= key_flags;

    if (modifiers) {
      if (sv_lexer_next(&p->lx) != TOK_LPAREN) {
        sv_parse_unexpected_token(p);
        return n;
      }
      prop->flags |= modifiers;
      ast_set_right(prop, parse_method_func(p, (modifiers & FN_ASYNC) != 0, (modifiers & FN_GENERATOR) != 0));
      if (!validate_accessor_params(p, ast_right(prop), prop->flags)) return n;
      ast_right(prop)->src_off = prop->src_off;
      sv_ast_list_push(p->js, ast_args_mut(n), prop);
      if (sv_lexer_next(&p->lx) == TOK_COMMA) p->lx.st.consumed = 1;
      else break;
      continue;
    }

    if (sv_lexer_next(&p->lx) == TOK_COLON) {
      p->lx.st.consumed = 1;
      prop->flags |= FN_COLON;
      if (!(prop->flags & FN_COMPUTED) && sv_ast_is_proto_key(ast_left(prop))) {
        if (proto_set) n->flags |= FN_PATTERN_ONLY;
        proto_set = true;
      }
      ast_set_right(prop, parse_with_in(p, parse_assign));
    } else if (p->lx.st.tok == TOK_LPAREN) {
      ast_set_right(prop, parse_method_func(p, false, false));
      ast_right(prop)->src_off = prop->src_off;
    } else {
      bool is_name = ast_left(prop)->type == N_IDENT && !(prop->flags & FN_COMPUTED) && key_tok != TOK_BIGINT;
      if (!is_name || !ident_tok_here_as(p, key_tok)) {
        SV_MKERR_TYPED(p->js, JS_ERR_SYNTAX, "Unexpected token in shorthand property");
        return n;
      }
      if (sv_reject_ident_name(p, ast_str(ast_left(prop)), ast_len(ast_left(prop)))) return n;
      ast_set_right(prop, mk_ident(p, ast_str(ast_left(prop)), ast_len(ast_left(prop))));
      if (sv_lexer_next(&p->lx) == TOK_ASSIGN) {
        p->lx.st.consumed = 1;
        n->flags |= FN_PATTERN_ONLY;
        sv_ast_t *def = mk(N_ASSIGN);
        def->op = TOK_ASSIGN;
        ast_set_left(def, ast_right(prop));
        ast_set_right(def, parse_with_in(p, parse_assign));
        ast_set_right(prop, def);
      }
    }

    sv_ast_list_push(p->js, ast_args_mut(n), prop);
    if (sv_lexer_next(&p->lx) == TOK_COMMA) p->lx.st.consumed = 1;
    else break;
  }
  expect(p, TOK_RBRACE);
  n->src_end = (uint32_t)(p->lx.st.toff + p->lx.st.tlen);
  return n;
}
