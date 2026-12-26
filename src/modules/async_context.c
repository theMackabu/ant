#include <math.h>
#include <limits.h>

#include "ant.h"
#include "cfunc.h"
#include "errors.h"
#include "internal.h"
#include "arrays.h"
#include "descriptors.h"

#include "gc/roots.h"
#include "silver/call.h"
#include "silver/engine.h"
#include "modules/async_context.h"

enum {
  BOUND_FUNCTION = 0,
  BOUND_CONTEXT,
  BOUND_THIS,
};

static inline const ant_value_t *Mapping_Entries(ant_value_t context, ant_offset_t *len) {
  *len = 0;
  if (vtype(context) != kTypeArray) return NULL;

  ant_object_t *ptr = js_obj_ptr(js_as_obj(context));
  if (!array_dense_storage(ptr)) return NULL;

  *len = (ant_offset_t)ptr->u.array.len;
  return ptr->u.array.data;
}

bool Ant_AsyncContext_Find(ant_value_t context, ant_value_t key, ant_value_t *value) {
  ant_offset_t len;
  const ant_value_t *entries = Mapping_Entries(context, &len);

  for (ant_offset_t i = 0; i + 1 < len; i += 2) {
    if (entries[i] != key) continue;
    *value = entries[i + 1];
    return true;
  }

  return false;
}

ant_value_t Ant_AsyncContext_Lookup(ant_t *js, ant_value_t key, ant_value_t fallback) {
  ant_value_t value = fallback;
  Ant_AsyncContext_Find(js->async_context, key, &value);
  return value;
}

static ant_value_t Mapping_Copy(ant_t *js, ant_value_t context, ant_value_t key, ant_value_t *out) {
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, context);
  GC_ROOT_PIN(js, key);

  ant_value_t next = Ant_Array_Create(js);
  if (is_err(next)) return next;
  GC_ROOT_PIN(js, next);

  ant_offset_t len;
  Mapping_Entries(context, &len);

  for (ant_offset_t i = 0; i + 1 < len; i += 2) {
    const ant_value_t *entries = Mapping_Entries(context, &len);
    if (entries[i] == key) continue;
    ant_value_t entry_key = entries[i];
    ant_value_t entry_value = entries[i + 1];
    js_arr_push(js, next, entry_key);
    js_arr_push(js, next, entry_value);
  }

  *out = next;
  return Ant_Value_Undefined;
}

ant_value_t Ant_AsyncContext_Extend(ant_t *js, ant_value_t context, ant_value_t key, ant_value_t value) {
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, value);

  ant_value_t next = Ant_Value_Undefined;
  ant_value_t copied = Mapping_Copy(js, context, key, &next);
  if (is_err(copied)) return copied;
  GC_ROOT_PIN(js, next);

  js_arr_push(js, next, key);
  js_arr_push(js, next, value);
  return next;
}

void Ant_AsyncContext_Disable(ant_t *js, ant_value_t context, ant_value_t key) {
  ant_offset_t len;
  const ant_value_t *entries = Mapping_Entries(context, &len);
  for (ant_offset_t i = 0; i + 1 < len; i += 2) {
    if (entries[i] != key) continue;
    ant_offset_t last = len - 2;
    if (i != last) {
      ant_value_t last_key = entries[last];
      ant_value_t last_value = entries[last + 1];
      js_arr_set_index(js, context, i, last_key);
      js_arr_set_index(js, context, i + 1, last_value);
    }
    js_arr_set_dense_length(js, context, last);
    return;
  }
}

ant_value_t Ant_AsyncContext_Without(ant_t *js, ant_value_t context, ant_value_t key) {
  ant_offset_t len;
  const ant_value_t *entries = Mapping_Entries(context, &len);

  bool present = false;
  for (ant_offset_t i = 0; i + 1 < len && !present; i += 2) present = entries[i] == key;
  if (!present) return context;
  if (len == 2) return Ant_Value_Undefined;

  ant_value_t next = Ant_Value_Undefined;
  ant_value_t copied = Mapping_Copy(js, context, key, &next);
  return is_err(copied) ? copied : next;
}

