#include <compat.h> // IWYU pragma: keep
#include <float.h>
#include <stdlib.h>
#include <string.h>

#include "utf8.h"
#include "ptr.h"
#include "cfunc.h"
#include "output.h"
#include "utils.h"
#include "builder.h"
#include "list.h"
#include "props.h"
#include "gc/bigints.h"
#include "gc/object_arenas.h"
#include "esm/exports.h"
#include "net/listen_policy.h"

#include "silver/compiler.h"
#include "silver/call.h"
#include "silver/jit.h"
#include "silver/ops/eval_env.h"

#include "modules/host.h"
#include "modules/function.h"
#include "modules/symbol.h"
#include "modules/iterator.h"

static_assert(sizeof(double) == 8, "NaN-boxing requires 64-bit IEEE 754 doubles");
static_assert(sizeof(uint64_t) == 8, "NaN-boxing requires 64-bit integers");
static_assert(sizeof(double) == sizeof(uint64_t), "double and uint64_t must have same size");

#if defined(__STDC_IEC_559__) || defined(__GCC_IEC_559)
#elif defined(__FAST_MATH__)
  #error "NaN-boxing is incompatible with -ffast-math"
#elif DBL_MANT_DIG != 53 || DBL_MAX_EXP != 1024
  #error "NaN-boxing requires IEEE 754 binary64 doubles"
#endif

ant_value_t js_codegen_refused(ant_t *js) {
  return js_mkerr_typed(js, JS_ERR_EVAL, "Code generation from strings disallowed for this context");
}

static ant_value_t builtin_eval(ant_params_t) {
  if (nargs == 0) return Ant_Value_Undefined;
  ant_value_t code = args[0];
  
  if (vtype(code) != kTypeString) return code;
  if (__builtin_expect(js->codegen_blocked & ANT_CODEGEN_NO_STRINGS, 0)) return js_codegen_refused(js);
  
  ant_offset_t code_len = 0;
  ant_offset_t code_off = vstr(js, code, &code_len);
  const char *code_str = (const char *)(uintptr_t)(code_off);
  
  return js_eval_bytecode_eval(js, code_str, (size_t)code_len, false);
}

ant_value_t js_builtin_eval(ant_t *js) {
  if (vtype(js->sym.eval_fn) == kTypeBuiltin) return js->sym.eval_fn;
  ant_value_t eval_fn = js_cfunc_expose_named(js, Ant_Function_CreateWithArity(builtin_eval, 1), "eval", 4);
  if (vtype(eval_fn) == kTypeBuiltin) js->sym.eval_fn = eval_fn;
  return eval_fn;
}

static inline void isolate_arenas_destroy(ant_t *js) {
  uint32_t *scales = js->obj_arena.object_scales;
  #define ISOLATE_ARENA(field, elem_size, epoch_offset, divisor, mapped) fixed_arena_destroy(&js->field);
  #include "gc/isolate_arenas.h"
  free(scales);
}

static inline size_t isolate_object_arena_size(const ant_isolate_options_t *options) {
  size_t size = options && options->object_arena_bytes ? options->object_arena_bytes : ANT_ARENA_MAX;
  if (size < ANT_ARENA_MIN) size = ANT_ARENA_MIN;
  if (size > ANT_ARENA_MAX) size = ANT_ARENA_MAX;
  return (size + ARENA_GROW_INCREMENT - 1) / ARENA_GROW_INCREMENT * ARENA_GROW_INCREMENT;
}

static inline bool isolate_arenas_init(ant_t *js, const ant_isolate_options_t *options) {
  size_t objects = isolate_object_arena_size(options);

  #define ISOLATE_ARENA(field, elem_size, epoch_offset, divisor, mapped)                       \
    if (!fixed_arena_init(&js->field, elem_size, epoch_offset, objects / (divisor), mapped)) { \
      isolate_arenas_destroy(js);                                                              \
      return false;                                                                            \
    }
  #include "gc/isolate_arenas.h"

  uint32_t *scales = calloc(js->obj_arena.table_slots, sizeof(*scales));
  if (!scales) {
    isolate_arenas_destroy(js);
    return false;
  }
  for (unsigned i = 0; i < ANT_OBJECT_ARENA_COUNT; i++) {
    ant_fixed_arena_t *a = ant_object_arena_at(js, i);
    a->object_scales = scales;
    for (uint32_t c = 0; c < a->chunk_count; c++) {
      ant_object_chunk_t *chunk = (ant_object_chunk_t *)a->chunks[c].base;
      scales[((uintptr_t)chunk - a->table_base) >> ANT_ARENA_CHUNK_SHIFT] = chunk->reciprocal;
    }
  }
  return true;
}

