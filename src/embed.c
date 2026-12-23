#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#pragma GCC visibility push(default)
#include "embed.h"
#pragma GCC visibility pop

#include "gc.h"
#include "ptr.h"
#include "cfunc.h"
#include "errors.h"
#include "reactor.h"
#include "runtime.h"
#include "internal.h"
#include "interrupt.h"
#include "bootstrap.h"

#include "base64.h"
#include "gc/roots.h"
#include "gc/modules.h"
#include "esm/loader.h"
#include "esm/library.h"
#include "silver/vm.h"
#include "modules/atomics.h"
#include "modules/crypto.h"
#include "modules/crypto/crypto_internal.h"
#include "modules/microtasks.h"
#include "modules/structured-clone.h"
#include "streams/compression.h"
#include "streams/readable.h"
#include "streams/transform.h"
#include "streams/writable.h"

static constexpr uint32_t EMBED_FUNCTION_TAG = Ant_NativeTag("EMBF");
static constexpr uint32_t EMBED_EXTERNAL_TAG = Ant_NativeTag("EMBX");
static constexpr uint32_t EMBED_HANDLE_FLOOR = 64;

#define EMBED_MIRROR(embed, engine) static_assert((int)embed == (int)engine, #embed " mirrors " #engine);
#include "embed/mirrors.h"

typedef struct {
  void *data;
  const void *tag;
  ant_embed_function_fn fn;
  ant_embed_finalize_fn finalize;
} embed_binding_t;

struct ant_embed_state {
  ant_value_t *handles;
  uint32_t handle_cap;
  uint32_t handle_free;
  ant_embed_resolve_fn resolve;
  ant_embed_load_fn load;
  void *loader_data;
  ant_embed_uncaught_fn uncaught;
  void *uncaught_data;
  void *data;
  uint32_t host_depth;
};

static ant_embed_state_t *State_Get(ant_t *js) {
  if (js->embed) return js->embed;
  js->embed = calloc(1, sizeof(*js->embed));
  if (!js->embed) gc_root_pin_failed();
  return js->embed;
}

static char *Name_Copy(const char *name, size_t len) {
  if (!name || memchr(name, '\0', len)) return NULL;
  char *copy = malloc(len + 1);
  if (!copy) return NULL;

  memcpy(copy, name, len);
  copy[len] = '\0';

  return copy;
}

static void Interrupt_Settle(ant_t *js) {
  if (!js->terminating || (js->embed && js->embed->host_depth)) return;
  js->terminating = false;
  js->gc.heap_limit_hit = false;
  atomic_store_explicit(&js->interrupt_pending, 0, memory_order_relaxed);
}

static bool Finish(ant_t *js, ant_value_t result, ant_value_t *out) {
  if (!is_err(result) && !Ant_Exception_Pending(js)) {
    Interrupt_Settle(js);
    if (out) *out = result;
    return true;
  }

  ant_value_t completion = is_err(result) ? result : Ant_Exception_Current(js);
  ant_value_t thrown = Ant_Exception_Value(js, completion);
  Ant_Exception_Clear(js);
  Interrupt_Settle(js);

  if (out) *out = thrown;
  return false;
}

static bool Receiver_Check(ant_t *js, ant_value_t object, const char *verb, ant_value_t *out) {
  if (!is_nullish(object)) return true;
  return Finish(js, js_mkerr(js, "Cannot %s properties of %s", verb, is_null(object) ? "null" : "undefined"), out);
}

static ant_value_t Plain(ant_t *js, ant_value_t value) {
  ant_value_t out = Ant_Value_Undefined;
  return Finish(js, value, &out) ? out : Ant_Value_Undefined;
}

static ant_value_t Rethrow(ant_t *js, ant_value_t value) {
  return js_throw(js, is_err(value) ? Ant_Value_Undefined : value);
}

static ant_value_t Key_FromName(ant_t *js, const char *key, size_t key_len) {
  return js_mkstr(js, key ? key : "", key_len);
}

static ant_value_t Key_FromIndex(ant_t *js, uint32_t index) {
  char digits[16];
  int length = snprintf(digits, sizeof(digits), "%u", index);
  return js_mkstr(js, digits, (size_t)length);
}