ant_value_t Ant_AsyncContext_Run(ant_t *js, ant_value_t context, ant_value_t fn, ant_value_t this_val, ant_args_t) {
  ant_async_scope_t scope;
  Ant_AsyncContext_EnterHost(js, &scope, context);

  ant_value_t result = sv_call_value(js, fn, this_val, args, nargs);
  Ant_AsyncContext_LeaveScope(js, &scope);
  return result;
}

static ant_value_t Bound_Call(ant_params_t) {
  ant_value_t bound = js_func_data(call_func);
  ant_value_t fn = js_arr_get(js, bound, BOUND_FUNCTION);
  ant_value_t context = js_arr_get(js, bound, BOUND_CONTEXT);
  ant_value_t this_val = js_arr_len(js, bound) > BOUND_THIS ? js_arr_get(js, bound, BOUND_THIS) : call_this;
  return Ant_AsyncContext_Run(js, context, fn, this_val, args, nargs);
}

void Ant_AsyncContext_AttachSlow(ant_t *js, ant_value_t resource, ant_value_t context) {
  if (vtype(context) != kTypeArray || !is_special_object(resource)) return;
  js_set_slot_wb(js, resource, SLOT_ASYNC_CONTEXT, context);
  js->async_resources = true;
}

void Ant_AsyncContext_Record(ant_t *js, ant_value_t resource) {
  if (!is_special_object(resource)) return;
  ant_value_t context = js->async_context;
  if (context == Ant_Value_Undefined) context = Ant_Value_Null;
  else js->async_resources = true;
  js_set_slot_wb(js, resource, SLOT_ASYNC_CONTEXT, context);
}

static inline bool Host_AtBoundary(ant_t *js) {
  return
    js->vm_exec_depth == 0 && js->jit_active_depth == 0 &&
    js->async_scopes == 0 && !js->microtasks_draining;
}

static inline void Host_RecordUncaught(ant_t *js) {
  if (js->exception == Ant_Value_Undefined || js->uncaught_error == js->exception) return;
  js->uncaught_context = js->async_context;
  js->uncaught_error = js->exception;
}

void Ant_AsyncContext_EnterHost(ant_t *js, ant_async_scope_t *scope, ant_value_t context) {
  Ant_AsyncContext_Enter(js, scope, context);
  js->async_scopes++;
}

void Ant_AsyncContext_LeaveScope(ant_t *js, ant_async_scope_t *scope) {
  js->async_scopes--;
  Ant_AsyncContext_Leave(js, scope);
}

void Ant_AsyncContext_LeaveHost(ant_t *js, ant_async_scope_t *scope) {
  Host_RecordUncaught(js);
  Ant_AsyncContext_LeaveScope(js, scope);
}

void Ant_AsyncContext_EnterLoop(ant_t *js) {
  if (js->async_loops++ != 0) return;
  js->async_root = js->async_context;
  js->async_context_dirty = false;
  js->async_scopes--;
}

void Ant_AsyncContext_LeaveLoop(ant_t *js) {
  if (--js->async_loops == 0) js->async_scopes++;
}

void Ant_AsyncContext_Settle(ant_t *js) {
  if (!Host_AtBoundary(js)) return;
  js->async_context_dirty = false;
  if (js->async_context == js->async_root) return;
  Host_RecordUncaught(js);
  js->async_context = js->async_root;
}

ant_value_t Ant_AsyncContext_Recorded(ant_value_t resource, ant_value_t fallback) {
  ant_value_t context = js_get_slot(resource, SLOT_ASYNC_CONTEXT);
  if (is_null(context)) return Ant_Value_Undefined;
  return vtype(context) == kTypeArray ? context : fallback;
}

bool Ant_AsyncContext_EnterResource(ant_t *js, ant_async_scope_t *scope, ant_value_t resource) {
  ant_value_t context = Ant_AsyncContext_Recorded(resource, T_EMPTY);
  if (is_empty_slot(context)) {
    if (!Host_AtBoundary(js)) return false;
    context = js->async_context;
  }

  Ant_AsyncContext_EnterHost(js, scope, context);
  return true;
}

