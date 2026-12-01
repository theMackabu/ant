#include "parser_internal.h"

sv_ast_t *parse_member_suffix(sv_parser_t *p, sv_ast_t *left, uint8_t la) {
  if (la == TOK_DOT) {
    p->lx.st.consumed = 1;
    sv_lexer_next(&p->lx);
    sv_ast_t *mem = mk(N_MEMBER);
    ast_set_left(mem, left);
    if (p->lx.st.tok == TOK_HASH) {
      p->lx.st.consumed = 1;
      sv_lexer_next(&p->lx);
      if (!is_private_ident_like_tok(p->lx.st.tok)) {
        SV_MKERR_TYPED(p->js, JS_ERR_SYNTAX, "private field name expected");
        return mk(N_EMPTY);
      }
      ast_set_right(mem, mk_private_ident_from_tok(p));
      p->lx.st.consumed = 1;
    } else {
      ast_set_right(mem, parse_dot_property_name(p));
      if (!ast_right(mem)) return mk(N_EMPTY);
    }
    mem->src_off = left ? left->src_off : mem->src_off;
    mem->src_end = ast_right(mem) ? ast_right(mem)->src_end : (uint32_t)(p->lx.st.toff + p->lx.st.tlen);
    return mem;
  }

  if (la == TOK_LBRACKET) {
    p->lx.st.consumed = 1;
    sv_ast_t *mem = mk(N_MEMBER);
    ast_set_left(mem, left);
    ast_set_right(mem, parse_with_in(p, parse_expr));
    mem->flags = 1;
    expect(p, TOK_RBRACKET);
    mem->src_off = left ? left->src_off : mem->src_off;
    mem->src_end = (uint32_t)(p->lx.st.toff + p->lx.st.tlen);
    return mem;
  }

  return NULL;
}

sv_ast_t *parse_tagged_template(sv_parser_t *p, sv_ast_t *tag) {
  sv_ast_t *tagged = mk(N_TAGGED_TEMPLATE);
  ast_set_left(tagged, tag);
  p->tagged_template = true;
  ast_set_right(tagged, parse_primary(p));
  return tagged;
}

static void parse_call_args(sv_parser_t *p, sv_ast_t *call) {
  while (sv_lexer_next(&p->lx) != TOK_RPAREN && p->lx.st.tok != TOK_EOF) {
    if (p->lx.st.tok == TOK_REST) {
      p->lx.st.consumed = 1;
      sv_ast_t *spread = mk(N_SPREAD);
      ast_set_right(spread, parse_with_in(p, parse_assign));
      sv_ast_list_push(p->js, ast_args_mut(call), spread);
    } else {
      sv_ast_list_push(p->js, ast_args_mut(call), parse_with_in(p, parse_assign));
    }
    if (sv_lexer_next(&p->lx) == TOK_COMMA) p->lx.st.consumed = 1;
    else break;
  }
  expect(p, TOK_RPAREN);
}

static sv_ast_t *parse_call(sv_parser_t *p) {
  sv_ast_t *n = parse_primary(p);
  bool optional_chain = false;
  uint32_t links = 0;

  for (;;) {
    uint8_t la = sv_lexer_next(&p->lx);
    if (la == TOK_LPAREN) {
      p->lx.st.consumed = 1;
      sv_ast_t *call = mk(N_CALL);
      ast_set_left(call, n);
      parse_call_args(p, call);
      call->src_off = n ? n->src_off : call->src_off;
      call->src_end = (uint32_t)(p->lx.st.toff + p->lx.st.tlen);
      if (optional_chain) call->flags |= FN_OPTIONAL_BASE;
      n = call;
    } else if (la == TOK_DOT || la == TOK_LBRACKET) {
      n = parse_member_suffix(p, n, la);
      if (n && n->type == N_EMPTY) return n;
      if (optional_chain) n->flags |= FN_OPTIONAL_BASE;
    } else if (la == TOK_OPTIONAL_CHAIN) {
      p->lx.st.consumed = 1;
      optional_chain = true;
      sv_ast_t *opt = mk(N_OPTIONAL);
      ast_set_left(opt, n);
      if (sv_lexer_next(&p->lx) == TOK_LBRACKET) {
        p->lx.st.consumed = 1;
        ast_set_right(opt, parse_with_in(p, parse_expr));
        opt->flags = 1;
        expect(p, TOK_RBRACKET);
        opt->src_end = (uint32_t)(p->lx.st.toff + p->lx.st.tlen);
      } else if (p->lx.st.tok == TOK_LPAREN) {
        if (sv_parse_chain_link(p, &links) || sv_parse_chain_link(p, &links)) return mk(N_EMPTY);
        sv_ast_t *call = mk(N_CALL);
        ast_set_left(call, opt);
        p->lx.st.consumed = 1;
        parse_call_args(p, call);
        call->src_off = n ? n->src_off : call->src_off;
        call->src_end = (uint32_t)(p->lx.st.toff + p->lx.st.tlen);
        call->flags |= FN_OPTIONAL_BASE;
        n = call;
        continue;
      } else if (p->lx.st.tok == TOK_HASH) {
        p->lx.st.consumed = 1;
        sv_lexer_next(&p->lx);
        if (!is_private_ident_like_tok(p->lx.st.tok)) {
          SV_MKERR_TYPED(p->js, JS_ERR_SYNTAX, "private field name expected");
          return mk(N_EMPTY);
        }
        ast_set_right(opt, mk_private_ident_from_tok(p));
        p->lx.st.consumed = 1;
      } else {
        ast_set_right(opt, parse_dot_property_name(p));
        if (!ast_right(opt)) return mk(N_EMPTY);
      }
      opt->src_off = n ? n->src_off : opt->src_off;
      if (opt->src_end <= opt->src_off && ast_right(opt)) opt->src_end = ast_right(opt)->src_end;
      n = opt;
    } else if (la == TOK_TEMPLATE) {
      if (optional_chain) {
        SV_MKERR_TYPED(p->js, JS_ERR_SYNTAX, "Invalid tagged template on optional chain");
        return mk(N_EMPTY);
      }
      n = parse_tagged_template(p, n);
    } else break;
    if (sv_parse_chain_link(p, &links)) return mk(N_EMPTY);
  }
  sv_parse_chain_end(p, links);
  return n;
}

