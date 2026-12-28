#pragma once

#include "hash.h"
#include "shapes.h"
#include "gc/roots.h"
#include "descriptors.h"
#include "protectors.h"
#include "silver/engine.h"
#include "silver/eval_env.h"

typedef struct sv_eval_env_state {
  sv_func_t *func;
  const sv_eval_scope_t *scope;
  sv_frame_t *frame;
  uint32_t cell_count;
  uint32_t cell_cap;
  bool is_variable;
  bool has_arguments;
  bool arguments_deferred;
  bool leaf_busy;
  bool lazy_cells;
  ant_value_t arguments_obj;
  ant_value_t arguments_value;
  ant_value_t exports_ns;
  uint64_t serial;
  sv_upvalue_t *cells[];
} sv_eval_env_state_t;

static const sv_runtime_binding_t sv_eval_arguments_binding = {
  .name = "arguments", .len = 9, .kind = SV_EVAL_BIND_ARGUMENTS,
};

static inline void sv_eval_env_set_arguments(ant_t *js, ant_value_t env, sv_eval_env_state_t *state, ant_value_t value) {
  state->arguments_value = value;
  state->has_arguments = true;
  gc_write_barrier(js, js_obj_ptr(js_as_obj(env)), value);
}

static inline bool sv_eval_binding_visible(const sv_runtime_binding_t *binding) {
  return binding && binding->name && binding->len > 0;
}

static inline sv_eval_env_state_t *sv_eval_env_state(ant_value_t env) {
  if (!is_object_type(env)) return NULL;
  return (sv_eval_env_state_t *)ant_object_eval_env_state(js_obj_ptr(js_as_obj(env)));
}

static inline bool sv_eval_env_state_attach(ant_value_t env, sv_eval_env_state_t *state) {
  ant_object_t *obj = js_obj_ptr(js_as_obj(env));
  if (!obj || !state) return false;

  ant_object_sidecar_t *sidecar = ant_object_ensure_sidecar(obj);
  if (!sidecar) return false;
  sidecar->eval_env_state = state;

  return true;
}

typedef struct {
  sv_upvalue_t **link;
  ant_value_t *slot;
} sv_eval_capture_cursor_t;

static inline sv_upvalue_t *sv_eval_capture_upvalue(sv_vm_t *vm, ant_value_t *slot, sv_eval_capture_cursor_t *cursor) {
  if (!vm || !slot) return NULL;

  sv_upvalue_t **pp = cursor->link && (uintptr_t)slot < (uintptr_t)cursor->slot ? cursor->link : &vm->open_upvalues;
  while (*pp && (uintptr_t)(*pp)->location > (uintptr_t)slot) pp = &(*pp)->next;
  cursor->link = pp;
  cursor->slot = slot;
  if (*pp && (*pp)->location == slot) return *pp;

  sv_upvalue_t *uv = js_upvalue_alloc(vm->js);
  if (!uv) return NULL;

  uv->location = slot;
  uv->next = *pp;
  *pp = uv;
  
  if (vm->fp >= 0 && vtype(vm->frames[vm->fp].arguments_obj) != kTypeUndefined)
    js_arguments_link_upvalue(vm->js, &vm->frames[vm->fp], uv);

  return uv;
}

static inline sv_upvalue_t *sv_eval_capture_binding(
  sv_vm_t *vm, sv_frame_t *frame,
  const sv_runtime_binding_t *binding, sv_eval_capture_cursor_t *cursor
) {
  if (!vm || !frame || !frame->func || !binding) return NULL;
  switch (binding->kind & SV_EVAL_BIND_KIND_MASK) {
    case SV_EVAL_BIND_PARAM:
      if (!frame->bp || (int)binding->index >= sv_frame_arg_slots(frame)) return NULL;
      return sv_eval_capture_upvalue(vm, &frame->bp[binding->index], cursor);
    case SV_EVAL_BIND_LOCAL:
      if (!frame->lp || binding->index >= (uint16_t)frame->func->max_locals) return NULL;
      return sv_eval_capture_upvalue(vm, &frame->lp[binding->index], cursor);
    case SV_EVAL_BIND_UPVALUE:
      if (!frame->upvalues || binding->index >= (uint16_t)frame->upvalue_count) return NULL;
      return frame->upvalues[binding->index];
    default: return NULL;
  }
}

