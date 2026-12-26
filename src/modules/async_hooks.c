#include "ant.h"
#include "cfunc.h"
#include "errors.h"
#include "internal.h"
#include "descriptors.h"

#include "gc/roots.h"
#include "silver/call.h"
#include "silver/engine.h"
#include "modules/async_context.h"
#include "modules/async_hooks.h"

static ant_value_t Captured_Run(ant_params_t) {
  if (nargs < 1 || !is_callable(args[0]))
    return js_mkerr_typed(js, JS_ERR_TYPE, "The \"fn\" argument must be of type function");

  return Ant_AsyncContext_Run(
    js, js_func_data(call_func), args[0], Ant_Value_Undefined,
    nargs > 1 ? args + 1 : NULL, nargs > 1 ? nargs - 1 : 0
  );
}

static ant_value_t AsyncLocalStorage_Construct(ant_params_t) {
  if (vtype(call_new_target) == kTypeUndefined)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Class constructor AsyncLocalStorage cannot be invoked without 'new'");

  GC_ROOT_SCOPE(root_mark, js);
  ant_value_t options = nargs > 0 ? args[0] : Ant_Value_Undefined;
  ant_value_t name = js_mkstr(js, "", 0);
  ant_value_t default_value = Ant_Value_Undefined;

  GC_ROOT_PIN(js, options);
  GC_ROOT_PIN(js, name);
  GC_ROOT_PIN(js, default_value);

  if (is_special_object(options)) {
    default_value = js_get(js, options, "defaultValue");
    if (is_err(default_value)) return default_value;

    ant_value_t given_name = js_get(js, options, "name");
    if (is_err(given_name)) return given_name;

    if (vtype(given_name) != kTypeUndefined) {
      name = js_tostring_val(js, given_name);
      if (is_err(name)) return name;
    }
  } else if (vtype(options) != kTypeUndefined)
    return js_mkerr_typed(js, JS_ERR_TYPE, "The \"options\" argument must be of type object");

  ant_value_t storage = Ant_AsyncContext_CreateInstance(js, js->sym.object_proto, call_new_target, BRAND_ASYNC_LOCAL_STORAGE);
  if (is_err(storage)) return storage;

  js_set_slot_wb(js, storage, SLOT_AUX, name);
  js_set_slot_wb(js, storage, SLOT_DATA, default_value);
  js->async_resources = true;
  return storage;
}

static inline ant_value_t AsyncLocalStorage_Check(ant_t *js, ant_value_t storage, const char *method) {
  if (js_check_brand(storage, BRAND_ASYNC_LOCAL_STORAGE)) return Ant_Value_Undefined;
  return js_mkerr_typed(js, JS_ERR_TYPE, "AsyncLocalStorage.prototype.%s called on an incompatible receiver", method);
}

static ant_value_t AsyncLocalStorage_RunWith(
  ant_t *js, ant_value_t storage, ant_value_t store, ant_value_t fn, ant_args_t
) {
  if (!is_callable(fn))
    return js_mkerr_typed(js, JS_ERR_TYPE, "The \"fn\" argument must be of type function");

  GC_ROOT_SCOPE(root_mark, js);
  ant_value_t outer = js->async_context;
  ant_value_t result = Ant_Value_Undefined;
  GC_ROOT_PIN(js, outer);
  GC_ROOT_PIN(js, result);

  ant_value_t entered = Ant_AsyncContext_Extend(js, outer, storage, store);
  if (is_err(entered)) return entered;
  GC_ROOT_PIN(js, entered);

  js->async_context = entered;
  js->async_scopes++;
  result = sv_call_value(js, fn, Ant_Value_Undefined, args, nargs);
  js->async_scopes--;

  if (js->async_context == entered) {
    js->async_context = outer;
    return result;
  }

  ant_value_t previous = Ant_Value_Undefined;
  ant_value_t restored = Ant_AsyncContext_Find(outer, storage, &previous)
    ? Ant_AsyncContext_Extend(js, js->async_context, storage, previous)
    : Ant_AsyncContext_Without(js, js->async_context, storage);
  if (is_err(restored)) return restored;

  js->async_context = restored;
  return result;
}

static ant_value_t AsyncLocalStorage_Run(ant_params_t) {
  ant_value_t checked = AsyncLocalStorage_Check(js, call_this, "run");
  if (is_err(checked)) return checked;

  return AsyncLocalStorage_RunWith(
    js, call_this, nargs > 0 ? args[0] : Ant_Value_Undefined,
    nargs > 1 ? args[1] : Ant_Value_Undefined,
    nargs > 2 ? args + 2 : NULL, nargs > 2 ? nargs - 2 : 0
  );
}