ant_value_t Ant_AsyncContext_CallHost(ant_t *js, ant_value_t context, ant_value_t fn, ant_value_t this_val, ant_args_t) {
  ant_async_scope_t scope;
  Ant_AsyncContext_EnterHost(js, &scope, context);
  ant_value_t result = sv_vm_call(js->vm, js, fn, this_val, args, nargs, NULL, Ant_Value_Undefined);
  Ant_AsyncContext_LeaveHost(js, &scope);

  return result;
}

static ant_value_t Captured_Call(ant_params_t) {
  ant_value_t bound = js_func_data(call_func);
  ant_value_t fn = js_arr_get(js, bound, BOUND_FUNCTION);
  ant_value_t context = js_arr_get(js, bound, BOUND_CONTEXT);

  return Ant_AsyncContext_CallHost(js, context, fn, call_this, args, nargs);
}

ant_value_t Ant_AsyncContext_Capture(ant_t *js, ant_value_t fn) {
  if (__builtin_expect(js->async_context == Ant_Value_Undefined && !js->async_resources, 1)) return fn;
  if (!is_callable(fn)) return fn;

  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, fn);

  ant_value_t bound = Ant_Array_Create(js);
  if (is_err(bound)) return bound;
  GC_ROOT_PIN(js, bound);

  js_arr_push(js, bound, fn);
  js_arr_push(js, bound, js->async_context);
  return js_heavy_mkfun(js, Captured_Call, bound);
}

static ant_value_t Bound_Length(ant_t *js, ant_value_t fn, double *out) {
  *out = 0;
  if (vtype(fn) == kTypeBuiltin) fn = js_cfunc_lookup_promoted(js, fn);
  if (vtype(fn) == kTypeBuiltin) {
    ant_value_t length = js_cfunc_length_value(fn);
    if (vtype(length) == kTypeNumber) *out = Ant_Value_AsNumberUnchecked(length);
    return Ant_Value_Undefined;
  }

  ant_value_t has_length = Ant_Object_HasOwn(js, fn, js->length_str);
  if (is_err(has_length)) return has_length;
  if (has_length != Ant_Value_True) return Ant_Value_Undefined;

  ant_value_t length = js_get(js, fn, "length");
  if (is_err(length)) return length;
  if (vtype(length) != kTypeNumber) return Ant_Value_Undefined;

  double number = Ant_Value_AsNumberUnchecked(length);
  if (isnan(number) || number < 0) return Ant_Value_Undefined;
  *out = isinf(number) ? number : trunc(number);
  return Ant_Value_Undefined;
}

ant_value_t Ant_AsyncContext_Bind(ant_t *js, ant_value_t context, ant_value_t fn, ant_value_t this_val) {
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, context);
  GC_ROOT_PIN(js, fn);
  GC_ROOT_PIN(js, this_val);

  double length = 0;
  ant_value_t length_result = Bound_Length(js, fn, &length);
  if (is_err(length_result)) return length_result;

  ant_value_t name = js_get(js, fn, "name");
  if (is_err(name)) return name;
  GC_ROOT_PIN(js, name);

  ant_value_t bound = Ant_Array_Create(js);
  if (is_err(bound)) return bound;
  GC_ROOT_PIN(js, bound);

  js_arr_push(js, bound, fn);
  js_arr_push(js, bound, context);
  if (!is_empty_slot(this_val)) js_arr_push(js, bound, this_val);

  ant_value_t wrapped = js_heavy_mkfun(js, Bound_Call, bound);
  if (is_err(wrapped)) return wrapped;
  GC_ROOT_PIN(js, wrapped);

  size_t name_len = 0;
  const char *name_ptr = vtype(name) == kTypeString ? js_getstr(js, name, &name_len) : "";
  ant_value_t named = js_set_function_name_prefixed(js, wrapped, "wrapped ", 8, name_ptr, name_len);
  if (is_err(named)) return named;

  ant_value_t length_value = Ant_Value_FromNumber(length);
  ant_value_t defined = length <= (double)INT_MAX
    ? js_define_function_length(js, wrapped, (int)length)
    : mkprop(js, js_func_obj(wrapped), js->length_str, length_value, ANT_PROP_ATTR_CONFIGURABLE);

  return is_err(defined) ? defined : wrapped;
}