static inline sv_eval_env_state_t *sv_eval_env_state_create(
  sv_vm_t *vm, sv_frame_t *frame, const sv_eval_scope_t *scope
) {
  if (!vm || !frame || !scope) return NULL;
  size_t size = sizeof(sv_eval_env_state_t) + (size_t)scope->count * sizeof(sv_upvalue_t *);
  
  sv_eval_env_state_t *state = calloc(1, size);
  if (!state) return NULL;

  state->func = frame->func;
  state->scope = scope;
  state->cell_count = scope->count;
  state->cell_cap = scope->count;
  state->arguments_obj = frame->arguments_obj;

  sv_eval_capture_cursor_t cursor = {0};
  for (uint32_t i = 0; i < scope->count; i++) {
    state->cells[i] = sv_eval_capture_binding(vm, frame, &scope->bindings[i], &cursor);
    if (!state->cells[i]) { free(state); return NULL; }
  }
  
  return state;
}

__attribute__((noinline)) sv_upvalue_t *sv_eval_lazy_cell(sv_eval_env_state_t *state, uint32_t index);

static inline sv_upvalue_t *sv_eval_state_cell(const sv_eval_env_state_t *state, uint32_t index) {
  sv_upvalue_t *cell = state->cells[index];
  return cell || !state->lazy_cells ? cell : sv_eval_lazy_cell((sv_eval_env_state_t *)state, index);
}

static inline bool sv_eval_env_state_current(
  const sv_eval_env_state_t *state, const sv_frame_t *frame, const sv_eval_scope_t *scope
) {
  if (state->func != frame->func || state->scope != scope || state->cell_count != scope->count) return false;
  if (state->arguments_obj != frame->arguments_obj) return false;
  for (uint32_t i = 0; i < scope->count; i++) {
    const sv_runtime_binding_t *binding = &scope->bindings[i];
    const sv_upvalue_t *cell = state->cells[i];
    switch (binding->kind & SV_EVAL_BIND_KIND_MASK) {
      case SV_EVAL_BIND_PARAM:
        if (!frame->bp || cell->location != &frame->bp[binding->index]) return false;
        break;
      case SV_EVAL_BIND_LOCAL:
        if (!frame->lp || cell->location != &frame->lp[binding->index]) return false;
        break;
      default:
        if (!frame->upvalues || binding->index >= (uint16_t)frame->upvalue_count) return false;
        if (cell != frame->upvalues[binding->index]) return false;
        break;
    }
  }
  return true;
}

static inline const sv_runtime_binding_t *sv_eval_env_find_binding(
  const sv_eval_env_state_t *state, const char *name, uint32_t len
) {
  if (!state || !name) return NULL;
  
  for (uint32_t i = 0; state->scope && i < state->scope->count; i++) {
    const sv_runtime_binding_t *binding = &state->scope->bindings[i];
    if (
      sv_eval_binding_visible(binding) && binding->len == len &&
      memcmp(binding->name, name, len) == 0
    ) return binding;
  }
  
  bool arguments = state->has_arguments && len == sv_eval_arguments_binding.len && memcmp(name, sv_eval_arguments_binding.name, len) == 0;
  return arguments ? &sv_eval_arguments_binding : NULL;
}

static inline bool sv_eval_binding_load(
  const sv_eval_env_state_t *state,
  const sv_runtime_binding_t *binding, ant_value_t *out
) {
  if (!state || !binding || !out) return false;
  
  if (binding->kind & SV_EVAL_BIND_ARGUMENTS) {
    *out = state->arguments_value;
    return true;
  }
  
  if (!state->scope) return false;
  ptrdiff_t index = binding - state->scope->bindings;
  
  if (index < 0 || (uint32_t)index >= state->cell_count) return false;
  sv_upvalue_t *uv = sv_eval_state_cell(state, (uint32_t)index);
  
  if (!uv) return false;
  *out = *uv->location;
  
  return true;
}

__attribute__((always_inline))
static inline bool sv_eval_binding_store(
  ant_t *js, const sv_eval_env_state_t *state,
  const sv_runtime_binding_t *binding, ant_value_t value
) {
  if (!state || !binding || binding->is_const || !state->scope) return false;
  if (binding->kind & SV_EVAL_BIND_ARGUMENTS) return false;
  ptrdiff_t index = binding - state->scope->bindings;
  
  if (index < 0 || (uint32_t)index >= state->cell_count) return false;
  sv_upvalue_t *uv = sv_eval_state_cell(state, (uint32_t)index);
  
  if (!uv) return false;
  sv_upvalue_store(js, uv, value);
  
  if (
    (binding->kind & SV_EVAL_BIND_KIND_MASK) == SV_EVAL_BIND_PARAM &&
    vtype(state->arguments_obj) != kTypeUndefined
  ) js_arguments_sync_slot(js, state->arguments_obj, binding->index, value);
  if (__builtin_expect(binding->exports != NULL, 0)) sv_eval_write_exports(js, state->exports_ns, binding->exports, value);
    
  return true;
}