static ant_t *isolate_init(void *buf, size_t len, const ant_isolate_options_t *options) {
  #if UINTPTR_MAX > 9007199254740991ULL
  Ant_Assert(
    (uintptr_t)buf <= ((1ULL << 53) - 1),
    "pointer exceeds 53-bit double-precision integer limit"
  );
  #endif
  
  ant_t *js = NULL;
  
  if (len < sizeof(*js)) return js;
  memset(buf, 0, len);
  
  js = (ant_t *)buf;
  js->stringify_root.max_depth = ANT_INSPECT_MAX_DEPTH;
  Ant_List_Insert(&js->stringify, &js->stringify_root);
  
  js->exception = Ant_Value_Undefined;
  js->exception_oom = Ant_Value_Undefined;
  js_init_intern_cache(js);
  
  js->pool.rope.block_size = ANT_POOL_ROPE_BLOCK_SIZE;
  js->rope_gc.young.block_size = ANT_POOL_ROPE_BLOCK_SIZE;
  js->rope_gc.old.block_size = ANT_POOL_ROPE_BLOCK_SIZE;
  js->gc_use_nursery_major_floor = true;
  
  js->ic.epoch = 1;
  js->absence_epoch = 1;
  js->ic.obj_epoch = 1;
  gc_state_init(js);
  
  js->defaults.stream_high_water_mark = 65536.0;
  js->defaults.stream_object_high_water_mark = 16.0;
  js->defaults.net_auto_select_family_timeout = 250.0;
  js->defaults.net_auto_select_family = true;
  
  if (!isolate_arenas_init(js, options)) return NULL;

  if (options) {
    js->loop = options->loop;
    js->cstk.base = options->stack_base;
    js->cstk.limit = options->stack_limit;
    js_cstk_refresh_floor(js);
  }

  if (!Ant_Host_Init(js)) return NULL;

  js->young_closure_trigger = GC_CLOSURE_NURSERY_THRESHOLD;
  js->c_root_cap = 64;
  js->c_roots = calloc(js->c_root_cap, sizeof(*js->c_roots));
  
  if (!js->c_roots) {
    isolate_arenas_destroy(js);
    return NULL;
  }

  ant_realm_t *main_realm = calloc(1, sizeof(ant_realm_t));
  if (!main_realm) {
    free(js->c_roots);
    isolate_arenas_destroy(js);
    return NULL;
  }
  
  main_realm->is_main = true;
  Ant_List_Insert(&js->realms, main_realm);
  js->realm = js->main_realm = main_realm;

  js->modules.cjs.cache = Ant_Value_Undefined;
  js->modules.cjs.parent = Ant_Value_Undefined;
  js->modules.cjs.main = Ant_Value_Undefined;
  js->modules.cjs.constructor = Ant_Value_Undefined;
  js->modules.cjs.generation = 0;
  js->modules.hooks = Ant_Value_Undefined;
  js->modules.import_meta = Ant_Value_Undefined;
  js->modules.state = NULL;
  js->modules.main_path = NULL;
  js->length_str = Ant_String_FromLiteral(js, "length");
  
  realm_init_core(js);
  
  js->owns_mem = false;
  js->max_size = 0;
  
  return js;
}

