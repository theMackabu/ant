#pragma once

#include "types.h"
#include "silver/ast.h"

typedef enum : uint8_t { ESM_LINK_NAME, ESM_LINK_STAR, ESM_LINK_NAMESPACE } esm_link_kind_t;

typedef struct {
  esm_link_kind_t kind;
  int request;
  const char *from, *name;
  uint32_t from_len, name_len;
} esm_link_t;

int esm_links_collect(sv_ast_t *program, esm_link_t **out);

void esm_links_declare(ant_t *js, ant_value_t ns, const esm_link_t *links, int count);
ant_value_t esm_link_export(ant_t *js, ant_value_t source, ant_value_t target, const esm_link_t *link, bool loaded);
ant_value_t esm_export_write_interned(ant_t *js, ant_value_t ns, const char *name, size_t len, ant_value_t value);
ant_value_t esm_export_write(ant_t *js, ant_value_t ns, const char *name, size_t len, ant_value_t value);

void esm_export_mark_pending(ant_t *js, ant_value_t ns, const char *name, size_t len);
bool esm_export_is_pending(ant_t *js, ant_value_t ns, const char *name, size_t len);
ant_value_t esm_export_pending_error(ant_t *js, const char *name, size_t len);

bool esm_awaits_unread_export(ant_t *js, ant_value_t ns, const char *name, bool known);
void esm_guard_exports(ant_t *js, ant_value_t ns);
void esm_release_guard(ant_value_t ns);
ant_value_t esm_check_initialized(ant_t *js, ant_value_t obj, const char *interned);

bool esm_has_export(ant_t *js, ant_value_t ns, const char *name, size_t len);
ant_value_t esm_missing_export_error(ant_t *js, ant_value_t ns, const char *name, size_t len);
ant_value_t esm_import_default(ant_t *js, ant_value_t ns);
ant_value_t esm_import_undefined(ant_t *js, ant_value_t ns, const char *name, uint32_t len);

void esm_namespace_sort(ant_t *js, ant_value_t ns);
void esm_namespace_remove(ant_t *js, ant_value_t ns, const char *interned);