static void Binding_Finalize(ant_t *js, ant_object_t *obj, uint32_t tag) {
  ant_value_t value = js_obj_from_ptr(obj);
  embed_binding_t *binding = js_get_native(value, tag);
  if (!binding) return;

  js_clear_native(value, tag);
  if (binding->finalize) binding->finalize(binding->data);
  free(binding);
}

static void Function_Finalize(ant_t *js, ant_object_t *obj) {
  Binding_Finalize(js, obj, EMBED_FUNCTION_TAG);
}

static void External_Finalize(ant_t *js, ant_object_t *obj) {
  Binding_Finalize(js, obj, EMBED_EXTERNAL_TAG);
}

static void Binding_Discard(embed_binding_t *binding, void *data, ant_embed_finalize_fn finalize) {
  if (finalize) finalize(data);
  free(binding);
}

static ant_value_t Function_Trampoline(ant_params_t) {
  embed_binding_t *binding = js_get_native(call_func, EMBED_FUNCTION_TAG);
  if (!binding || !binding->fn) return Ant_Value_Undefined;

  ant_embed_call_t call = {
    .this_value = call_this,
    .new_target = call_new_target,
    .args = args,
    .nargs = nargs < 0 ? 0 : (size_t)nargs,
    .data = binding->data,
  };

  ant_embed_state_t *state = State_Get(js);
  ant_value_t result = Ant_Value_Undefined;

  state->host_depth++;
  bool returned = binding->fn(js, &call, &result);
  state->host_depth--;

  if (js->terminating || js_interrupt_pending(js)) return js_interrupt_raise(js);
  if (!returned) return Rethrow(js, result);
  if (Ant_Exception_Pending(js)) return Ant_Exception_Current(js);

  return is_err(result) ? Ant_Value_Undefined : result;
}

static ant_value_t Loader_Resolve(ant_t *js, const char *specifier, const char *referrer, void *data) {
  ant_embed_state_t *state = data;
  ant_value_t result = Ant_Value_Undefined;

  if (!state->resolve) return Ant_Value_Undefined;

  state->host_depth++;
  bool resolved = state->resolve(js, specifier, referrer, state->loader_data, &result);
  state->host_depth--;

  if (js->terminating || js_interrupt_pending(js)) return js_interrupt_raise(js);
  if (!resolved) return Rethrow(js, result);

  return is_err(result) ? Ant_Value_Undefined : result;
}

static ant_value_t Loader_Load(ant_t *js, const char *key, void *data) {
  ant_embed_state_t *state = data;
  ant_value_t result = Ant_Value_Undefined;

  if (!state->load) return js_mkerr(js, "Cannot load '%s'", key);

  state->host_depth++;
  bool loaded = state->load(js, key, state->loader_data, &result);
  state->host_depth--;

  if (js->terminating || js_interrupt_pending(js)) return js_interrupt_raise(js);
  if (!loaded) return Rethrow(js, result);

  return is_err(result) ? Ant_Value_Undefined : result;
}

bool embed_report_uncaught(ant_t *js, ant_value_t promise, ant_value_t reason) {
  ant_embed_state_t *state = js->embed;
  if (!state || !state->uncaught) return false;

  state->host_depth++;
  state->uncaught(js, promise, reason, state->uncaught_data);
  state->host_depth--;

  return true;
}

void gc_mark_embed(ant_t *js, gc_mark_fn mark) {
  ant_embed_state_t *state = js->embed;
  if (!state) return;

  for (uint32_t i = 1; i < state->handle_cap; i++)
    if (is_tagged(state->handles[i])) mark(js, state->handles[i]);
}

void free_embed_module(ant_t *js) {
  ant_embed_state_t *state = js->embed;
  if (!state) return;

  js->embed = NULL;
  free(state->handles);
  free(state);
}

const char *Ant_Embed_Version(void) {
  return ANT_VERSION;
}

static bool Stack_IsThreadStack(void) {
  uintptr_t top = (uintptr_t)os_thread_stack_top();
  uintptr_t here = ant_stack_address();
  return here <= top && top - here <= os_thread_stack_size();
}

static bool Bootstrap(ant_t *js, const ant_embed_options_t *options) {
#ifdef ANT_WASM_EMBED
  if (options->flags & ANT_EMBED_BARE) return false;
  ant_runtime_init(js, 0, NULL, NULL);
#else
  if (options->flags & ANT_EMBED_BARE) return ant_bootstrap_bare(js);

  static char *default_argv[] = { "ant", NULL };
  bool has_argv = options->argc > 0 && options->argv;
  ant_runtime_init(js, has_argv ? options->argc : 1, has_argv ? options->argv : default_argv, NULL);
#endif
  ant_bootstrap_modules(js);
  return true;
}