ant_t *Ant_Create(const ant_isolate_options_t *options) {
  ant_t *js = (ant_t *)calloc(1, sizeof(*js));
  if (js == NULL) return NULL;
  
  if (isolate_init(js, sizeof(*js), options) == NULL) {
    free(js);
    return NULL;
  }
  
  js->owns_mem = true;
  js->vm = sv_vm_create(js);

  if (!js->vm) {
    Ant_Destroy(js);
    return NULL;
  }

  ant_value_t oom = Ant_Error_Create(
    js, JS_ERR_INTERNAL | JS_ERR_NO_STACK,
    "out of memory creating exception"
  );

  if (is_err(oom)) {
    Ant_Destroy(js);
    return NULL;
  }

  js->exception_oom = Ant_Exception_CreateRecord(js, oom, Ant_Value_Undefined);
  if (!is_err(js->exception_oom) || vdata(js->exception_oom) < 2) {
    Ant_Destroy(js);
    return NULL;
  }

  return js;
}

void ant_thread_cleanup(void) {
  ant_output_thread_cleanup();
  utf8_thread_cleanup();
  ts_strip_thread_cleanup();
}

void Ant_Destroy(ant_t *js) {
  if (js == NULL) return;
  js->destroying = true;
  
  Ant_Host_Stop(js);
  json_layout_cache_clear(js);
  Ant_Net_ListenPolicy_Clear(js);
  
  if (js->index_layout_shape) ant_shape_release(js->index_layout_shape);
  js->index_layout_shape = NULL;
  
  gc_weak_cleanup(js);

  if (js->vm) {
    sv_vm_destroy(js->vm);
    js->vm = NULL;
  }
  
  js_esm_cleanup_module_cache(js);
  ant_host_modules_destroy(js);
  sv_jit_destroy(js);
  
  sv_ic_shape_refs_cleanup(js);
  sv_keyed_put_destroy(js);
  sv_code_units_destroy(js);
  sv_ic_polys_cleanup(js);
  
  free(js->ic.gf_mega);
  free(js->ic.gf_mega_keyed);
  free(js->gc.mark_stack);
  free(js->gc.deferred_closures);
  free(js->gc.func_stack);
  free(js->gc.fb_funcs);
  
  js->ic.gf_mega = NULL;
  js->ic.gf_mega_keyed = NULL;
  
  code_arenas_destroy(js);
  js_descriptor_registry_cleanup(js);
  cleanup_iterator_module(js);

  sym_registry_entry_t *entry, *tmp;
  HASH_ITER(hh, js->sym.registry, entry, tmp) {
    HASH_DEL(js->sym.registry, entry);
    free(entry);
  }

  Ant_ObjectHeap_Destroy(js);
  cleanup_regex_module(js);
  Ant_Host_Free(js);
  gc_array_storage_cache_destroy(js);
  Ant_ArraySites_Destroy(js);
  
  coroutine_pool_destroy(js);
  gc_closures_destroy(js);
  isolate_arenas_destroy(js);
  
  free(js->c_roots);
  js->c_roots = NULL;
  js->c_root_count = js->c_root_cap = 0;

  ant_realm_destroy_all(js);
  js_for_in_cache_clear(js);
  if (!js->process_exiting) ant_shapes_destroy(js);
  free(js->global_lexicals);
  
  js->global_lexicals = NULL;
  js->global_lexical_count = js->global_lexical_cap = 0;
  free(js->global_lexical_index);
  
  js->global_lexical_index = NULL;
  js->global_lexical_index_cap = 0;

  free(js->permanent_roots);
  js->permanent_roots = NULL;
  js->permanent_root_len = 0;
  js->permanent_root_cap = 0;
  js->permanent_root_traced = 0;

  free(js->remembered_upvalues);
  js->remembered_upvalues = NULL;
  js->remembered_upvalue_len = js->remembered_upvalue_cap = 0;

  free(js->remembered_closures);
  js->remembered_closures = NULL;
  free(js->remembered_coroutines);
  js->remembered_coroutines = NULL;
  js->remembered_coroutine_len = js->remembered_coroutine_cap = 0;
  js->remembered_closure_len = js->remembered_closure_cap = 0;

  free(js->rope_gc.remembered_builders);
  js->rope_gc.remembered_builders = NULL;
  js->rope_gc.remembered_builder_len = js->rope_gc.remembered_builder_cap = 0;

  free(js->rope_gc.marks);
  js->rope_gc.marks = NULL;
  js->rope_gc.last_mark = NULL;
  js->rope_gc.mark_count = js->rope_gc.mark_cap = 0;

  free(js->young_closures);
  js->young_closures = NULL;
  js->young_closure_len = js->young_closure_cap = 0;

  free(js->young_upvalues);
  js->young_upvalues = NULL;
  js->young_upvalue_len = js->young_upvalue_cap = 0;

  free(js->remember_set);
  js->remember_set = NULL;
  js->remember_set_len = js->remember_set_cap = 0;

  free(js->pending_rejections.items);
  js->pending_rejections.items = NULL;
  js->pending_rejections.len = js->pending_rejections.cap = 0;
  js->pending_rejections.traced = 0;

  ant_ptr_pair_free(&js->cfunc_promoted);
  ant_ptr_pair_free(&js->cfunc_named);

  js_pool_destroy(&js->pool.rope);
  js_pool_destroy(&js->rope_gc.young);
  js_pool_destroy(&js->rope_gc.old);
  js_pool_destroy(&js->pool.symbol);
  js_pool_destroy(&js->pool.permanent);
  
  js_class_pool_destroy(&js->pool.bigint);
  js_string_pool_destroy(&js->pool.string);
  gc_strings_epoch_bump();
  gc_strings_destroy(js);
  gc_bigints_destroy(js);
  intern_table_free(js);

  if (js->owns_mem) free(js);
}

