#ifdef SV_AST_PAYLOAD
SV_AST_PAYLOAD(TEXT,     text,     sv_ast_text_t)
SV_AST_PAYLOAD(AUX,      aux,      sv_ast_text_t)
SV_AST_PAYLOAD(NUMBER,   numeric,  sv_ast_number_t)
SV_AST_PAYLOAD(ARGS,     args,     sv_ast_list_t)
SV_AST_PAYLOAD(FUNCTION, function, sv_ast_function_info_t)
#undef SV_AST_PAYLOAD
#endif