ant_value_t Ant_AsyncContext_CreateInstance(ant_t *js, ant_value_t fallback_proto, ant_value_t new_target, int brand) {
  ant_value_t proto = js_instance_proto_from_new_target(js, fallback_proto, new_target);
  if (is_err(proto)) return proto;

  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, proto);

  ant_value_t obj = Ant_Object_CreateBare(js);
  if (is_err(obj)) return obj;
  if (is_special_object(proto)) js_set_proto_init(obj, proto);

  js_obj_extra_reserve(js_obj_ptr(obj), 3);
  js_set_slot(obj, SLOT_BRAND, Ant_Value_FromNumber((double)brand));
  return obj;
}

static ant_value_t Variable_Construct(ant_params_t) {
  if (vtype(call_new_target) == kTypeUndefined)
    return js_mkerr_typed(js, JS_ERR_TYPE, "AsyncContext.Variable constructor requires 'new'");

  GC_ROOT_SCOPE(root_mark, js);
  ant_value_t options = nargs > 0 ? args[0] : Ant_Value_Undefined;
  ant_value_t name = js_mkstr(js, "", 0);
  ant_value_t default_value = Ant_Value_Undefined;

  GC_ROOT_PIN(js, options);
  GC_ROOT_PIN(js, name);
  GC_ROOT_PIN(js, default_value);

  if (is_special_object(options)) {
    ant_value_t has_name = do_in(js, js_mkstr(js, "name", 4), options);
    if (is_err(has_name)) return has_name;

    if (has_name == Ant_Value_True) {
      name = js_get(js, options, "name");
      if (is_err(name)) return name;
      if (vtype(name) == kTypeSymbol)
        return js_mkerr_typed(js, JS_ERR_TYPE, "Cannot convert a Symbol value to a string");
      name = js_tostring_val(js, name);
      if (is_err(name)) return name;
    }

    default_value = js_get(js, options, "defaultValue");
    if (is_err(default_value)) return default_value;
  }

  ant_value_t variable = Ant_AsyncContext_CreateInstance(
    js, js->builtins.async_context_variable_proto,
    call_new_target, BRAND_ASYNC_CONTEXT_VARIABLE
  );
  if (is_err(variable)) return variable;

  js_set_slot_wb(js, variable, SLOT_AUX, name);
  js_set_slot_wb(js, variable, SLOT_DATA, default_value);
  return variable;
}

static ant_value_t Variable_Run(ant_params_t) {
  if (!js_check_brand(call_this, BRAND_ASYNC_CONTEXT_VARIABLE))
    return js_mkerr_typed(js, JS_ERR_TYPE, "AsyncContext.Variable.prototype.run called on an incompatible receiver");

  GC_ROOT_SCOPE(root_mark, js);
  ant_value_t value = nargs > 0 ? args[0] : Ant_Value_Undefined;
  ant_value_t fn = nargs > 1 ? args[1] : Ant_Value_Undefined;

  ant_value_t context = Ant_AsyncContext_Extend(js, js->async_context, call_this, value);
  if (is_err(context)) return context;
  js->async_resources = true;
  GC_ROOT_PIN(js, context);

  return Ant_AsyncContext_Run(
    js, context, fn, Ant_Value_Undefined,
    nargs > 2 ? args + 2 : NULL, nargs > 2 ? nargs - 2 : 0
  );
}

static ant_value_t Variable_Get(ant_params_t) {
  if (!js_check_brand(call_this, BRAND_ASYNC_CONTEXT_VARIABLE))
    return js_mkerr_typed(js, JS_ERR_TYPE, "AsyncContext.Variable.prototype.get called on an incompatible receiver");
  return Ant_AsyncContext_Lookup(js, call_this, js_get_slot(call_this, SLOT_DATA));
}