ant_t *Ant_Embed_Create(const ant_embed_options_t *options) {
  static const ant_embed_options_t defaults = {0};
  if (!options) options = &defaults;

  if (!options->stack_base && !Stack_IsThreadStack()) return NULL;

  ant_isolate_options_t isolate = {
    .stack_base = options->stack_base ? options->stack_base : os_thread_stack_top(),
    .stack_limit = options->stack_limit ? options->stack_limit : os_thread_stack_size() * 3 / 4,
  };

  ant_t *js = Ant_Create(&isolate);
  if (!js) return NULL;

  js->uncaught_nonfatal = true;
  if (options->flags & ANT_EMBED_INTERRUPTIBLE || options->heap_limit) js->interrupts_armed = true;

  if (!Bootstrap(js, options)) {
    Ant_Destroy(js);
    return NULL;
  }

  if (options->heap_limit) gc_set_heap_limit(js, options->heap_limit);
  return js;
}

void Ant_Embed_Destroy(ant_t *js) {
  Ant_Destroy(js);
}

void Ant_Embed_SetStackBase(ant_t *js, void *stack_base) {
  js_setstackbase(js, stack_base ? stack_base : os_thread_stack_top());
}

void Ant_Embed_SetData(ant_t *js, void *data) {
  State_Get(js)->data = data;
}

void *Ant_Embed_GetData(ant_t *js) {
  return js->embed ? js->embed->data : NULL;
}

void Ant_Embed_CollectGarbage(ant_t *js) {
  gc_run_complete(js);
}

ant_value_t Ant_Embed_Undefined(void) {
  return Ant_Value_Undefined;
}

ant_value_t Ant_Embed_Null(void) {
  return Ant_Value_Null;
}

ant_value_t Ant_Embed_FromBoolean(bool value) {
  return Ant_Value_FromBool(value);
}

ant_value_t Ant_Embed_FromNumber(double value) {
  return Ant_Value_FromNumber(value);
}

ant_value_t Ant_Embed_Global(ant_t *js) {
  return js_glob(js);
}

ant_value_t Ant_Embed_CreateString(ant_t *js, const char *utf8, size_t len) {
  return Plain(js, js_mkstr_utf8(js, utf8 ? utf8 : "", len));
}

ant_value_t Ant_Embed_CreateObject(ant_t *js) {
  return Plain(js, Ant_Object_Create(js));
}

ant_value_t Ant_Embed_CreateArray(ant_t *js) {
  return Plain(js, Ant_Array_Create(js));
}

ant_value_t Ant_Embed_CreatePromise(ant_t *js) {
  return Plain(js, js_mkpromise(js));
}

ant_value_t Ant_Embed_CreateError(ant_t *js, ant_embed_error_t kind, const char *message, size_t len) {
  char *text = malloc(len + 1);
  if (!text) return Ant_Value_Undefined;

  memcpy(text, message ? message : "", len);
  text[len] = '\0';

  ant_value_t error = Ant_Error_Create(js, (js_err_type_t)kind, text);
  free(text);

  return Plain(js, error);
}

ant_value_t Ant_Embed_CreateExternal(ant_t *js, const void *tag, void *data, ant_embed_finalize_fn finalize) {
  embed_binding_t *binding = calloc(1, sizeof(*binding));
  ant_value_t object = binding ? Ant_Object_Create(js) : Ant_Value_Undefined;

  if (!is_object_type(object)) {
    Binding_Discard(binding, data, finalize);
    return Plain(js, object);
  }

  *binding = (embed_binding_t){ .data = data, .tag = tag, .finalize = finalize };

  js_set_native(object, binding, EMBED_EXTERNAL_TAG);
  js_set_finalizer(object, External_Finalize);

  return object;
}