static inline bool sv_eval_env_try_get(
  ant_t *js, ant_value_t env, const char *name, uint32_t len, ant_value_t *out
) {
  sv_eval_env_state_t *state = sv_eval_env_state(env);
  const sv_runtime_binding_t *binding =
    sv_eval_env_find_binding(state, name, len);
    
  if (!binding) return false;
  if (!sv_eval_binding_load(state, binding, out)) *out = Ant_Value_Undefined;
  
  else if (is_empty_slot(*out)) *out = js_mkerr_typed(
    js, JS_ERR_REFERENCE,
    "Cannot access '%.*s' before initialization", (int)len, name
  );
  
  else if (binding->kind & (SV_EVAL_BIND_IMPORT_DEFAULT | SV_EVAL_BIND_IMPORT_NAMED))
    *out = sv_eval_read_import(js, *out, binding->import_name, binding->import_len,
      (binding->kind & SV_EVAL_BIND_IMPORT_DEFAULT) != 0);

  return true;
}

bool sv_eval_env_try_put(
  ant_t *js, ant_value_t env, const char *name, uint32_t len,
  ant_value_t value, ant_value_t *out
);

static inline bool sv_eval_env_has_binding(ant_value_t env, const char *name, uint32_t len) {
  return sv_eval_env_find_binding(sv_eval_env_state(env), name, len) != NULL;
}

static inline ant_value_t sv_eval_arguments(ant_t *js, sv_vm_t *vm, sv_frame_t *frame) {
  if (vtype(frame->arguments_obj) == kTypeUndefined) {
    int mapped = sv_frame_is_strict(frame) ? 0 : frame->func->param_count;
    if (mapped > frame->argc) mapped = frame->argc;
    frame->arguments_obj = js_create_arguments_object(js, vm, frame->callee, frame,
      frame->argc, mapped, sv_frame_is_strict(frame));
  }
  return frame->arguments_obj;
}

ant_value_t sv_eval_capture_env(
  sv_vm_t *vm, ant_t *js, sv_frame_t *frame, uint32_t scope_index
);

ant_value_t sv_eval_capture_scope_env(
  sv_vm_t *vm, ant_t *js, sv_frame_t *frame, const sv_eval_scope_t *scope
);

ant_value_t sv_eval_capture_closure_env(
  sv_vm_t *vm, ant_t *js, sv_frame_t *frame, uint32_t scope_index
);

ant_value_t sv_eval_leaf_env_acquire(
  sv_vm_t *vm, ant_t *js, sv_frame_t *frame, const sv_eval_scope_t *scope
);

static inline void sv_eval_leaf_env_release(ant_value_t env) {
  sv_eval_env_state_t *state = (sv_eval_env_state_t *)ant_object_eval_env_state((ant_object_t *)vptr(env));
  state->leaf_busy = false;
  state->cell_count = 0;
  state->frame = NULL;
  state->func = NULL;
  state->arguments_obj = Ant_Value_Undefined;
}

static inline ant_value_t sv_eval_init_variable_env(sv_vm_t *vm, ant_t *js, sv_frame_t *frame) {
  ant_value_t env = js_mkobj_with_proto(js, sv_frame_eval_env(js, frame));
  if (is_err(env)) return env;
  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, env);
  sv_eval_env_state_t *state = calloc(1, sizeof(*state));
  if (!state || !sv_eval_env_state_attach(env, state)) {
    free(state);
    env = js_mkerr(js, "failed to create eval variable environment");
  } else {
    state->func = frame->func;
    state->arguments_obj = Ant_Value_Undefined;
    state->is_variable = true;
    frame->eval_env = env;
    state->arguments_deferred = !frame->func->is_arrow;
  }
  GC_ROOT_RESTORE(js, mark);
  return env;
}

ant_value_t sv_eval_bind_scope_arguments(sv_vm_t *vm, ant_t *js, sv_frame_t *frame, ant_value_t env, uint8_t uses);

