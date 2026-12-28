#pragma once

#include "types.h"
#include "silver/eval_scope_flags.h"

struct sv_eval_scope;
struct sv_export_name;
typedef void (*sv_eval_with_marker_fn)(void *ctx, const char *marker, uint32_t len);

void sv_eval_env_gc_mark(ant_t *js, ant_object_t *obj);
void sv_eval_env_gc_free(ant_object_t *obj);
void sv_global_lexicals_abandon(ant_t *js);

void sv_eval_env_each_with(
  ant_t *js, ant_value_t env, const char *name, uint32_t len,
  bool declared_by_eval, sv_eval_with_marker_fn fn, void *ctx
);

void sv_eval_write_exports(
  ant_t *js, ant_value_t ns, 
  const struct sv_export_name *exports, ant_value_t value
);

const sv_eval_scope_flags_t *sv_eval_env_flags(ant_value_t env);
uint32_t sv_eval_env_layout(ant_t *js, ant_value_t env, const void **levels, uint32_t max);

ant_value_t sv_eval_exports_ns(ant_t *js, const struct sv_frame *frame);
ant_value_t sv_eval_read_import(ant_t *js, ant_value_t value, const char *name, uint32_t len, bool is_default);

bool sv_global_lexical_lookup(ant_t *js, const char *name, size_t len, ant_value_t *out);
bool sv_eval_env_shadows_global(ant_t *js, ant_value_t env, const char *name, uint32_t len);
bool sv_eval_scope_shadows_global(ant_t *js, const struct sv_frame *frame, const struct sv_eval_scope *scope, const char *name, uint32_t len);

static inline bool sv_eval_name_is_with_marker(const char *name, uint32_t len) {
  return len > 0 && name[0] == '\x01';
}
