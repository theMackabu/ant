#pragma once

#include "types.h"
#include "silver/ast.h"

typedef struct { const char *str; uint32_t len; bool lexical; } esm_export_name_t;
int esm_export_names(sv_ast_t *program, esm_export_name_t **out);
void esm_predeclare_export(ant_t *js, ant_value_t ns, const char *name, size_t len, bool lexical);
void esm_predeclare_exports(ant_t *js, sv_ast_t *program, ant_value_t ns);