static inline ant_value_t sv_eval_bind_arguments(sv_vm_t *vm, ant_t *js, sv_frame_t *frame, ant_value_t env, uint8_t uses) {
  const sv_func_t *func = frame->func;
  if (!func->lazy_eval_env) {
    if (func->is_arrow || func->is_eval) return Ant_Value_Undefined;
    if (!func->is_strict && !(uses & SV_EVAL_READS_ARGUMENTS)) return Ant_Value_Undefined;
    return sv_eval_bind_scope_arguments(vm, js, frame, env, uses);
  }

  sv_eval_env_state_t *variable = sv_eval_env_state(frame->eval_env);
  if (!variable || !variable->arguments_deferred || variable->func != func) return Ant_Value_Undefined;
  if (!(uses & SV_EVAL_READS_ARGUMENTS)) return Ant_Value_Undefined;

  ant_value_t arguments = sv_eval_arguments(js, vm, frame);
  if (is_err(arguments)) return arguments;

  variable->arguments_deferred = false;
  sv_eval_env_set_arguments(js, frame->eval_env, variable, arguments);

  sv_eval_env_state_t *state = sv_eval_env_state(env);
  if (state) {
    state->arguments_obj = arguments;
    gc_write_barrier(js, js_obj_ptr(js_as_obj(env)), arguments);
  }

  return Ant_Value_Undefined;
}

static inline ant_value_t sv_eval_variable_env(sv_vm_t *vm, ant_t *js, sv_frame_t *frame) {
  if (!frame->func->lazy_eval_env) return sv_frame_eval_env(js, frame);
  if (is_object_type(frame->eval_env)) {
    sv_eval_env_state_t *state = sv_eval_env_state(frame->eval_env);
    if (state && state->is_variable && state->func == frame->func) return frame->eval_env;
  }
  return sv_eval_init_variable_env(vm, js, frame);
}

static inline uint32_t sv_global_lexical_hash(const char *interned) {
  return (uint32_t)ant_hash_mix(
    (uint64_t)(uintptr_t)interned ^ ant_hash_secret[0], ant_hash_secret[1]);
}

static inline ant_global_lexical_t *sv_global_lexical(ant_t *js, const char *interned) {
  if (__builtin_expect(js->global_lexical_count == 0, 1)) return NULL;
  uint32_t mask = js->global_lexical_index_cap - 1;

  for (uint32_t i = sv_global_lexical_hash(interned) & mask;; i = (i + 1) & mask) {
    uint32_t slot = js->global_lexical_index[i];
    if (!slot) return NULL;
    if (js->global_lexicals[slot - 1].name == interned) return &js->global_lexicals[slot - 1];
  }
}

static inline void sv_global_lexical_index_insert(ant_t *js, uint32_t entry) {
  uint32_t mask = js->global_lexical_index_cap - 1;
  uint32_t i = sv_global_lexical_hash(js->global_lexicals[entry].name) & mask;
  while (js->global_lexical_index[i]) i = (i + 1) & mask;
  js->global_lexical_index[i] = entry + 1;
}

static inline ant_value_t sv_global_lexical_get(ant_t *js, const ant_global_lexical_t *lex) {
  if (!is_empty_slot(lex->value)) return lex->value;
  return js_mkerr_typed(js, JS_ERR_REFERENCE,
    "Cannot access '%.*s' before initialization", (int)lex->len, lex->name);
}

static inline ant_value_t sv_global_lexical_set(
  ant_t *js, ant_global_lexical_t *lex, ant_value_t value, bool initialize
) {
  if (!initialize && is_empty_slot(lex->value)) 
    return sv_global_lexical_get(js, lex);
  if (!initialize && lex->is_const)
    return js_mkerr_typed(js, JS_ERR_TYPE, "assignment to constant variable");
  lex->value = value;
  return value;
}

static inline bool sv_eval_envs_bind(
  ant_t *js, ant_value_t env, ant_value_t target,
  const sv_eval_decl_t *name, uint8_t with, uint8_t without
) {
  for (ant_value_t current = env; current != target; current = js_get_proto(js, current)) {
    const sv_runtime_binding_t *binding = sv_eval_env_find_binding(sv_eval_env_state(current), name->str, name->len);
    if (binding && (binding->kind & with) == with && !(binding->kind & without)) return true;
  }
  return false;
}

static inline bool sv_global_sandboxed(const ant_t *js) {
  return __builtin_expect(is_object_type(js->global_sandbox), 0);
}

static inline __attribute__((noinline, cold)) bool sv_sandbox_has(ant_t *js, const char *interned, uint32_t len) {
  ant_value_t sandbox = js->global_sandbox;
  if (!is_proxy(sandbox)) return lkp_proto(js, sandbox, interned, len).obj != NULL;
  ant_value_t has = js_proxy_has(js, sandbox, interned, len);
  return is_err(has) || js_truthy(js, has);
}

