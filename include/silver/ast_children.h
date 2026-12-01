#ifdef SV_AST_CHILD
SV_AST_CHILD(LEFT,    left)
SV_AST_CHILD(RIGHT,   right)
SV_AST_CHILD(COND,    cond)
SV_AST_CHILD(BODY,    body)
SV_AST_CHILD(INIT,    init)
SV_AST_CHILD(UPDATE,  update)
SV_AST_CHILD(FINALLY, finally_body)
#undef SV_AST_CHILD
#endif