bool js_chkargs(ant_args_t, const char *spec) {
  int i = 0, ok = 1;
  for (; ok && i < nargs && spec[i]; i++) {
    uint8_t t = vtype(args[i]), c = (uint8_t) spec[i];
    ok = (c == 'b' && t == kTypeBool) || (c == 'd' && t == kTypeNumber) ||
         (c == 's' && t == kTypeString) || (c == 'j');
  }
  if (spec[i] != '\0' || i != nargs) ok = 0;
  return ok;
}

sv_func_t *js_compile_parsed_bytecode(
  ant_t *js, sv_ast_t *program, const char *buf,
  size_t len, int mode_value, uint16_t eval_shadows, ant_value_t eval_env
) {
  sv_compile_mode_t mode = (sv_compile_mode_t)mode_value;

  if (mode != SV_COMPILE_MODULE && mode != SV_COMPILE_REPL && (program->flags & FN_MODULE_SYNTAX)) {
    js_mkerr_typed(js, JS_ERR_SYNTAX, "Cannot use import/export syntax outside a module");
    return NULL;
  }

  if (mode == SV_COMPILE_MODULE) {
    ant_value_t ns = js_module_eval_active_ns(js);
    if (is_object_type(ns)) esm_predeclare_exports(js, program, ns);
  }

  sv_func_t *func = sv_compile(js, program, mode, buf, (ant_offset_t)len, eval_shadows, eval_env);
  if (!func) {
    if (!Ant_Exception_Pending(js)) js_mkerr_typed(js, JS_ERR_INTERNAL | JS_ERR_NO_STACK, "Unexpected compile error");
    return NULL;
  }

  return func;
}

static ant_value_t execute_top_level(
  ant_t *js, sv_func_t *func,
  ant_value_t this_val, coroutine_t **async_coro_out
) {
  if (async_coro_out) *async_coro_out = NULL;
  if (sv_debug_unlikely(SV_DEBUG_DUMP_BC)) sv_disasm(js, func, js->filename);
  if (func->is_tla) return sv_start_tla(js, func, this_val, async_coro_out);
  return sv_execute_entry(js->vm, func, this_val, NULL, 0);
}

ant_value_t js_execute_compiled_bytecode(ant_t *js, sv_func_t *func, coroutine_t **async_coro_out) {
  return execute_top_level(js, func, js->global_this, async_coro_out);
}

ant_value_t js_execute_compiled_module(ant_t *js, sv_func_t *func) {
  return execute_top_level(js, func, Ant_Value_Undefined, NULL);
}