__attribute__((noinline, cold)) bool sv_sandbox_global_lookup(
  ant_t *js, const char *interned, uint32_t len, ant_value_t *out
);

void sv_eval_env_absence_changed(ant_t *js, ant_object_t *env);

static inline ant_value_t sv_eval_declare_vars(
  ant_t *js, sv_func_t *func, ant_value_t env, bool configurable
) {
  sv_func_metadata_t *metadata = sv_func_metadata(func);
  if (!metadata || !metadata->eval_var_count) return Ant_Value_Undefined;
  ant_value_t target = env;
  while (is_object_type(target) && target != js->global) {
    sv_eval_env_state_t *state = sv_eval_env_state(target);
    if (state && state->is_variable) break;
    target = js_get_proto(js, target);
  }
  if (!is_object_type(target)) return js_mkerr(js, "missing eval variable environment");
  bool global = target == js->global;

  for (uint32_t i = 0; i < metadata->eval_var_count; i++) {
    sv_eval_decl_t *name = &metadata->eval_vars[i];
    bool conflicts = sv_eval_envs_bind(js, env, target, name, SV_EVAL_BIND_LEXICAL, 0) ||
      (global && sv_global_lexical(js, name->str));
    if (conflicts && !name->annex_b) return js_mkerr_typed(js, JS_ERR_SYNTAX,
      "Identifier '%.*s' has already been declared", (int)name->len, name->str);
  }

  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, env);
  GC_ROOT_PIN(js, target);
  ant_value_t result = Ant_Value_Undefined;
  
  bool sandboxed = global && sv_global_sandboxed(js);
  ant_value_t holder = sandboxed ? js->global_sandbox : target;

  for (uint32_t i = 0; i < metadata->eval_var_count; i++) {
    sv_eval_decl_t *name = &metadata->eval_vars[i];
    
    bool exists = sv_eval_envs_bind(js, env, target, name, 0, SV_EVAL_BIND_CATCH)         ||
      (!global && sv_eval_env_has_binding(target, name->str, name->len))                  ||
      lkp_interned(target, name->str).obj || (global && sv_global_lexical(js, name->str)) ||
      (sandboxed && sv_sandbox_has(js, name->str, name->len));
    
    if (exists) continue;
    if (!global && ((ant_object_t *)vptr(target))->flags.guards_absence) sv_eval_env_absence_changed(js, (ant_object_t *)vptr(target));
    result = setprop_interned(js, holder, name->str, name->len, Ant_Value_Undefined);
    
    if (is_err(result)) break;
    if (!configurable && !sandboxed) js_set_descriptor(js, target, name->str, name->len, JS_DESC_W | JS_DESC_E);
  }
  
  GC_ROOT_RESTORE(js, mark);
  return result;
}

static inline ant_value_t sv_eval_store_function(
  ant_t *js, ant_value_t env, const char *name, uint32_t len, ant_value_t value
) {
  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, env);
  GC_ROOT_PIN(js, value);

  ant_value_t result = Ant_Value_Undefined;
  for (ant_value_t current = env; is_object_type(current); current = js_get_proto(js, current)) {
    sv_eval_env_state_t *state = sv_eval_env_state(current);
    if (current == js->global && sv_global_lexical(js, name)) break;

    bool provided = state && state->is_variable && sv_eval_env_find_binding(state, name, len);
    if (provided && sv_eval_env_try_put(js, current, name, len, value, &result)) break;

    if (current == js->global || (state && state->is_variable)) {
      ant_value_t holder = current == js->global && sv_global_sandboxed(js) ? js->global_sandbox : current;
      result = setprop_interned(js, holder, name, len, value);
      break;
    }

    const sv_runtime_binding_t *binding = sv_eval_env_find_binding(state, name, len);
    if (binding && (binding->kind & SV_EVAL_BIND_LEXICAL)) break;
    if (binding && !(binding->kind & SV_EVAL_BIND_CATCH) &&
      sv_eval_env_try_put(js, current, name, len, value, &result)) break;
  }

  GC_ROOT_RESTORE(js, mark);
  return result;
}

static inline bool sv_global_has_restricted_prop(ant_t *js, const char *interned) {
  ant_object_t *ptr = js_obj_ptr(js_as_obj(js->global));
  if (!ptr || !ptr->shape) return false;
  int32_t slot = ant_shape_lookup_interned(ptr->shape, interned);
  if (slot < 0) return false;
  const ant_shape_prop_t *prop = ant_shape_prop_at(ptr->shape, (uint32_t)slot);
  return prop && !(prop->attrs & ANT_PROP_ATTR_CONFIGURABLE);
}