ant_value_t Ant_Embed_CreateFunction(
  ant_t *js, const char *name, size_t name_len, uint32_t arity,
  ant_embed_function_fn fn, void *data, ant_embed_finalize_fn finalize
) {
  embed_binding_t *binding = calloc(1, sizeof(*binding));
  ant_value_t function = binding
    ? js_heavy_mkfun_native(js, Function_Trampoline, binding, EMBED_FUNCTION_TAG)
    : Ant_Value_Undefined;

  if (vtype(function) != kTypeFunction) {
    Binding_Discard(binding, data, finalize);
    return Plain(js, function);
  }

  *binding = (embed_binding_t){ .data = data, .fn = fn, .finalize = finalize };

  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, function);

  js_set_finalizer(function, Function_Finalize);
  setup_func_prototype(js, function);
  js_define_function_length(js, function, (int)arity);
  if (name && name_len) js_set_function_name(js, function, name, name_len);

  Ant_Exception_Clear(js);

  return function;
}

ant_embed_type_t Ant_Embed_TypeOf(ant_value_t value) {
  switch (vtype(value)) {
    case kTypeUndefined: return ANT_EMBED_TYPE_UNDEFINED;
    case kTypeNull:      return ANT_EMBED_TYPE_NULL;
    case kTypeBool:      return ANT_EMBED_TYPE_BOOLEAN;
    case kTypeNumber:    return ANT_EMBED_TYPE_NUMBER;
    case kTypeBigInt:    return ANT_EMBED_TYPE_BIGINT;
    case kTypeString:    return ANT_EMBED_TYPE_STRING;
    case kTypeSymbol:    return ANT_EMBED_TYPE_SYMBOL;
    case kTypeFunction:
    case kTypeBuiltin:   return ANT_EMBED_TYPE_FUNCTION;
    case kTypeError:     return ANT_EMBED_TYPE_UNDEFINED;
    default:             return is_callable(value) ? ANT_EMBED_TYPE_FUNCTION : ANT_EMBED_TYPE_OBJECT;
  }
}

bool Ant_Embed_IsArray(ant_value_t value) {
  return vtype(value) == kTypeArray;
}

bool Ant_Embed_IsPromise(ant_value_t value) {
  return vtype(value) == kTypePromise;
}

bool Ant_Embed_IsError(ant_value_t value) {
  return vtype(value) == kTypeObject && js_get_slot(value, SLOT_ERROR_BRAND) == Ant_Value_True;
}

bool Ant_Embed_IsProxy(ant_value_t value) {
  return is_proxy(value);
}

bool Ant_Embed_StrictEquals(ant_t *js, ant_value_t left, ant_value_t right) {
  return strict_eq_values(js, left, right);
}

bool Ant_Embed_ToBoolean(ant_t *js, ant_value_t value) {
  return js_truthy(js, value);
}

double Ant_Embed_AsNumber(ant_value_t value) {
  return vtype(value) == kTypeNumber ? Ant_Value_AsNumberUnchecked(value) : ANT_NAN;
}

void *Ant_Embed_ExternalData(ant_value_t value, const void *tag) {
  if (!is_object_type(value)) return NULL;
  embed_binding_t *binding = js_get_native(value, EMBED_EXTERNAL_TAG);
  return binding && binding->tag == tag ? binding->data : NULL;
}

const char *Ant_Embed_StringData(ant_t *js, ant_value_t value, size_t *len) {
  if (len) *len = 0;
  return js_getstr(js, value, len);
}

bool Ant_Embed_ToNumber(ant_t *js, ant_value_t value, double *number, ant_value_t *out) {
  double converted = js_to_number(js, value);
  if (number) *number = converted;
  return Finish(js, Ant_Value_Undefined, out);
}

bool Ant_Embed_ToString(ant_t *js, ant_value_t value, ant_value_t *out) {
  return Finish(js, js_tostring_val(js, value), out);
}

bool Ant_Embed_Inspect(ant_t *js, ant_value_t value, ant_value_t *out) {
  const char *text = js_str(js, value);
  if (Ant_Exception_Pending(js)) return Finish(js, Ant_Value_Undefined, out);
  return Finish(js, js_mkstr(js, text ? text : "", text ? strlen(text) : 0), out);
}

bool Ant_Embed_Get(ant_t *js, ant_value_t object, const char *key, size_t key_len, ant_value_t *out) {
  if (!Receiver_Check(js, object, "read", out)) return false;
  return Finish(js, js_getprop_fallback_len(js, object, key ? key : "", key_len), out);
}

bool Ant_Embed_Set(ant_t *js, ant_value_t object, const char *key, size_t key_len, ant_value_t value, ant_value_t *out) {
  return Ant_Embed_SetValue(js, object, Key_FromName(js, key, key_len), value, out);
}