static ant_value_t js_execute_compiled_repl_bytecode(
  ant_t *js, sv_func_t *func, coroutine_t **async_coro_out
) {
  if (async_coro_out) *async_coro_out = NULL;
  GC_ROOT_SAVE(mark, js);

  ant_value_t compiled = mkref(kTypeFunctionInfo, func);
  GC_ROOT_PIN(js, compiled);

  ant_value_t result = sv_global_declare(js, func);
  if (!is_err(result))
    result = js_execute_compiled_bytecode(js, func, async_coro_out);

  GC_ROOT_RESTORE(js, mark);
  return result;
}

static inline __attribute__((always_inline)) ant_value_t js_execute_compiled_eval_bytecode(
  ant_t *js, sv_func_t *func, js_eval_scope_t scope, sv_frame_t *caller
) {
  if (sv_debug_unlikely(SV_DEBUG_DUMP_BC)) sv_disasm(js, func, js->filename);
  GC_ROOT_SAVE(mark, js);

  ant_value_t compiled = mkref(kTypeFunctionInfo, func);
  GC_ROOT_PIN(js, compiled);

  ant_value_t result = caller && func->unit->eval_arguments
    ? sv_eval_bind_arguments(js->vm, js, caller, scope.env, func->unit->eval_arguments)
    : Ant_Value_Undefined;

  if (!is_err(result)) result = sv_eval_declare_vars(js, func, scope.env, true);
  if (!is_err(result)) result = sv_execute_eval_entry(js->vm, func, scope.this_val, scope.env, scope.new_target);

  GC_ROOT_RESTORE(js, mark);
  return result;
}

static __attribute__((noinline)) js_eval_result_t js_eval_source_miss(
  ant_t *js, const char *buf, size_t len,
  sv_compile_mode_t mode, bool strict, const js_eval_scope_t *scope, sv_frame_t *caller,
  uint16_t shadows, const sv_eval_cache_key_t *cache_key, bool bound
) {
  code_arena_mark_t parse_mark = parse_arena_mark(js);
  sv_parse_goal_t goal =
    mode == SV_COMPILE_MODULE ? SV_PARSE_MODULE :
    mode == SV_COMPILE_REPL ? SV_PARSE_REPL : SV_PARSE_SCRIPT;
  
  sv_ast_t *program = sv_parse(js, buf, (ant_offset_t)len, goal, strict);

  if (!program) {
    parse_arena_rewind(js, parse_mark);
    ant_value_t value = Ant_Exception_Pending(js)
      ? Ant_Exception_Current(js)
      : js_mkerr_typed(js, JS_ERR_INTERNAL | JS_ERR_NO_STACK, "Unexpected parse error");
    
    return (js_eval_result_t){ .value = value, .async_coro = NULL, .kind = JS_EVAL_COMPLETE };
  }

  sv_func_t *func = js_compile_parsed_bytecode(js, program, buf, len, mode, shadows, scope->env);
  parse_arena_rewind(js, parse_mark);

  if (!func) {
    ant_value_t value = Ant_Exception_Pending(js)
      ? Ant_Exception_Current(js)
      : js_mkerr_typed(js, JS_ERR_INTERNAL | JS_ERR_NO_STACK, "Unexpected compile error");
    
    return (js_eval_result_t){ .value = value, .async_coro = NULL, .kind = JS_EVAL_COMPLETE, };
  }

  coroutine_t *async_coro = NULL;
  ant_value_t value;
  
  if (cache_key) sv_eval_cache_store(js, cache_key, func, bound);
  switch (mode) {
    case SV_COMPILE_EVAL:
    case SV_COMPILE_EVAL_FUNCTION:
      value = js_execute_compiled_eval_bytecode(js, func, *scope, caller);
      break;
    case SV_COMPILE_REPL:
      value = js_execute_compiled_repl_bytecode(js, func, &async_coro);
      break;
    case SV_COMPILE_MODULE:
      value = js_execute_compiled_module(js, func);
      break;
    case SV_COMPILE_SCRIPT:
    default:
      value = js_execute_compiled_bytecode(js, func, NULL);
      break;
  }

  bool async_entry = async_coro || (mode == SV_COMPILE_REPL && func->is_tla && vtype(value) == kTypePromise);
  sv_code_unit_unpin(func->unit);
  
  return (js_eval_result_t){
    .value = value, .async_coro = async_coro,
    .kind = async_entry ? JS_EVAL_ASYNC_ENTRY : JS_EVAL_COMPLETE,
  };
}

