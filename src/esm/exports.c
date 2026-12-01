#include <stdlib.h>
#include <string.h>

#include "internal.h"
#include "shapes.h"
#include "esm/exports.h"
#include "silver/engine.h"

typedef struct {
  const char *str;
  uint32_t len;
} export_name_t;

typedef struct {
  export_name_t *items;
  int count;
  int cap;
  bool failed;
} export_names_t;

static void export_names_add(export_names_t *names, const char *str, uint32_t len) {
  if (names->count == names->cap) {
    int cap = names->cap ? names->cap * 2 : 16;
    export_name_t *items = realloc(names->items, (size_t)cap * sizeof(*items));
    if (!items) { names->failed = true; return; }
    names->items = items;
    names->cap = cap;
  }
  names->items[names->count++] = (export_name_t){ str, len };
}

static int export_name_compare(const void *left, const void *right) {
  const export_name_t *a = left, *b = right;
  uint32_t shared = a->len < b->len ? a->len : b->len;
  int order = memcmp(a->str, b->str, shared);
  return order ? order : (a->len > b->len) - (a->len < b->len);
}

static bool collect_binding_name(const sv_ast_t *binding, void *names) {
  export_names_add(names, ast_str(binding), ast_len(binding));
  return true;
}

static void collect_binding_names(export_names_t *names, sv_ast_t *pat) {
  sv_ast_each_binding(pat, collect_binding_name, names);
}

static void collect_spec_names(export_names_t *names, const sv_ast_list_t *specs) {
for (int i = 0; i < specs->count; i++) {
  sv_ast_t *spec = specs->items[i];
  if (spec && spec->type == N_IMPORT_SPEC && ast_right(spec) && ast_right(spec)->type == N_IDENT)
    export_names_add(names, ast_str(ast_right(spec)), ast_len(ast_right(spec)));
}}

static void predeclare_decl(export_names_t *names, sv_ast_t *decl) {
  static const void *dispatch[N__COUNT] = {
    [N_VAR]   = &&l_var,
    [N_FUNC]  = &&l_named,
    [N_CLASS] = &&l_named,
  };

  if ((unsigned)decl->type < N__COUNT && dispatch[decl->type])
    goto *dispatch[decl->type];
  return;

  l_var:
    for (int i = 0; i < ast_argc(decl); i++) {
      sv_ast_t *var = ast_arg(decl, i);
      if (var && var->type == N_VARDECL)
        collect_binding_names(names, ast_left(var));
    }
    return;
  l_named:
    if (ast_str(decl) && ast_len(decl) > 0)
      export_names_add(names, ast_str(decl), ast_len(decl));
    return;
}

void esm_predeclare_exports(ant_t *js, sv_ast_t *program, ant_value_t ns) {
  if (!program || !is_object_type(ns)) return;
  export_names_t names = {0};

  for (int i = 0; i < ast_argc(program); i++) {
    sv_ast_t *stmt = ast_arg(program, i);
    if (!stmt || stmt->type != N_EXPORT) continue;
    uint32_t f = stmt->flags;

    if (f & EX_DEFAULT) export_names_add(&names, "default", 7);
    else if ((f & EX_DECL) && ast_left(stmt)) predeclare_decl(&names, ast_left(stmt));
    else if ((f & EX_NAMED) || ((f & EX_STAR) && (f & EX_NAMESPACE))) collect_spec_names(&names, ast_args(stmt));
  }

  if (names.count > 1) qsort(names.items, (size_t)names.count, sizeof(*names.items), export_name_compare);
  for (int i = 0; i < names.count; i++)
    setprop_cstr_attrs(js, ns, names.items[i].str, names.items[i].len, Ant_Value_Undefined, ANT_PROP_ATTR_ENUMERABLE);
  free(names.items);

  ant_object_t *ptr = js_obj_ptr(js_as_obj(ns));
  if (ptr && !names.failed && js_check_brand(ns, BRAND_MODULE_NAMESPACE)) ptr->flags.extensible = 0;
}