bool Ant_Embed_Has(ant_t *js, ant_value_t object, const char *key, size_t key_len, ant_value_t *out) {
  return Ant_Embed_HasValue(js, object, Key_FromName(js, key, key_len), out);
}

bool Ant_Embed_Delete(ant_t *js, ant_value_t object, const char *key, size_t key_len, ant_value_t *out) {
  return Ant_Embed_DeleteValue(js, object, Key_FromName(js, key, key_len), out);
}

bool Ant_Embed_HasValue(ant_t *js, ant_value_t object, ant_value_t key, ant_value_t *out) {
  if (is_err(key)) return Finish(js, key, out);
  ant_value_t found = do_in(js, key, object);
  return Finish(js, is_err(found) ? found : Ant_Value_FromBool(js_truthy(js, found)), out);
}

bool Ant_Embed_DeleteValue(ant_t *js, ant_value_t object, ant_value_t key, ant_value_t *out) {
  if (is_err(key)) return Finish(js, key, out);
  ant_value_t deleted = Ant_Object_DeleteProperty(js, object, key);
  return Finish(js, is_err(deleted) ? deleted : Ant_Value_FromBool(js_truthy(js, deleted)), out);
}

static ant_value_t Key_Normalize(ant_t *js, ant_value_t key) {
  uint8_t type = vtype(key);
  return type == kTypeString || type == kTypeSymbol || is_err(key) ? key : coerce_to_str(js, key);
}

bool Ant_Embed_GetValue(ant_t *js, ant_value_t object, ant_value_t key, ant_value_t *out) {
  if (!Receiver_Check(js, object, "read", out)) return false;

  key = Key_Normalize(js, key);
  if (is_err(key)) return Finish(js, key, out);
  if (vtype(key) == kTypeSymbol) return Finish(js, js_get_sym(js, object, key), out);

  size_t len = 0;
  const char *name = js_getstr(js, key, &len);

  return Finish(js, js_getprop_fallback_len(js, object, name, len), out);
}

bool Ant_Embed_SetValue(ant_t *js, ant_value_t object, ant_value_t key, ant_value_t value, ant_value_t *out) {
  if (!Receiver_Check(js, object, "set", out)) return false;

  key = Key_Normalize(js, key);
  if (is_err(key)) return Finish(js, key, out);

  ant_value_t stored = js_setprop(js, object, key, value);
  return Finish(js, is_err(stored) ? stored : Ant_Value_Undefined, out);
}

bool Ant_Embed_GetIndex(ant_t *js, ant_value_t object, uint32_t index, ant_value_t *out) {
  if (!Receiver_Check(js, object, "read", out)) return false;
  if (vtype(object) == kTypeArray) return Finish(js, js_arr_get(js, object, index), out);
  return Ant_Embed_GetValue(js, object, Key_FromIndex(js, index), out);
}

bool Ant_Embed_SetIndex(ant_t *js, ant_value_t object, uint32_t index, ant_value_t value, ant_value_t *out) {
  return Ant_Embed_SetValue(js, object, Key_FromIndex(js, index), value, out);
}

bool Ant_Embed_Keys(ant_t *js, ant_value_t object, ant_value_t *out) {
  ant_value_t keys = builtin_object_keys(js, &object, 1, Ant_Value_Undefined, Ant_Value_Undefined, Ant_Value_Undefined);
  return Finish(js, keys, out);
}

size_t Ant_Embed_ArrayLength(ant_t *js, ant_value_t array) {
  return vtype(array) == kTypeArray ? (size_t)js_arr_len(js, array) : 0;
}

void Ant_Embed_ArrayPush(ant_t *js, ant_value_t array, ant_value_t value) {
  if (vtype(array) == kTypeArray) js_arr_push(js, array, value);
}

bool Ant_Embed_Eval(ant_t *js, const char *source, size_t len, ant_value_t *out) {
  return Finish(js, js_eval_bytecode_eval(js, source ? source : "", len, false), out);
}