sv_ast_t *parse_lhs(sv_parser_t *p) {
  return parse_call(p);
}

static sv_ast_t *parse_postfix(sv_parser_t *p) {
  sv_ast_t *n = parse_call(p);
  uint8_t la = sv_lexer_next(&p->lx);
  if (is_leading_dot_number_token(p) && !p->lx.st.had_newline) {
    sv_parse_unexpected_token(p);
    return mk(N_EMPTY);
  }
  if ((la == TOK_POSTINC || la == TOK_POSTDEC) && !p->lx.st.had_newline) {
    if (sv_reject_assign_target(p, n, SV_TARGET_UPDATE)) return mk(N_EMPTY);
    p->lx.st.consumed = 1;
    sv_ast_t *u = mk(N_UPDATE);
    u->op = la;
    ast_set_right(u, n);
    u->src_off = n ? n->src_off : u->src_off;
    u->src_end = (uint32_t)(p->lx.st.toff + p->lx.st.tlen);
    return u;
  }
  return n;
}

bool sv_parse_stack_overflow(sv_parser_t *p) {
  if (!sv_check_c_stack_overflow(p->js)) return false;
  SV_MKERR_TYPED(p->js, JS_ERR_RANGE, "Maximum call stack size exceeded");
  return true;
}

bool sv_parse_chain_overflow(sv_parser_t *p) {
  p->chain_links += SV_PARSE_CHAIN_BLOCK;
  uintptr_t here = (uintptr_t)__builtin_frame_address(0);
  uintptr_t floor = (uintptr_t)p->js->cstk.floor;
  if (!floor) return false;
  if (here > floor && (uint64_t)p->chain_links * SV_PARSE_CHAIN_LINK_BYTES <= here - floor) return false;
  SV_MKERR_TYPED(p->js, JS_ERR_RANGE, "Maximum call stack size exceeded");
  return true;
}

sv_ast_t *parse_unary(sv_parser_t *p) {
  if (sv_parse_stack_overflow(p)) return mk(N_EMPTY);
  uint8_t la = sv_lexer_next(&p->lx);
  if (la == TOK_NOT || la == TOK_TILDA ||
      la == TOK_UPLUS || la == TOK_UMINUS ||
      la == TOK_PLUS || la == TOK_MINUS) {
    p->lx.st.consumed = 1;
    sv_ast_t *n = mk(N_UNARY);
    n->op = (la == TOK_PLUS) ? TOK_UPLUS :
            (la == TOK_MINUS) ? TOK_UMINUS : la;
    ast_set_right(n, parse_unary(p));
    n->src_end = ast_right(n) ? ast_right(n)->src_end : n->src_end;
    if (sv_lexer_next(&p->lx) == TOK_EXP) {
      SV_MKERR_TYPED(
        p->js, JS_ERR_SYNTAX,
       "Unary operator used immediately before exponentiation expression. "
       "Parenthesis must be used to disambiguate operator precedence");
      return mk(N_EMPTY);
    }
    return n;
  }
  if (la == TOK_POSTINC || la == TOK_POSTDEC) {
    p->lx.st.consumed = 1;
    sv_ast_t *target = parse_unary(p);
    if (sv_reject_assign_target(p, target, SV_TARGET_UPDATE)) return mk(N_EMPTY);
    sv_ast_t *n = mk(N_UPDATE);
    n->op = la;
    ast_set_right(n, target);
    n->flags = 1;
    n->src_end = target ? target->src_end : n->src_end;
    return n;
  }
  if (la == TOK_THROW) {
    p->lx.st.consumed = 1;
    sv_ast_t *n = mk(N_THROW);
    ast_set_right(n, parse_assign(p));
    return n;
  }
  return parse_postfix(p);
}