static inline ant_value_t sv_global_declare(ant_t *js, sv_func_t *func) {
  sv_func_metadata_t *metadata = sv_func_metadata(func);
  if (!metadata) return Ant_Value_Undefined;

  uint32_t fresh = 0;
  for (uint32_t i = 0; i < metadata->global_lexical_count; i++) {
    sv_eval_decl_t *decl = &metadata->global_lexicals[i];
    ant_global_lexical_t *lex = sv_global_lexical(js, decl->str);
    if (sv_global_has_restricted_prop(js, decl->str) || (lex && !lex->abandoned))
      return js_mkerr_typed(js, JS_ERR_SYNTAX, "Identifier '%.*s' has already been declared", (int)decl->len, decl->str);
    fresh += !lex;
  }

  ant_value_t result = sv_eval_declare_vars(js, func, js->global, false);
  if (is_err(result) || metadata->global_lexical_count == 0) return result;

  uint32_t count = js->global_lexical_count + fresh;
  if (count > js->global_lexical_cap) {
    uint32_t cap = js->global_lexical_cap ? js->global_lexical_cap : 16;
    while (cap < count) cap *= 2;
    ant_global_lexical_t *grown = realloc(js->global_lexicals, (size_t)cap * sizeof(*grown));
    if (!grown) return js_mkerr(js, "out of memory while declaring global lexicals");
    js->global_lexicals = grown;
    js->global_lexical_cap = cap;
  }

  bool reindex = count * 2 > js->global_lexical_index_cap;
  if (reindex) {
    uint32_t index_cap = js->global_lexical_index_cap ? js->global_lexical_index_cap : 32;
    while (index_cap < count * 2) index_cap *= 2;

    uint32_t *index = calloc(index_cap, sizeof(*index));
    if (!index) return js_mkerr(js, "out of memory while declaring global lexicals");

    free(js->global_lexical_index);
    js->global_lexical_index = index;
    js->global_lexical_index_cap = index_cap;

    for (uint32_t i = 0; i < js->global_lexical_count; i++)
      sv_global_lexical_index_insert(js, i);
  }
  
  for (uint32_t i = 0; i < metadata->global_lexical_count; i++) {
    sv_eval_decl_t *decl = &metadata->global_lexicals[i];
    ant_global_lexical_t *lex = sv_global_lexical(js, decl->str);
    if (lex) {
      *lex = (ant_global_lexical_t){
        .name = lex->name, .len = lex->len,
        .is_const = decl->is_const, .value = T_EMPTY,
      };
      continue;
    }
    js->global_lexicals[js->global_lexical_count++] = (ant_global_lexical_t){
      .name = decl->str, .len = decl->len, 
      .is_const = decl->is_const, .value = T_EMPTY,
    };
    sv_global_lexical_index_insert(js, js->global_lexical_count - 1);
    if (decl->len == 4 && memcmp(decl->str, "eval", 4) == 0) ant_protector_break(js, ANT_PROTECTOR_GLOBAL_EVAL);
  }

  ant_ic_epoch_bump(js);
  return Ant_Value_Undefined;
}

#ifdef SV_OPS_IMPLEMENTATION

__attribute__((noinline, cold)) void sv_eval_env_absence_changed(ant_t *js, ant_object_t *env) {
  env->flags.guards_absence = 0;
  if (++js->eval_var_epoch == 0) ant_ic_epoch_bump(js);
}

bool sv_eval_env_try_put(
  ant_t *js, ant_value_t env, const char *name, uint32_t len,
  ant_value_t value, ant_value_t *out
) {
  sv_eval_env_state_t *state = sv_eval_env_state(env);
  const sv_runtime_binding_t *binding =
    sv_eval_env_find_binding(state, name, len);
  if (!binding) return false;

  if (binding->kind & SV_EVAL_BIND_ARGUMENTS) {
    sv_eval_env_set_arguments(js, env, state, value);
    *out = value;
    return true;
  }

  ant_value_t current;
  if (!sv_eval_binding_load(state, binding, &current))
    *out = js_mkerr(js, "invalid direct eval binding");
  else if (is_empty_slot(current)) *out = js_mkerr_typed(
    js, JS_ERR_REFERENCE,
    "Cannot access '%.*s' before initialization", (int)len, name
  );
  else if (binding->is_const)
    *out = js_mkerr_typed(js, JS_ERR_TYPE, "assignment to constant variable");
  else if (!sv_eval_binding_store(js, state, binding, value))
    *out = js_mkerr(js, "invalid direct eval binding");  
  else *out = value;

  return true;
}

