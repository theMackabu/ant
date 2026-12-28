#include <stdlib.h>
#include <string.h>

#include "internal.h"
#include "shapes.h"
#include "esm/exports.h"
#include "esm/links.h"
#include "silver/engine.h"

typedef esm_export_name_t export_name_t;

typedef struct {
  export_name_t *items;
  int count;
  int cap;
  bool failed, lexical;
} export_names_t;

static void export_names_add(export_names_t *names, const char *str, uint32_t len) {
  if (names->count == names->cap) {
    int cap = names->cap ? names->cap * 2 : 16;
    export_name_t *items = realloc(names->items, (size_t)cap * sizeof(*items));
    if (!items) { names->failed = true; return; }
    names->items = items;
    names->cap = cap;
  }
  names->items[names->count++] = (export_name_t){ str, len, names->lexical };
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

static void collect_spec_names(export_names_t *names, const export_names_t *lexical, const sv_ast_list_t *specs) {
for (int i = 0; i < specs->count; i++) {
  sv_ast_t *spec = specs->items[i];
  if (!spec || spec->type != N_IMPORT_SPEC || !ast_right(spec) || ast_right(spec)->type != N_IDENT) continue;
  const sv_ast_t *local = ast_left(spec);
  names->lexical = false;
  if (lexical->count && local && local->type == N_IDENT) {
    export_name_t key = { ast_str(local), ast_len(local), false };
    names->lexical = bsearch(&key, lexical->items, (size_t)lexical->count, sizeof(key), export_name_compare) != NULL;
  }
  export_names_add(names, ast_str(ast_right(spec)), ast_len(ast_right(spec)));
}
names->lexical = false;
}

static void predeclare_decl(export_names_t *names, sv_ast_t *decl) {
  static const void *dispatch[N__COUNT] = {
    [N_VAR]   = &&l_var,
    [N_FUNC]  = &&l_named,
    [N_CLASS] = &&l_class,
  };

  if ((unsigned)decl->type < N__COUNT && dispatch[decl->type])
    goto *dispatch[decl->type];
  return;

  l_var:
    names->lexical = decl->var_kind != SV_VAR_VAR;
    for (int i = 0; i < ast_argc(decl); i++) {
      sv_ast_t *var = ast_arg(decl, i);
      if (var && var->type == N_VARDECL)
        collect_binding_names(names, ast_left(var));
    }
    names->lexical = false;
    return;
  l_class:
    names->lexical = true;
  l_named:
    if (ast_str(decl) && ast_len(decl) > 0)
      export_names_add(names, ast_str(decl), ast_len(decl));
    names->lexical = false;
    return;
}

static bool has_local_clause(sv_ast_t *program) {
  for (int i = 0; i < ast_argc(program); i++) {
    const sv_ast_t *stmt = ast_arg(program, i);
    if (stmt && stmt->type == N_EXPORT && (stmt->flags & EX_NAMED) && !(stmt->flags & EX_FROM)) return true;
  }
  return false;
}

static void collect_lexical_names(export_names_t *names, sv_ast_t *program) {
  if (!has_local_clause(program)) return;
  for (int i = 0; i < ast_argc(program); i++) {
    sv_ast_t *stmt = ast_arg(program, i);
    if (stmt && stmt->type == N_EXPORT && (stmt->flags & EX_DECL)) stmt = ast_left(stmt);
    if (stmt && (stmt->type == N_CLASS || (stmt->type == N_VAR && stmt->var_kind != SV_VAR_VAR))) predeclare_decl(names, stmt);
  }
  if (names->count > 1) qsort(names->items, (size_t)names->count, sizeof(*names->items), export_name_compare);
}

int esm_export_names(sv_ast_t *program, esm_export_name_t **out) {
  export_names_t names = {0}, lexical = {0};
  collect_lexical_names(&lexical, program);

  for (int i = 0; i < ast_argc(program); i++) {
    sv_ast_t *stmt = ast_arg(program, i);
    if (!stmt || stmt->type != N_EXPORT) continue;
    uint32_t f = stmt->flags;

    if (f & EX_DEFAULT) {
      const sv_ast_t *value = ast_left(stmt);
      names.lexical = !value || value->type != N_FUNC || (value->flags & (FN_ARROW | FN_PAREN));
      export_names_add(&names, "default", 7);
      names.lexical = false;
    }
    else if ((f & EX_DECL) && ast_left(stmt)) predeclare_decl(&names, ast_left(stmt));
    else if ((f & EX_NAMED) || ((f & EX_STAR) && (f & EX_NAMESPACE))) collect_spec_names(&names, (f & EX_FROM) ? &(export_names_t){0} : &lexical, ast_args(stmt));
  }

  if (names.count > 1) qsort(names.items, (size_t)names.count, sizeof(*names.items), export_name_compare);
  free(lexical.items);
  *out = names.items;
  return names.failed || lexical.failed ? -1 : names.count;
}

void esm_predeclare_export(ant_t *js, ant_value_t ns, const char *name, size_t len, bool lexical) {
  if (lkp(js, js_as_obj(ns), name, len).obj) return;
  setprop_cstr_attrs(js, ns, name, len, Ant_Value_Undefined, ANT_PROP_ATTR_ENUMERABLE);
  if (lexical) esm_export_mark_pending(js, ns, name, len);
}

void esm_predeclare_exports(ant_t *js, sv_ast_t *program, ant_value_t ns) {
  if (!program || !is_object_type(ns)) return;
  esm_export_name_t *names;
  int count = esm_export_names(program, &names);
  for (int i = 0; i < count; i++) esm_predeclare_export(js, ns, names[i].str, names[i].len, names[i].lexical);
  free(names);

  ant_object_t *ptr = js_obj_ptr(js_as_obj(ns));
  if (ptr && count >= 0 && js_check_brand(ns, BRAND_MODULE_NAMESPACE)) ptr->flags.extensible = 0;
}