static ant_value_t Variable_Name(ant_params_t) {
  if (!js_check_brand(call_this, BRAND_ASYNC_CONTEXT_VARIABLE))
    return js_mkerr_typed(js, JS_ERR_TYPE, "AsyncContext.Variable.prototype.name called on an incompatible receiver");
  return js_get_slot(call_this, SLOT_AUX);
}

static ant_value_t Snapshot_Construct(ant_params_t) {
  if (vtype(call_new_target) == kTypeUndefined)
    return js_mkerr_typed(js, JS_ERR_TYPE, "AsyncContext.Snapshot constructor requires 'new'");

  ant_value_t snapshot = Ant_AsyncContext_CreateInstance(
    js, js->builtins.async_context_snapshot_proto,
    call_new_target, BRAND_ASYNC_CONTEXT_SNAPSHOT
  );
  if (is_err(snapshot)) return snapshot;

  js_set_slot_wb(js, snapshot, SLOT_DATA, js->async_context);
  return snapshot;
}

static ant_value_t Snapshot_Run(ant_params_t) {
  if (!js_check_brand(call_this, BRAND_ASYNC_CONTEXT_SNAPSHOT))
    return js_mkerr_typed(js, JS_ERR_TYPE, "AsyncContext.Snapshot.prototype.run called on an incompatible receiver");

  return Ant_AsyncContext_Run(
    js, js_get_slot(call_this, SLOT_DATA),
    nargs > 0 ? args[0] : Ant_Value_Undefined, Ant_Value_Undefined,
    nargs > 1 ? args + 1 : NULL, nargs > 1 ? nargs - 1 : 0
  );
}

static ant_value_t Snapshot_Wrap(ant_params_t) {
  if (nargs < 1 || !is_callable(args[0]))
    return js_mkerr_typed(js, JS_ERR_TYPE, "AsyncContext.Snapshot.wrap requires a function");
  return Ant_AsyncContext_Bind(js, js->async_context, args[0], T_EMPTY);
}

void init_async_context_module(ant_t *js) {
  ant_value_t object_proto = js->sym.object_proto;
  ant_value_t namespace = Ant_Object_Create(js);

  ant_value_t variable_proto = Ant_Object_CreateBare(js);
  js_set_proto_init(variable_proto, object_proto);
  js->builtins.async_context_variable_proto = variable_proto;
  defmethod(js, variable_proto, "run", 3, Ant_Function_CreateWithArity(Variable_Run, 2));
  defmethod(js, variable_proto, "get", 3, Ant_Function_Create(Variable_Get));
  js_set_getter_desc(js, variable_proto, "name", 4, Ant_Function_Create(Variable_Name), JS_DESC_C);
  js_set_tostringtag(js, variable_proto, js_mkstr(js, "AsyncContext.Variable", 21));

  ant_value_t variable_ctor = Ant_Function_CreateIntrinsicConstructor(js, Variable_Construct, variable_proto, "Variable", 1);
  defmethod(js, namespace, "Variable", 8, variable_ctor);

  ant_value_t snapshot_proto = Ant_Object_CreateBare(js);
  js_set_proto_init(snapshot_proto, object_proto);
  js->builtins.async_context_snapshot_proto = snapshot_proto;
  defmethod(js, snapshot_proto, "run", 3, Ant_Function_CreateWithArity(Snapshot_Run, 1));
  js_set_tostringtag(js, snapshot_proto, js_mkstr(js, "AsyncContext.Snapshot", 21));

  ant_value_t snapshot_ctor = Ant_Function_CreateIntrinsicConstructor(js, Snapshot_Construct, snapshot_proto, "Snapshot", 0);
  defmethod(js, snapshot_ctor, "wrap", 4, Ant_Function_CreateWithArity(Snapshot_Wrap, 1));
  defmethod(js, namespace, "Snapshot", 8, snapshot_ctor);

  js_set_tostringtag(js, namespace, js_mkstr(js, "AsyncContext", 12));
  js_set_global_builtin(js, "AsyncContext", namespace);
}