bool Ant_Embed_EvalModule(ant_t *js, const char *name, size_t name_len, const char *source, size_t len, ant_value_t *out) {
  char *path = Name_Copy(name, name_len);
  if (!path) return Finish(js, js_mkerr(js, "invalid module name"), out);

  ant_value_t ns = Ant_Object_CreateBare(js);
  if (is_err(ns)) {
    free(path);
    return Finish(js, ns, out);
  }

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, ns);

  const char *previous = js->filename;
  const char *filename = intern_string(js, path, name_len);
  if (filename) js_set_filename(js, filename);

  ant_value_t result = js_esm_eval_module_source(js, path, source ? source : "", len, ns);
  bool ok = Finish(js, is_err(result) ? result : ns, out);

  js_set_filename(js, previous);
  GC_ROOT_RESTORE(js, root_mark);
  free(path);

  return ok;
}

bool Ant_Embed_Import(ant_t *js, const char *specifier, size_t len, ant_value_t *out) {
  return Finish(js, js_esm_import_sync_cstr(js, specifier ? specifier : "", len), out);
}

// Only expose libraries that do not grant host I/O, process or module-loading authority.
static bool Embed_BuiltinAllowed(const ant_library_entry_t *lib) {
  if (lib->name_len == 2 && memcmp(lib->name, "vm", 2) == 0) return true;
  if (lib->name_len == 6 && memcmp(lib->name, "crypto", 6) == 0) return true;
  if (lib->name_len == 11 && memcmp(lib->name, "async_hooks", 11) == 0) return true;
  return false;
}

bool Ant_Embed_GetBuiltinModule(ant_t *js, const char *specifier, size_t len, ant_value_t *out) {
  if (!specifier) return Finish(js, js_mkerr(js, "builtin module name is required"), out);

  ant_builtin_name_kind_t kind = ANT_BUILTIN_NAME_NONE;
  const ant_library_entry_t *lib = ant_library_find(specifier, len, &kind);
  if (!lib || !lib->standard || kind == ANT_BUILTIN_NAME_ANT || !Embed_BuiltinAllowed(lib))
    return Finish(js, js_mkerr(js, "builtin module is not available for embedding"), out);

  if (lib->name_len == 6 && memcmp(lib->name, "crypto", 6) == 0) crypto_keys_init(js);
  return Finish(js, ant_library_load(js, lib), out);
}

bool Ant_Embed_InitWebGlobals(ant_t *js) {
  if (!js) return false;

  ant_value_t global = js_glob(js);
  init_crypto_module(js);
  init_structured_clone_module(js);
  js_base64_init_globals(js, global);
  init_readable_stream_module(js);
  init_writable_stream_module(js);
  init_transform_stream_module(js);
  init_compression_stream_module(js);

  return Finish(js, Ant_Value_Undefined, NULL);
}

bool Ant_Embed_Construct(ant_t *js, ant_value_t constructor, const ant_value_t *args, size_t nargs, ant_value_t *out) {
  if (!js_is_constructor(constructor)) return Finish(js, js_mkerr(js, "value is not a constructor"), out);
  return Finish(js, sv_construct(js->vm, js, constructor, (ant_value_t *)args, (int)nargs, constructor), out);
}

bool Ant_Embed_Call(
  ant_t *js, ant_value_t function, ant_value_t this_value,
  const ant_value_t *args, size_t nargs, ant_value_t *out
) {
  if (!is_callable(function)) return Finish(js, js_mkerr(js, "value is not a function"), out);

  ant_value_t result = sv_vm_call(
    js->vm, js, function, this_value,
    (ant_value_t *)args, (int)nargs, NULL, Ant_Value_Undefined
  );

  return Finish(js, result, out);
}

bool Ant_Embed_RegisterModule(ant_t *js, const char *specifier, size_t specifier_len, const char *source, size_t len) {
  char *name = Name_Copy(specifier, specifier_len);
  if (!name) return false;

  bool registered = Ant_Module_RegisterSource(js, name, source, len);
  free(name);

  return registered;
}

void Ant_Embed_SetModuleLoader(ant_t *js, ant_embed_resolve_fn resolve, ant_embed_load_fn load, void *data) {
  ant_embed_state_t *state = State_Get(js);

  state->resolve = resolve;
  state->load = load;
  state->loader_data = data;

  ant_module_loader_t loader = {
    .resolve = Loader_Resolve,
    .load = Loader_Load,
    .data = state,
  };

  Ant_Module_SetLoader(js, &loader);
}

void Ant_Embed_ResolvePromise(ant_t *js, ant_value_t promise, ant_value_t value) {
  if (vtype(promise) == kTypePromise) js_resolve_promise(js, promise, value);
}