static inline uint16_t js_eval_key_bits(uint16_t shadows, bool strict, sv_compile_mode_t mode) {
  return (uint16_t)(shadows | (strict ? 4 : 0) | (mode == SV_COMPILE_EVAL_FUNCTION ? 8 : 0));
}

static inline __attribute__((always_inline)) js_eval_result_t js_eval_source_from(
  ant_t *js, const char *buf, size_t len,
  sv_compile_mode_t mode, bool strict, js_eval_scope_t scope, sv_frame_t *caller
) {
  if (len == (size_t)~0U) len = strlen(buf);
  
  bool is_eval = sv_compile_mode_is_eval(mode);
  uint16_t shadows = is_eval ? sv_eval_shadow_bits(js, &scope, buf, len) : 0;
  
  sv_eval_cache_key_t cache_key;
  bool cacheable = is_eval && sv_eval_cache_key(js, &cache_key, buf, len, js_eval_key_bits(shadows, strict, mode), scope.layout);
  bool bound = (shadows & SV_EVAL_SCOPE_ENV_BOUND) != 0;
  if (bound && cacheable) cacheable = sv_eval_cache_key_bind(js, &cache_key, scope.env);
  
  sv_func_t *cached = !cacheable ? NULL : bound ? sv_eval_cache_find_bound(js, &cache_key) : sv_eval_cache_find(js, &cache_key);
  if (cached) {
    sv_code_unit_pin(cached->unit);
    ant_value_t value = js_execute_compiled_eval_bytecode(js, cached, scope, caller);
    sv_code_unit_unpin(cached->unit);
    return (js_eval_result_t){ .value = value, .async_coro = NULL, .kind = JS_EVAL_COMPLETE };
  }
  
  return js_eval_source_miss(js, buf, len, mode, strict, &scope, caller, shadows, cacheable ? &cache_key : NULL, bound);
}

js_eval_result_t js_eval_source(
  ant_t *js, const char *buf, size_t len,
  sv_compile_mode_t mode, bool strict, js_eval_scope_t scope
) {
  return js_eval_source_from(js, buf, len, mode, strict, scope, NULL);
}

static inline bool js_eval_snapshots_arguments(const sv_func_t *unit_func, const sv_frame_t *frame, const sv_eval_scope_t *layout) {
  return
    (unit_func->unit->eval_arguments & SV_EVAL_WRITES_NAMES) && layout->binds_params &&
    frame->func->is_strict && vtype(frame->arguments_obj) == kTypeUndefined;
}

static const uint16_t js_eval_env_bits = SV_EVAL_SCOPE_ENV_BOUND | SV_EVAL_SCOPE_PRIVATE | SV_EVAL_SCOPE_THIS_BINDING;

static __attribute__((noinline)) ant_value_t js_eval_in_frame_with_env(
  sv_vm_t *vm, ant_t *js, sv_frame_t *frame, const char *source, size_t len, js_eval_scope_t *scope, sv_compile_mode_t mode, bool strict
) {
  scope->env = sv_eval_capture_scope_env(vm, js, frame, scope->layout);
  if (is_err(scope->env)) return scope->env;
  return js_eval_source_from(js, source, len, mode, strict, *scope, frame).value;
}