static inline ant_value_t sv_eval_env_parent(ant_value_t env) {
  return ant_shape_proto(js_obj_ptr(js_as_obj(env))->shape);
}

static bool sv_eval_closure_env_current(
  ant_t *js, ant_value_t env, sv_frame_t *frame, const sv_eval_scope_t *scope
) {
  for (;;) {
    sv_eval_env_state_t *state = sv_eval_env_state(env);
    if (!state || state->is_variable) return false;
    ant_value_t parent = sv_eval_env_parent(env);
    if (!scope->parent && parent != sv_frame_eval_env(js, frame)) return false;
    if (!sv_eval_env_state_current(state, frame, scope)) return false;
    if (!scope->parent) return true;
    env = parent;
    scope = sv_func_eval_scope(frame->func, scope->parent - 1);
  }
}

static __attribute__((noinline)) ant_value_t sv_eval_closure_env_find(
  ant_t *js, sv_frame_t *frame, uint32_t scope_index
) {
  const sv_eval_scope_t *scope = sv_func_eval_scope(frame->func, scope_index);
  ant_value_t cached = js->eval_closure_env;
  for (int depth = 0; depth < 8; depth++) {
    sv_eval_env_state_t *state = sv_eval_env_state(cached);
    if (!state || state->func != frame->func) break;
    if (state->scope == scope) return sv_eval_closure_env_current(js, cached, frame, scope) ? cached : Ant_Value_Undefined;
    cached = sv_eval_env_parent(cached);
  }
  return Ant_Value_Undefined;
}

ant_value_t sv_eval_capture_closure_env(
  sv_vm_t *vm, ant_t *js, sv_frame_t *frame, uint32_t scope_index
) {
  if (js->eval_closure_root == frame->eval_env) {
    ant_value_t cached = sv_eval_closure_env_find(js, frame, scope_index);
    if (cached != Ant_Value_Undefined) return cached;
  }

  ant_value_t env = sv_eval_capture_env(vm, js, frame, scope_index);
  if (!is_err(env)) {
    js->eval_closure_env = env;
    js->eval_closure_root = frame->eval_env;
  }
  return env;
}

ant_value_t sv_eval_capture_env(
  sv_vm_t *vm, ant_t *js, sv_frame_t *frame, uint32_t scope_index
) {
  return sv_eval_capture_scope_env(vm, js, frame, sv_func_eval_scope(frame->func, scope_index));
}

ant_value_t sv_eval_capture_scope_env(
  sv_vm_t *vm, ant_t *js, sv_frame_t *frame, const sv_eval_scope_t *scope
) {
  ant_value_t parent = scope->parent
    ? sv_eval_capture_closure_env(vm, js, frame, scope->parent - 1)
    : sv_eval_variable_env(vm, js, frame);
  if (is_err(parent)) return parent;
  GC_ROOT_SAVE(mark, js);
  GC_ROOT_PIN(js, parent);
  ant_value_t env = js_mkobj_with_proto(js, parent);
  if (is_err(env)) { GC_ROOT_RESTORE(js, mark); return env; }
  GC_ROOT_PIN(js, env);
  bool provides = !scope->parent && !frame->func->is_arrow && !frame->func->is_eval && !scope->binds_arguments;
  sv_eval_env_state_t *state = sv_eval_env_state_create(vm, frame, scope);
  if (!state || !sv_eval_env_state_attach(env, state)) {
    free(state);
    env = js_mkerr(js, "failed to capture eval environment");
  } else {
    state->arguments_deferred = provides;
    if (scope->has_exports) state->exports_ns = sv_eval_exports_ns(js, frame);
  }
  GC_ROOT_RESTORE(js, mark);
  return env;
}

static __attribute__((noinline)) ant_value_t sv_eval_leaf_env_create(
  ant_t *js, ant_value_t parent, uint32_t count
) {
  uint32_t cap = count < 8 ? 8 : count;
  ant_value_t env = js_mkobj_with_proto(js, parent);
  if (is_err(env)) return env;

  sv_eval_env_state_t *state = calloc(1, sizeof(*state) + (size_t)cap * (sizeof(sv_upvalue_t *) + sizeof(sv_upvalue_t)));
  if (!state || !sv_eval_env_state_attach(env, state)) {
    free(state);
    return js_mkerr(js, "failed to capture eval environment");
  }

  state->cell_cap = cap;
  return env;
}