static sv_ast_t *parse_binary(sv_parser_t *p, int min_prec) {
  sv_ast_t *left = parse_unary(p);
  uint32_t links = 0;

  for (;;) {
    uint8_t op = sv_lexer_next(&p->lx);
    if (op >= TOK_MAX) break;
    if (op == TOK_IN && p->no_in) break;
    int prec = prec_table[op];
    if (prec == 0 || prec < min_prec) break;
    if (sv_parse_chain_link(p, &links)) return mk(N_EMPTY);
    p->lx.st.consumed = 1;
    int next_prec = (op == TOK_EXP) ? prec : prec + 1;
    sv_ast_t *right = parse_binary(p, next_prec);
    sv_ast_t *bin = mk(N_BINARY);
    bin->op = op;
    ast_set_left(bin, left);
    ast_set_right(bin, right);
    bin->src_off = left ? left->src_off : bin->src_off;
    bin->src_end = right ? right->src_end : bin->src_end;
    left = bin;
  }
  sv_parse_chain_end(p, links);
  return left;
}

static sv_ast_t *parse_ternary(sv_parser_t *p) {
  sv_ast_t *cond = parse_binary(p, 1);
  if (sv_lexer_next(&p->lx) == TOK_Q) {
    p->lx.st.consumed = 1;
    sv_ast_t *n = mk(N_TERNARY);
    ast_set_cond(n, cond);
    ast_set_left(n, parse_with_in(p, parse_assign));
    expect(p, TOK_COLON);
    ast_set_right(n, parse_assign(p));
    n->src_off = cond ? cond->src_off : n->src_off;
    n->src_end = ast_right(n) ? ast_right(n)->src_end : n->src_end;
    return n;
  }
  return cond;
}

static bool is_assign_op(uint8_t tok) {
  return tok >= TOK_ASSIGN && tok <= TOK_NULLISH_ASSIGN;
}

sv_ast_t *parse_yield(sv_parser_t *p) {
  if (p->no_yield) {
    SV_MKERR_TYPED(p->js, JS_ERR_SYNTAX, "Yield expression not allowed in formal parameter");
    return mk(N_EMPTY);
  }
  if (sv_parse_stack_overflow(p)) return mk(N_EMPTY);
  p->lx.st.consumed = 1;
  sv_ast_t *n = mk(N_YIELD);
  p->program_syntax |= SV_PROGRAM_SUSPEND;
  uint8_t next = sv_lexer_next(&p->lx);
  if (p->lx.st.had_newline) return n;
  if (next == TOK_MUL) {
    p->lx.st.consumed = 1;
    n->flags |= FN_YIELD_STAR;
    ast_set_right(n, parse_assign(p));
    return n;
  }
  if (
    next != TOK_SEMICOLON && next != TOK_RBRACE && next != TOK_RPAREN && next != TOK_RBRACKET &&
    next != TOK_EOF && next != TOK_COMMA && next != TOK_COLON && next != TOK_IN
  ) ast_set_right(n, parse_assign(p));
  return n;
}

static sv_target_kind_t assign_target_kind(uint8_t op) {
  if (op == TOK_ASSIGN) return SV_TARGET_ASSIGN;
  if (op == TOK_LOR_ASSIGN || op == TOK_LAND_ASSIGN || op == TOK_NULLISH_ASSIGN) return SV_TARGET_LOGICAL;
  return SV_TARGET_COMPOUND;
}

static inline bool ends_operand(char c) {
  return c == ',' || c == ')' || c == ';' || c == ']' || c == ':' || c == '}';
}