static ant_value_t AsyncLocalStorage_Exit(ant_params_t) {
  ant_value_t checked = AsyncLocalStorage_Check(js, call_this, "exit");
  if (is_err(checked)) return checked;

  return AsyncLocalStorage_RunWith(
    js, call_this, Ant_Value_Undefined,
    nargs > 0 ? args[0] : Ant_Value_Undefined,
    nargs > 1 ? args + 1 : NULL, nargs > 1 ? nargs - 1 : 0
  );
}

static ant_value_t AsyncLocalStorage_EnterWith(ant_params_t) {
  ant_value_t checked = AsyncLocalStorage_Check(js, call_this, "enterWith");
  if (is_err(checked)) return checked;

  ant_value_t store = nargs > 0 ? args[0] : Ant_Value_Undefined;
  ant_value_t context = Ant_AsyncContext_Extend(js, js->async_context, call_this, store);
  if (is_err(context)) return context;

  js->async_context = context;
  js->async_context_dirty = true;
  return Ant_Value_Undefined;
}

static ant_value_t AsyncLocalStorage_GetStore(ant_params_t) {
  ant_value_t checked = AsyncLocalStorage_Check(js, call_this, "getStore");
  if (is_err(checked)) return checked;
  return Ant_AsyncContext_Lookup(js, call_this, js_get_slot(call_this, SLOT_DATA));
}

static ant_value_t AsyncLocalStorage_Disable(ant_params_t) {
  ant_value_t checked = AsyncLocalStorage_Check(js, call_this, "disable");
  if (is_err(checked)) return checked;

  ant_value_t context = Ant_AsyncContext_Without(js, js->async_context, call_this);
  if (is_err(context)) return context;

  js->async_context = context;
  js->async_context_dirty = true;
  return Ant_Value_Undefined;
}

static ant_value_t AsyncLocalStorage_Name(ant_params_t) {
  ant_value_t checked = AsyncLocalStorage_Check(js, call_this, "name");
  if (is_err(checked)) return checked;
  return js_get_slot(call_this, SLOT_AUX);
}

static ant_value_t AsyncLocalStorage_Bind(ant_params_t) {
  if (nargs < 1 || !is_callable(args[0]))
    return js_mkerr_typed(js, JS_ERR_TYPE, "The \"fn\" argument must be of type function");
  return Ant_AsyncContext_Bind(js, js->async_context, args[0], T_EMPTY);
}

static ant_value_t AsyncLocalStorage_Snapshot(ant_params_t) {
  return js_heavy_mkfun(js, Captured_Run, js->async_context);
}

static ant_value_t AsyncResource_Construct(ant_params_t) {
  if (vtype(call_new_target) == kTypeUndefined)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Class constructor AsyncResource cannot be invoked without 'new'");

  ant_value_t resource = Ant_AsyncContext_CreateInstance(js, js->sym.object_proto, call_new_target, BRAND_ASYNC_RESOURCE);
  if (is_err(resource)) return resource;

  js_set_slot_wb(js, resource, SLOT_DATA, js->async_context);
  return resource;
}

static inline ant_value_t AsyncResource_Check(ant_t *js, ant_value_t resource, const char *method) {
  if (js_check_brand(resource, BRAND_ASYNC_RESOURCE)) return Ant_Value_Undefined;
  return js_mkerr_typed(js, JS_ERR_TYPE, "AsyncResource.prototype.%s called on an incompatible receiver", method);
}

static ant_value_t AsyncResource_RunInAsyncScope(ant_params_t) {
  ant_value_t checked = AsyncResource_Check(js, call_this, "runInAsyncScope");
  if (is_err(checked)) return checked;

  if (nargs < 1 || !is_callable(args[0]))
    return js_mkerr_typed(js, JS_ERR_TYPE, "The \"fn\" argument must be of type function");

  return Ant_AsyncContext_Run(
    js, js_get_slot(call_this, SLOT_DATA), args[0],
    nargs > 1 ? args[1] : Ant_Value_Undefined,
    nargs > 2 ? args + 2 : NULL, nargs > 2 ? nargs - 2 : 0
  );
}

static ant_value_t AsyncResource_BindWith(ant_t *js, ant_value_t context, ant_value_t fn, ant_value_t this_val) {
  if (!is_callable(fn))
    return js_mkerr_typed(js, JS_ERR_TYPE, "The \"fn\" argument must be of type function");
  return Ant_AsyncContext_Bind(js, context, fn, vtype(this_val) == kTypeUndefined ? T_EMPTY : this_val);
}

static ant_value_t AsyncResource_Bind(ant_params_t) {
  ant_value_t checked = AsyncResource_Check(js, call_this, "bind");
  if (is_err(checked)) return checked;

  return AsyncResource_BindWith(
    js, js_get_slot(call_this, SLOT_DATA),
    nargs > 0 ? args[0] : Ant_Value_Undefined,
    nargs > 1 ? args[1] : Ant_Value_Undefined
  );
}