ant_value_t sv_eval_leaf_env_acquire(
  sv_vm_t *vm, ant_t *js, sv_frame_t *frame, const sv_eval_scope_t *scope
) {
  ant_value_t parent = sv_frame_eval_env(js, frame);
  ant_value_t env = js->eval_leaf_env;
  sv_eval_env_state_t *state = vtype(env) == kTypeObject
    ? (sv_eval_env_state_t *)ant_object_eval_env_state((ant_object_t *)vptr(env)) : NULL;

  if (state && !state->leaf_busy && state->cell_cap >= scope->count) {
    ant_object_set_proto(js, (ant_object_t *)vptr(env), parent);
  } else {
    env = sv_eval_leaf_env_create(js, parent, scope->count);
    if (is_err(env)) return env;
    state = sv_eval_env_state(env);
    js->eval_leaf_env = env;
  }

  state->leaf_busy = true;
  state->lazy_cells = true;
  state->serial = 0;
  state->func = frame->func;
  state->scope = scope;
  state->frame = frame;
  state->arguments_obj = frame->arguments_obj;
  state->exports_ns = scope->has_exports ? sv_eval_exports_ns(js, frame) : Ant_Value_Undefined;
  state->cell_count = scope->count;
  memset(state->cells, 0, (size_t)scope->count * sizeof(state->cells[0]));

  return env;
}

sv_upvalue_t *sv_eval_lazy_cell(sv_eval_env_state_t *state, uint32_t index) {
  const sv_runtime_binding_t *binding = &state->scope->bindings[index];
  sv_frame_t *frame = state->frame;
  sv_upvalue_t *cell = (sv_upvalue_t *)(state->cells + state->cell_cap) + index;
  ant_value_t *slot = NULL;

  switch (binding->kind & SV_EVAL_BIND_KIND_MASK) {
    case SV_EVAL_BIND_PARAM:
      if (frame->bp && (int)binding->index < sv_frame_arg_slots(frame)) slot = &frame->bp[binding->index];
      break;
    case SV_EVAL_BIND_LOCAL:
      if (frame->lp && binding->index < (uint16_t)frame->func->max_locals) slot = &frame->lp[binding->index];
      break;
    default:
      if (!frame->upvalues || binding->index >= (uint16_t)frame->upvalue_count) return NULL;
      return state->cells[index] = frame->upvalues[binding->index];
  }

  if (!slot) return NULL;
  cell->location = slot;
  return state->cells[index] = cell;
}

__attribute__((noinline)) ant_value_t sv_eval_bind_scope_arguments(
  sv_vm_t *vm, ant_t *js, sv_frame_t *frame, ant_value_t env, uint8_t uses
) {
  bool binds_params = false;
  ant_value_t root = env;
  sv_eval_env_state_t *state = sv_eval_env_state(root);
  for (;; state = sv_eval_env_state(root)) {
    binds_params |= state->scope->binds_params;
    if (!state->scope->parent) break;
    root = sv_eval_env_parent(root);
  }
  if (!state->arguments_deferred) return Ant_Value_Undefined;
  if (!(uses & SV_EVAL_READS_ARGUMENTS) && !binds_params) return Ant_Value_Undefined;

  ant_value_t arguments = sv_eval_arguments(js, vm, frame);
  if (is_err(arguments)) return arguments;

  state->arguments_deferred = false;
  state->arguments_obj = arguments;
  sv_eval_env_set_arguments(js, root, state, arguments);
  for (ant_value_t current = env; current != root; current = sv_eval_env_parent(current)) {
    sv_eval_env_state(current)->arguments_obj = arguments;
    gc_write_barrier(js, js_obj_ptr(js_as_obj(current)), arguments);
  }

  return Ant_Value_Undefined;
}

__attribute__((noinline, cold)) bool sv_sandbox_global_lookup(
  ant_t *js, const char *interned, uint32_t len, ant_value_t *out
) {
  ant_global_lexical_t *lex = sv_global_lexical(js, interned);
  if (lex) {
    *out = sv_global_lexical_get(js, lex);
    return true;
  }

  ant_value_t holder = sv_sandbox_has(js, interned, len) ? js->global_sandbox : js->global;
  if (holder == js->global && !lkp_proto(js, holder, interned, len).obj) return false;
  
  *out = js_getprop_fallback(js, holder, interned);
  return true;
}

#endif