sv_ast_t *parse_assign(sv_parser_t *p) {
  uint8_t first = sv_lexer_next(&p->lx);
  if (first == TOK_IDENTIFIER || first == TOK_NUMBER) {
    ant_offset_t end = p->lx.st.pos;
    if (end < p->lx.clen && ends_operand(p->lx.code[end])) {
      p->lx.st.consumed = 1;
      if (first == TOK_NUMBER) return mk_num(p, Ant_Value_AsNumberUnchecked(p->lx.st.tval));
      sv_ast_t *n = mk_ident_from_tok(p);
      if (sv_reject_ident_name(p, ast_str(n), ast_len(n))) return mk(N_EMPTY);
      return n;
    }
  } else if (first == TOK_YIELD && p->in_generator) return parse_yield(p);
  sv_ast_t *left = parse_ternary(p);
  uint8_t op = sv_lexer_next(&p->lx);
  
  if (op == TOK_ARROW) {
    if (p->lx.st.had_newline) {
      SV_MKERR_TYPED(p->js, JS_ERR_SYNTAX, "Line terminator not allowed before arrow");
      return mk(N_EMPTY);
    }
    
    p->lx.st.consumed = 1;
    sv_ast_t *fn = mk(N_FUNC);
    fn->flags = FN_ARROW;
    fn->src_off = left->src_off;
    
    if (arrow_param_is_name(left) && !(left->flags & FN_PAREN)) {
      push_arrow_params_from_expr(p, fn, left);
    } else if (left->flags & FN_PAREN) {
      if (left->type != N_UNDEF || ast_str(left)) push_arrow_params_from_expr(p, fn, left);
    } else {
      SV_MKERR_TYPED(p->js, JS_ERR_SYNTAX, "Malformed arrow function parameter list");
      return mk(N_EMPTY);
    }
    if (Ant_Exception_Pending(p->js)) return mk(N_EMPTY);
    
    ast_set_body(fn, parse_arrow_body(p, false));
    fn->src_end = node_src_end(p, ast_body(fn));
    
    return finish_arrow(p, fn);
  }
  
  if (is_assign_op(op)) {
    if (sv_reject_assign_target(p, left, assign_target_kind(op))) return mk(N_EMPTY);
    
    p->lx.st.consumed = 1;
    sv_ast_t *n = mk(N_ASSIGN);
    n->op = op;
    ast_set_left(n, left);
    ast_set_right(n, parse_assign(p));
    n->src_off = left ? left->src_off : n->src_off;
    n->src_end = ast_right(n) ? ast_right(n)->src_end : n->src_end;
    return n;
  }
  
  return left;
}

sv_ast_t *parse_expr(sv_parser_t *p) {
  sv_ast_t *left = parse_assign(p);
  uint32_t links = 0;
  while (sv_lexer_next(&p->lx) == TOK_COMMA) {
    if (sv_parse_chain_link(p, &links)) return mk(N_EMPTY);
    p->lx.st.consumed = 1;
    sv_ast_t *n = mk(N_SEQUENCE);
    ast_set_left(n, left);
    ast_set_right(n, parse_assign(p));
    n->src_off = left ? left->src_off : n->src_off;
    n->src_end = ast_right(n) ? ast_right(n)->src_end : n->src_end;
    left = n;
  }
  sv_parse_chain_end(p, links);
  return left;
}

static sv_ast_t *parse_paren_item(sv_parser_t *p, sv_ast_t **rest) {
  if (sv_lexer_next(&p->lx) != TOK_REST) {
    *rest = NULL;
    return parse_assign(p);
  }
  p->lx.st.consumed = 1;
  sv_ast_t *n = mk(N_SPREAD);
  ast_set_right(n, parse_assign(p));
  *rest = n;
  return n;
}

sv_ast_t *parse_paren_list(sv_parser_t *p, bool call_like) {
  sv_ast_t *rest = NULL;
  bool any_rest = false;
  sv_ast_t *left = parse_paren_item(p, &rest);
  any_rest |= rest != NULL;
  uint32_t links = 0;
  
  while (sv_lexer_next(&p->lx) == TOK_COMMA) {
    if (sv_parse_chain_link(p, &links)) return mk(N_EMPTY);
    p->lx.st.consumed = 1;
    if (sv_lexer_next(&p->lx) == TOK_RPAREN && (call_like || sv_lexer_lookahead(&p->lx) == TOK_ARROW)) {
      if (rest) rest->flags |= FN_REST_COMMA;
      break;
    }

    sv_ast_t *n = mk(N_SEQUENCE);
    ast_set_left(n, left);
    ast_set_right(n, parse_paren_item(p, &rest));
    any_rest |= rest != NULL;
    left = n;
  }
  sv_parse_chain_end(p, links);
  
  if (
    any_rest && !call_like && !Ant_Exception_Pending(p->js) &&
    (sv_lexer_next(&p->lx) != TOK_RPAREN || sv_lexer_lookahead(&p->lx) != TOK_ARROW)
  ) {
    sv_parse_unexpected_token(p);
    return mk(N_EMPTY);
  }
  
  return left;
}

sv_ast_t *parse_paren_expr(sv_parser_t *p) {
  return parse_paren_list(p, false);
}