static ant_value_t AsyncResource_StaticBind(ant_params_t) {
  return AsyncResource_BindWith(
    js, js->async_context,
    nargs > 0 ? args[0] : Ant_Value_Undefined,
    nargs > 2 ? args[2] : Ant_Value_Undefined
  );
}

static ant_value_t AsyncResource_EmitDestroy(ant_params_t) {
  return call_this;
}

static ant_value_t AsyncResource_AsyncId(ant_params_t) {
  return Ant_Value_FromNumber(0);
}

static ant_value_t AsyncHook_Toggle(ant_params_t) {
  return call_this;
}

static ant_value_t AsyncHooks_CreateHook(ant_params_t) {
  ant_value_t hook = Ant_Object_Create(js);
  js_set(js, hook, "enable", Ant_Function_Create(AsyncHook_Toggle));
  js_set(js, hook, "disable", Ant_Function_Create(AsyncHook_Toggle));
  return hook;
}

static ant_value_t AsyncHooks_ExecutionAsyncId(ant_params_t) {
  return Ant_Value_FromNumber(1);
}

static ant_value_t AsyncHooks_TriggerAsyncId(ant_params_t) {
  return Ant_Value_FromNumber(0);
}

static ant_value_t AsyncHooks_ExecutionAsyncResource(ant_params_t) {
  return Ant_Object_Create(js);
}

ant_value_t async_hooks_library(ant_t *js) {
  ant_value_t lib = Ant_Object_CreateBare(js);

  ant_value_t storage_proto = Ant_Object_Create(js);
  defmethod(js, storage_proto, "run", 3, Ant_Function_CreateWithArity(AsyncLocalStorage_Run, 2));
  defmethod(js, storage_proto, "exit", 4, Ant_Function_CreateWithArity(AsyncLocalStorage_Exit, 1));
  defmethod(js, storage_proto, "enterWith", 9, Ant_Function_CreateWithArity(AsyncLocalStorage_EnterWith, 1));
  defmethod(js, storage_proto, "getStore", 8, Ant_Function_Create(AsyncLocalStorage_GetStore));
  defmethod(js, storage_proto, "disable", 7, Ant_Function_Create(AsyncLocalStorage_Disable));
  js_set_getter_desc(js, storage_proto, "name", 4, Ant_Function_Create(AsyncLocalStorage_Name), JS_DESC_C);

  ant_value_t storage_ctor = Ant_Function_CreateConstructor(
    js, AsyncLocalStorage_Construct, storage_proto, "AsyncLocalStorage", 0
  );
  defmethod(js, storage_ctor, "bind", 4, Ant_Function_CreateWithArity(AsyncLocalStorage_Bind, 1));
  defmethod(js, storage_ctor, "snapshot", 8, Ant_Function_Create(AsyncLocalStorage_Snapshot));
  js_set(js, lib, "AsyncLocalStorage", storage_ctor);

  ant_value_t resource_proto = Ant_Object_Create(js);
  defmethod(js, resource_proto, "runInAsyncScope", 15, Ant_Function_CreateWithArity(AsyncResource_RunInAsyncScope, 2));
  defmethod(js, resource_proto, "bind", 4, Ant_Function_CreateWithArity(AsyncResource_Bind, 2));
  defmethod(js, resource_proto, "emitDestroy", 11, Ant_Function_Create(AsyncResource_EmitDestroy));
  defmethod(js, resource_proto, "asyncId", 7, Ant_Function_Create(AsyncResource_AsyncId));
  defmethod(js, resource_proto, "triggerAsyncId", 14, Ant_Function_Create(AsyncResource_AsyncId));

  ant_value_t resource_ctor = Ant_Function_CreateConstructor(
    js, AsyncResource_Construct, resource_proto, "AsyncResource", 1
  );
  defmethod(js, resource_ctor, "bind", 4, Ant_Function_CreateWithArity(AsyncResource_StaticBind, 3));
  js_set(js, lib, "AsyncResource", resource_ctor);

  js_set(js, lib, "createHook", Ant_Function_CreateWithArity(AsyncHooks_CreateHook, 1));
  js_set(js, lib, "executionAsyncId", Ant_Function_Create(AsyncHooks_ExecutionAsyncId));
  js_set(js, lib, "triggerAsyncId", Ant_Function_Create(AsyncHooks_TriggerAsyncId));
  js_set(js, lib, "executionAsyncResource", Ant_Function_Create(AsyncHooks_ExecutionAsyncResource));
  js_set(js, lib, "asyncWrapProviders", Ant_Object_CreateBare(js));
  js_set_tostringtag(js, lib, Ant_String_FromLiteral(js, "async_hooks"));

  return lib;
}