ant_value_t js_eval_in_frame(
  sv_vm_t *vm, ant_t *js, sv_frame_t *frame, const char *source, size_t len,
  const sv_eval_scope_t *layout, ant_value_t new_target
) {
  sv_compile_mode_t mode = frame->func->allows_new_target ? SV_COMPILE_EVAL_FUNCTION : SV_COMPILE_EVAL;
  bool strict = sv_frame_is_strict(frame) || sv_is_strict_context(js);
  ant_value_t result;

  GC_ROOT_SAVE(root_mark, js);
  js_eval_scope_t scope = {
    .this_val = frame->this, .env = Ant_Value_Undefined,
    .new_target = new_target, .layout = layout,
  };
  GC_ROOT_PIN(js, scope.env);

  if (layout->eval_bits & js_eval_env_bits) {
    result = js_eval_in_frame_with_env(vm, js, frame, source, len, &scope, mode, strict);
    GC_ROOT_RESTORE(js, root_mark);
    return result;
  }

  uint16_t shadows = sv_eval_frame_shadow_bits(js, frame, layout, source, len);
  sv_eval_cache_key_t cache_key;
  bool cacheable = sv_eval_cache_key(js, &cache_key, source, len, js_eval_key_bits(shadows, strict, mode), layout);
  sv_func_t *cached = cacheable ? sv_eval_cache_find(js, &cache_key) : NULL;
  bool leaf = cached && cached->unit->eval_leaf && !layout->parent && !js_eval_snapshots_arguments(cached, frame, layout);

  scope.env = leaf
    ? sv_eval_leaf_env_acquire(vm, js, frame, layout)
    : sv_eval_capture_scope_env(vm, js, frame, layout);

  if (is_err(scope.env)) result = scope.env;
  else if (!cached) result = js_eval_source_miss(
    js, source, len, mode, strict, &scope, frame, shadows, cacheable ? &cache_key : NULL, false).value;
  else {
    sv_code_unit_pin(cached->unit);
    result = js_execute_compiled_eval_bytecode(js, cached, scope, frame);
    sv_code_unit_unpin(cached->unit);
    if (leaf) sv_eval_leaf_env_release(scope.env);
  }

  GC_ROOT_RESTORE(js, root_mark);
  return result;
}

static const js_eval_scope_t js_eval_no_scope = {
  .this_val = Ant_Value_Undefined,
  .env = Ant_Value_Undefined,
  .new_target = Ant_Value_Undefined,
};

ant_value_t js_eval_bytecode(ant_t *js, const char *buf, size_t len) {
  return js_eval_source(js, buf, len, SV_COMPILE_SCRIPT, false, js_eval_no_scope).value;
}

ant_value_t js_eval_bytecode_module(ant_t *js, const char *buf, size_t len) {
  return js_eval_source(js, buf, len, SV_COMPILE_MODULE, false, js_eval_no_scope).value;
}

ant_value_t js_eval_bytecode_eval(ant_t *js, const char *buf, size_t len, bool strict) {
  js_eval_scope_t scope = { .this_val = js->global, .env = js->global, .new_target = Ant_Value_Undefined };
  return js_eval_source(js, buf, len, SV_COMPILE_EVAL, strict, scope).value;
}

ant_value_t js_vm_script_compile(ant_t *js, const char *buf, size_t len) {
  code_arena_mark_t parse_mark = parse_arena_mark(js);
  sv_ast_t *program = sv_parse(js, buf, (ant_offset_t)len, SV_PARSE_SCRIPT, false);
  
  if (program && (program->flags & FN_MODULE_SYNTAX)) {
    js_mkerr_typed(js, JS_ERR_SYNTAX, "Cannot use import/export syntax outside a module");
    program = NULL;
  }
  
  sv_func_t *func = program
    ? js_compile_parsed_bytecode(js, program, buf, len, SV_COMPILE_REPL, 0, Ant_Value_Undefined)
    : NULL;
  
  parse_arena_rewind(js, parse_mark);

  if (!func) return Ant_Exception_Pending(js)
    ? Ant_Exception_Current(js)
    : js_mkerr_typed(js, JS_ERR_SYNTAX | JS_ERR_NO_STACK, "Unexpected parse error");

  func->name = func->display_name = "<script>";

  ant_value_t compiled = mkref(kTypeFunctionInfo, func);
  sv_code_unit_unpin(func->unit);
  
  return compiled;
}

ant_value_t js_vm_script_run(ant_t *js, ant_value_t compiled) {
  return js_execute_compiled_repl_bytecode(js, (sv_func_t *)vptr(compiled), NULL);
}

enum {
  EVAL_OP_BLOCKED = 0,
  EVAL_OP_PLAIN,
  EVAL_OP_FORWARD_JUMP,
  EVAL_OP_FORWARD_JUMP8,
};

