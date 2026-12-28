#include <stdlib.h>
#include "gc/objects.h"
#include "ops/eval_env.h"
#include "silver/eval_env.h"
#include "ops/coercion.h"

ant_value_t sv_eval_read_import(
  ant_t *js, ant_value_t value, const char *name, uint32_t len, bool is_default
) {
  return is_default 
    ? esm_import_default(js, value)
    : sv_import_named_value(js, value, intern_string(js, name, len), len);
}

void sv_eval_write_exports(ant_t *js, ant_value_t ns, const sv_export_name_t *exports, ant_value_t value) {
  for (; exports; exports = exports->next) sv_module_export_to_ns(js, ns, exports->name, exports->len, value);
}

ant_value_t sv_eval_exports_ns(ant_t *js, const sv_frame_t *frame) {
  return sv_export_target_ns(js, frame->callee);
}

void sv_eval_env_gc_mark(ant_t *js, ant_object_t *obj) {
  if (!obj) return;
  
  sv_eval_env_state_t *state = sv_eval_env_state(js_obj_from_ptr(obj));
  if (!state) return;
  
  if (state->func) gc_mark_value(js, mkref(kTypeFunctionInfo, state->func));
  gc_mark_value(js, state->arguments_obj);
  gc_mark_value(js, state->arguments_value);
  gc_mark_value(js, state->exports_ns);
  if (!state->lazy_cells) gc_mark_upvalue_cells(js, state->cells, state->cell_count);
}

void sv_eval_env_gc_free(ant_object_t *obj) {
  ant_object_sidecar_t *sidecar = ant_object_sidecar(obj);
  if (!sidecar || !sidecar->eval_env_state) return;
  
  free(sidecar->eval_env_state);
  sidecar->eval_env_state = NULL;
}

bool sv_global_lexical_lookup(
  ant_t *js, const char *name, size_t len, ant_value_t *out
) {
  if (!js || !name || !js->global_lexical_count) return false;
  const char *interned = intern_find(js, name, len);
  
  if (!interned) return false;
  const ant_global_lexical_t *lex = sv_global_lexical(js, interned);
  
  if (!lex) return false;
  if (out) *out = lex->value;
  
  return true;
}

void sv_global_lexicals_abandon(ant_t *js) {
  bool changed = false;

  for (uint32_t i = 0; i < js->global_lexical_count; i++) {
    ant_global_lexical_t *lex = &js->global_lexicals[i];
    if (!is_empty_slot(lex->value)) continue;
    lex->value = Ant_Value_Undefined;
    lex->is_const = false;
    lex->abandoned = true;
    changed = true;
  }

  if (changed) ant_ic_epoch_bump(js);
}

void sv_eval_env_each_with(
  ant_t *js, ant_value_t env, const char *name, uint32_t len,
  bool declared_by_eval, sv_eval_with_marker_fn fn, void *ctx
) {
  const char *interned = intern_find(js, name, len);
  for (ant_value_t cur = env; is_object_type(cur) && cur != js->global; cur = js_get_proto(js, cur)) {
    const sv_eval_env_state_t *state = sv_eval_env_state(cur);
    if (declared_by_eval && state && state->is_variable) return;
    for (uint32_t i = 0; state && state->scope && i < state->scope->count; i++) {
      const sv_runtime_binding_t *binding = &state->scope->bindings[i];
      if (!binding->name || binding->len == 0) continue;
      if (sv_eval_name_is_with_marker(binding->name, binding->len)) fn(ctx, binding->name, binding->len);
      else if (binding->len == len && memcmp(binding->name, name, len) == 0) return;
    }
    if (state && (state->has_arguments || state->arguments_deferred) && len == 9 && memcmp(name, "arguments", 9) == 0) return;
    if (interned && lkp_interned(cur, interned).obj) return;
  }
}

uint32_t sv_eval_env_layout(ant_t *js, ant_value_t env, const void **levels, uint32_t max) {
  uint32_t count = 0;

  for (ant_value_t cur = env; cur != js->global; cur = ant_shape_proto(js_obj_ptr(cur)->shape)) {
    if (vtype(cur) != kTypeObject || count == max) return 0;
    const ant_object_t *obj = js_obj_ptr(cur);
    const sv_eval_env_state_t *state = sv_eval_env_state(cur);
    if (!state || obj->prop_count || obj->flags.is_exotic || !obj->shape) return 0;

    const void *level = state->is_variable ? (const void *)state->func : (const void *)state->scope;
    if (!level) return 0;
    levels[count++] = level;
  }

  return count;
}

const sv_eval_scope_flags_t *sv_eval_env_flags(ant_value_t env) {
  static const sv_eval_scope_flags_t none = {0};
  if (!is_object_type(env)) return &none;
  const sv_eval_env_state_t *state = sv_eval_env_state(env);
  return state && state->scope ? &state->scope->flags : &none;
}

bool sv_eval_scope_shadows_global(
  ant_t *js, const sv_frame_t *frame, const sv_eval_scope_t *scope, const char *name, uint32_t len
) {
  for (;;) {
    for (uint32_t i = 0; i < scope->count; i++) {
      const sv_runtime_binding_t *binding = &scope->bindings[i];
      if (sv_eval_binding_visible(binding) && binding->len == len && memcmp(binding->name, name, len) == 0) return true;
    }
    if (!scope->parent) break;
    scope = sv_func_eval_scope(frame->func, scope->parent - 1);
  }

  return sv_eval_env_shadows_global(js, sv_frame_eval_env(js, frame), name, len);
}

bool sv_eval_env_shadows_global(ant_t *js, ant_value_t env, const char *name, uint32_t len) {
  const char *interned = intern_string(js, name, len);
  
  for (ant_value_t cur = env; is_object_type(cur) && cur != js->global; cur = js_get_proto(js, cur)) {
    if (sv_eval_env_find_binding(sv_eval_env_state(cur), name, len)) return true;
    if (interned && lkp_interned(cur, interned).obj) return true;
  }
  
  return false;
}