void Ant_Embed_RejectPromise(ant_t *js, ant_value_t promise, ant_value_t value) {
  if (vtype(promise) == kTypePromise) js_reject_promise(js, promise, value);
}

ant_embed_promise_state_t Ant_Embed_PromiseState(ant_t *js, ant_value_t promise, ant_value_t *out) {
  ant_value_t settled = Ant_Value_Undefined;
  js_promise_settlement_t state = js_promise_get_settlement(js, promise, &settled);

  if (out) *out = settled;
  return (ant_embed_promise_state_t)state;
}

bool Ant_Embed_Await(ant_t *js, ant_value_t value, ant_value_t *out) {
  if (vtype(value) != kTypePromise) return Finish(js, value, out);

  ant_value_t settled = Ant_Value_Undefined;
  js_reactor_await_status_t status = js_reactor_blocking_await_promise(js, value, &settled, NULL, NULL);

  if (status == JS_REACTOR_AWAIT_FULFILLED) return Finish(js, settled, out);
  if (status != JS_REACTOR_AWAIT_REJECTED) return Finish(js, js_mkerr(js, "await was interrupted"), out);

  Ant_Exception_Clear(js);
  Interrupt_Settle(js);
  if (out) *out = settled;

  return false;
}

void Ant_Embed_RunMicrotasks(ant_t *js) {
  process_microtasks(js);
  Interrupt_Settle(js);
}

void Ant_Embed_RunLoop(ant_t *js) {
  js_run_event_loop(js);
  Interrupt_Settle(js);
}

bool Ant_Embed_Poll(ant_t *js) {
  js_reactor_pump_repl_nowait(js);
  Interrupt_Settle(js);
  return Ant_Reactor_Alive(js);
}

void Ant_Embed_Interrupt(ant_t *js) {
  if (!js->interrupts_armed) return;
  atomic_store_explicit(&js->interrupt_pending, 1, memory_order_relaxed);
  atomics_wake_isolate(js);
}

void Ant_Embed_ClearInterrupt(ant_t *js) {
  atomic_store_explicit(&js->interrupt_pending, 0, memory_order_relaxed);
}

void Ant_Embed_SetUncaughtHandler(ant_t *js, ant_embed_uncaught_fn handler, void *data) {
  ant_embed_state_t *state = State_Get(js);
  state->uncaught = handler;
  state->uncaught_data = data;
}

bool Ant_Embed_IsInterrupt(ant_value_t value) {
  return js_is_termination(value);
}

ant_embed_handle_t Ant_Embed_Retain(ant_t *js, ant_value_t value) {
  if (!is_tagged(value)) return 0;

  ant_value_type_t type = vtype_tagged(value);
  if (type == kTypeUndefined || type == kTypeNull || type == kTypeBool || type == kTypeError) return 0;

  ant_embed_state_t *state = State_Get(js);

  if (!state->handle_free) {
    uint32_t cap = state->handle_cap ? state->handle_cap * 2 : EMBED_HANDLE_FLOOR;
    ant_value_t *handles = realloc(state->handles, (size_t)cap * sizeof(*handles));
    if (!handles) gc_root_pin_failed();

    uint32_t first = state->handle_cap ? state->handle_cap : 1;
    for (uint32_t i = first; i < cap; i++) handles[i] = i + 1 < cap ? i + 1 : 0;
    handles[0] = 0;

    state->handles = handles;
    state->handle_cap = cap;
    state->handle_free = first;
  }

  ant_embed_handle_t handle = state->handle_free;
  state->handle_free = (uint32_t)state->handles[handle];
  state->handles[handle] = value;

  return handle;
}

ant_value_t Ant_Embed_HandleValue(ant_t *js, ant_embed_handle_t handle) {
  ant_embed_state_t *state = js->embed;
  if (!state || handle == 0 || handle >= state->handle_cap) return Ant_Value_Undefined;

  ant_value_t value = state->handles[handle];
  return is_tagged(value) ? value : Ant_Value_Undefined;
}

void Ant_Embed_Release(ant_t *js, ant_embed_handle_t handle) {
  ant_embed_state_t *state = js->embed;
  if (!state || handle == 0 || handle >= state->handle_cap) return;
  if (!is_tagged(state->handles[handle])) return;

  state->handles[handle] = state->handle_free;
  state->handle_free = handle;
}