static const uint8_t eval_op_kind[OP__COUNT] = {
#define SIDE_EFFECT_FREE_OP(name, kind) [OP_##name] = EVAL_OP_##kind,
#include "silver/side_effect_free_ops.h"
};

static bool Eval_BytecodeIsSideEffectFree(const sv_func_t *func) {
  for (int off = 0; off < func->code_len;) {
    const uint8_t *ip = func->code + off;
    int size = sv_op_size[*ip];
    if (size == 0 || off + size > func->code_len) return false;

    switch (eval_op_kind[*ip]) {
      case EVAL_OP_PLAIN: break;
      case EVAL_OP_FORWARD_JUMP: if (sv_get_i32(ip + 1) < 0) return false; break;
      case EVAL_OP_FORWARD_JUMP8: if (sv_get_i8(ip + 1) < 0) return false; break;
      default: return false;
    }
    
    off += size;
  }
  
  return true;
}

bool Ant_Eval_WithoutSideEffects(ant_t *js, const char *expr, size_t len, ant_value_t *out) {
  GC_ROOT_SAVE(mark, js);
  ant_value_t saved_exception = Ant_Exception_Peek(js);

  GC_ROOT_PIN(js, saved_exception);
  Ant_Exception_Clear(js);
  js->quiet_errors = true;

  code_arena_mark_t parse_mark = parse_arena_mark(js);
  sv_ast_t *program = sv_parse_expression(js, expr, (ant_offset_t)len);
  
  sv_func_t *func = program
    ? js_compile_parsed_bytecode(js, program, expr, len, SV_COMPILE_REPL, 0, Ant_Value_Undefined)
    : NULL;

  parse_arena_rewind(js, parse_mark);
  bool ok = false;

  if (func) {
    if (!func->is_tla && Eval_BytecodeIsSideEffectFree(func)) {
      ant_value_t compiled = mkref(kTypeFunctionInfo, func);
      GC_ROOT_PIN(js, compiled);

      void *floor = js->cstk.floor;
      js->cstk.floor = (void *)UINTPTR_MAX;
      ant_value_t result = sv_execute_entry(js->vm, func, js->global_this, NULL, 0);
      js->cstk.floor = floor;

      ok = !is_err(result) && !Ant_Exception_Pending(js);
      if (ok) *out = result;
    }
    sv_code_unit_unpin(func->unit);
  }

  js->quiet_errors = false;
  Ant_Exception_Set(js, saved_exception);
  GC_ROOT_RESTORE(js, mark);

  return ok;
}

ant_value_t js_function_from_source(ant_t *js, ant_value_t *params_and_body, int nargs) {
  return build_dynamic_function(js, params_and_body, nargs, Ant_Value_Undefined, false, false);
}

js_eval_result_t js_eval_bytecode_repl(ant_t *js, const char *buf, size_t len) {
  return js_eval_source(js, buf, len, SV_COMPILE_REPL, false, js_eval_no_scope);
}

ant_value_t sv_call_native(ant_t *js, ant_value_t func, ant_value_t this_val, ant_call_params_t) {
  if (vtype(func) == kTypeBuiltin) return sv_invoke_builtin(js, func, this_val, func, args, nargs, new_target);
  
  if (vtype(func) == kTypeFunction) {
    ant_object_t *func_obj = js_obj_ptr(js_func_obj(func));
    ant_value_t cfunc_slot = obj_extra_get(func_obj, SLOT_CFUNC);
    
    if (vtype(cfunc_slot) == kTypeBuiltin)
      return sv_invoke_builtin(js, cfunc_slot, this_val, func, args, nargs, new_target);
      
    ant_value_t builtin_slot = obj_extra_get(func_obj, SLOT_BUILTIN);
    if (vtype(builtin_slot) == kTypeNumber && (int)Ant_Value_AsNumberUnchecked(builtin_slot) == BUILTIN_OBJECT)
      return sv_invoke_native(js, builtin_Object, this_val, func, args, nargs, new_target);
  }

  return js_mkerr_typed(js, JS_ERR_TYPE, "%s is not a function", typestr(vtype(func)));
}
