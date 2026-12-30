#include "arrays.h"
#include <stdlib.h>
#include <string.h>

#include "ant.h"
#include "cfunc.h"
#include "errors.h"
#include "internal.h"
#include "silver/call.h"

#include "modules/proxy.h"
#include "modules/reflect.h"

static ant_value_t reflect_target(ant_native_params_t, const char *method) {
  ant_value_t target = nargs > 0 ? args[0] : Ant_Value_Undefined;
  if (vtype(target) == kTypeBuiltin) target = js_cfunc_promote(js, target);
  if (is_err(target) || is_object_type(target)) return target;
  return js_mkerr_typed(js, JS_ERR_TYPE, "Reflect.%s called on non-object", method);
}

static ant_value_t reflect_get(ant_params_t) {
  ant_value_t target = reflect_target(js, args, nargs, "get");
  if (is_err(target)) return target;
  
  ant_value_t key = nargs > 1 ? args[1] : Ant_Value_Undefined;
  bool has_receiver = nargs > 2;
  ant_value_t receiver = has_receiver ? args[2] : target;

  ant_value_t prop_key = key;
  if (is_object_type(prop_key)) {
    prop_key = js_to_primitive(js, prop_key, 1);
    if (is_err(prop_key)) return prop_key;
  }

  if (vtype(prop_key) == kTypeSymbol) return has_receiver
    ? js_get_sym_with_receiver(js, target, prop_key, receiver)
    : js_get_sym(js, target, prop_key);

  if (vtype(prop_key) != kTypeString) {
    prop_key = js_tostring_val(js, prop_key);
    if (is_err(prop_key)) return prop_key;
  }

  size_t key_len = 0;
  char *key_str = js_getstr(js, prop_key, &key_len);
  if (!key_str) return Ant_Value_Undefined;

  if (!has_receiver || strict_eq_values(js, target, receiver))
    return js_getprop_fallback_len(js, target, key_str, key_len);
  return js_getprop_super(js, target, receiver, key_str, key_len);
}

static ant_value_t reflect_set(ant_params_t) {
  ant_value_t target = reflect_target(js, args, nargs, "set");
  if (is_err(target)) return target;
  
  ant_value_t key = nargs > 1 ? args[1] : Ant_Value_Undefined;
  ant_value_t value = nargs > 2 ? args[2] : Ant_Value_Undefined;
  
  if (is_object_type(key)) {
    key = js_to_primitive(js, key, 1);
    if (is_err(key)) return key;
  }
  
  if (vtype(key) != kTypeSymbol && vtype(key) != kTypeString) {
    key = js_tostring_val(js, key);
    if (is_err(key)) return key;
  }
  
  ant_value_t result = nargs > 3 || vtype(args[0]) == kTypeBuiltin
    ? js_set_with_receiver(js, target, key, value, nargs > 3 ? args[3] : args[0])
    : js_set_reporting(js, target, key, value);
  
  if (is_err(result)) return result;
  if (Ant_Exception_Pending(js)) return Ant_Exception_Current(js);
  
  return result;
}

static ant_value_t reflect_has(ant_params_t) {
  ant_value_t target = reflect_target(js, args, nargs, "has");
  if (is_err(target)) return target;
  return do_in(js, nargs >= 2 ? args[1] : Ant_Value_Undefined, target);
}

static ant_value_t reflect_delete_property(ant_params_t) {
  ant_value_t target = reflect_target(js, args, nargs, "deleteProperty");
  if (is_err(target)) return target;
  
  return Ant_Object_DeleteProperty(js, target, nargs > 1 ? args[1] : Ant_Value_Undefined);
}

static ant_value_t reflect_own_keys(ant_params_t) {
  ant_value_t target = reflect_target(js, args, nargs, "ownKeys");
  if (is_err(target)) return target;
  return js_own_property_keys(js, target, true, false);
}

static ant_value_t reflect_construct_from(
  ant_t *js, ant_value_t target, ant_value_t args_arr, ant_value_t new_target,
  bool explicit_new_target, ant_value_t *listed, int listed_count
) {
  if (!js_is_constructor(target)) {
    return js_mkerr(js, "Reflect.construct: first argument must be a constructor");
  }
  
  if (explicit_new_target && !js_is_constructor(new_target)) {
    return js_mkerr(js, "Reflect.construct: third argument must be a constructor");
  }
  
  ant_arg_list_t list = { .args = listed, .argc = listed_count, .rooted = false };
  if (!listed) {
    if (!is_object_type(args_arr))
      return js_mkerr_typed(js, JS_ERR_TYPE, "Reflect.construct: second argument must be an array-like object");
  
    ant_value_t err = Ant_ArgList_FromArrayLike(js, args_arr, &list);
    if (is_err(err)) return err;
  }
  
  ant_value_t result;
  ant_value_t proto = 0;
  sv_construct_route_t route = SV_CONSTRUCT_SEEDED;
  if (new_target != target) route = sv_construct_route(js, target, new_target, &proto);
  else if (vtype(target) != kTypeFunction) route = SV_CONSTRUCT_GENERIC;

  if (route == SV_CONSTRUCT_GENERIC) {
    result = sv_construct(js->vm, js, target, list.args, list.argc, new_target);
  } else {
    ant_value_t effective_new_target = new_target;
    if (!proto) {
      sv_closure_t *closure = js_func_closure(target);
      bool bound = closure->call_flags & (SV_CALL_HAS_BOUND_THIS | SV_CALL_HAS_BOUND_ARGS);
      proto = new_target == target && !bound
        ? sv_construct_prototype_cached(js, target, (ant_object_t *)vptr(js_func_obj(target)), closure->func)
        : sv_prepare_construct_meta(js, target, new_target, &effective_new_target);
    }
    
    if (is_err(proto)) {
      Ant_ArgList_Release(&list);
      return proto;
    }

    ant_value_t new_obj = js_mkobj_with_proto_slots(
      js, is_object_type(proto) ? proto : Ant_Value_Undefined, sv_construct_slots_of(target)
    );

    ant_value_t ctor_this = new_obj;
    if (__builtin_expect(route == SV_CONSTRUCT_SEEDED_PENDING, 0)) {
      sv_construct_pending_t outer = sv_construct_pending_enter(js, new_obj, true);
      result = sv_vm_call(
        js->vm, js, target, new_obj, list.args,
        list.argc, &ctor_this, effective_new_target
      );
      sv_construct_pending_leave(js, &outer);
    } else result = sv_vm_call(
      js->vm, js, target, new_obj, list.args, 
      list.argc, &ctor_this, effective_new_target
    );
    
    if (!is_err(result)) result = sv_construct_result(result, ctor_this, new_obj);
  }
  
  Ant_ArgList_Release(&list);
  return result;
}

static ant_value_t reflect_construct(ant_params_t) {
  if (nargs < 2) {
    return js_mkerr(js, "Reflect.construct requires at least 2 arguments");
  }
  
  return reflect_construct_from(js, args[0], args[1], nargs >= 3 ? args[2] : args[0], nargs >= 3, NULL, 0);
}

static ant_value_t reflect_apply(ant_params_t) {
  if (nargs < 3) {
    return js_mkerr(js, "Reflect.apply requires 3 arguments");
  }
  
  ant_value_t target = args[0];
  ant_value_t this_arg = args[1];
  ant_value_t args_arr = args[2];
  
  if (!is_callable(target)) return js_mkerr(js, "Reflect.apply: first argument must be a function");

  if (vtype(args_arr) == kTypeUndefined || vtype(args_arr) == kTypeNull) return js_mkerr_typed(
    js, JS_ERR_TYPE,
    "Reflect.apply: third argument must be an array-like object"
  );

  if (!is_object_type(args_arr))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Reflect.apply: third argument must be an array-like object");

  ant_arg_list_t list;
  ant_value_t err = Ant_ArgList_FromArrayLike(js, args_arr, &list);
  if (is_err(err)) return err;

  ant_value_t result = sv_vm_call_explicit_this(js->vm, js, target, this_arg, list.args, list.argc);
  Ant_ArgList_Release(&list);
  
  return result;
}

static ant_value_t reflect_get_own_property_descriptor(ant_params_t) {
  ant_value_t target = reflect_target(js, args, nargs, "getOwnPropertyDescriptor");
  if (is_err(target)) return target;
  
  ant_value_t call_args[2] = { target, nargs > 1 ? args[1] : Ant_Value_Undefined };
  return builtin_object_getOwnPropertyDescriptor(js, call_args, 2, Ant_Value_Undefined, call_this, call_func);
}

static ant_value_t reflect_define_property(ant_params_t) {
  ant_value_t target = reflect_target(js, args, nargs, "defineProperty");
  if (is_err(target)) return target;
  return js_define_property(js, target, nargs > 1 ? args[1] : Ant_Value_Undefined, nargs > 2 ? args[2] : Ant_Value_Undefined, true);
}

static ant_value_t reflect_get_prototype_of(ant_params_t) {
  ant_value_t target = reflect_target(js, args, nargs, "getPrototypeOf");
  if (is_err(target)) return target;
  if (is_proxy(target)) return proxy_get_prototype_of(js, target);
  return js_get_proto_demoted(js, target);
}

static ant_value_t reflect_set_prototype_of(ant_params_t) {
  ant_value_t target = reflect_target(js, args, nargs, "setPrototypeOf");
  if (is_err(target)) return target;
  
  ant_value_t proto = nargs > 1 ? args[1] : Ant_Value_Undefined;
  if (vtype(proto) == kTypeBuiltin) {
    proto = js_cfunc_promote(js, proto);
    if (is_err(proto)) return proto;
  }
  if (!is_object_type(proto) && vtype(proto) != kTypeNull)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Object prototype may only be an Object or null");
  if (is_proxy(js_as_obj(target))) {
    ant_value_t result = proxy_set_prototype_of(js, js_as_obj(target), proto);
    return is_err(result) ? result : Ant_Value_FromBool(js_truthy(js, result));
  }
  
  
  return Ant_Value_FromBool(Ant_Object_TrySetPrototype(js, target, proto) == ANT_PROTO_SET_OK);
}

static ant_value_t reflect_is_extensible(ant_params_t) {
  ant_value_t target = reflect_target(js, args, nargs, "isExtensible");
  if (is_err(target)) return target;
  if (is_proxy(js_as_obj(target))) return proxy_is_extensible(js, js_as_obj(target));

  ant_object_t *obj = js_obj_ptr(js_as_obj(target));
  if (!obj) return Ant_Value_False;

  return Ant_Value_FromBool(obj->flags.extensible);
}

static ant_value_t reflect_prevent_extensions(ant_params_t) {
  ant_value_t target = reflect_target(js, args, nargs, "preventExtensions");
  if (is_err(target)) return target;
  if (is_proxy(js_as_obj(target))) return js_proxy_prevent_extensions(js, js_as_obj(target));

  ant_object_t *obj = js_obj_ptr(js_as_obj(target));
  if (!obj) return Ant_Value_False;
  if (!Ant_Array_UnshareValue(js, js_as_obj(target))) return js_mkerr(js, "oom");
  obj->flags.extensible = 0;
  
  return Ant_Value_True;
}

void init_reflect_module(ant_t *js) {
  ant_value_t reflect_obj = Ant_Object_Create(js);
  
  defmethod(js, reflect_obj, "get", 3, Ant_Function_CreateWithArity(reflect_get, 2));
  defmethod(js, reflect_obj, "set", 3, Ant_Function_CreateWithArity(reflect_set, 3));
  defmethod(js, reflect_obj, "has", 3, Ant_Function_CreateWithArity(reflect_has, 2));
  defmethod(js, reflect_obj, "deleteProperty", 14, Ant_Function_CreateWithArity(reflect_delete_property, 2));
  defmethod(js, reflect_obj, "ownKeys", 7, Ant_Function_CreateWithArity(reflect_own_keys, 1));
  defmethod(js, reflect_obj, "construct", 9, Ant_Function_CreateWithArity(reflect_construct, 2));
  defmethod(js, reflect_obj, "apply", 5, Ant_Function_CreateWithArity(reflect_apply, 3));
  defmethod(js, reflect_obj, "getOwnPropertyDescriptor", 24, Ant_Function_CreateWithArity(reflect_get_own_property_descriptor, 2));
  defmethod(js, reflect_obj, "defineProperty", 14, Ant_Function_CreateWithArity(reflect_define_property, 3));
  defmethod(js, reflect_obj, "getPrototypeOf", 14, Ant_Function_CreateWithArity(reflect_get_prototype_of, 1));
  defmethod(js, reflect_obj, "setPrototypeOf", 14, Ant_Function_CreateWithArity(reflect_set_prototype_of, 2));
  defmethod(js, reflect_obj, "isExtensible", 12, Ant_Function_CreateWithArity(reflect_is_extensible, 1));
  defmethod(js, reflect_obj, "preventExtensions", 17, Ant_Function_CreateWithArity(reflect_prevent_extensions, 1));
  
  js_set_tostringtag(js, reflect_obj, js_mkstr(js, "Reflect", 7));
  js_set_global_builtin(js, "Reflect", reflect_obj);
}

ant_value_t js_reflect_construct_array_like(
  ant_t *js, ant_value_t target, ant_value_t args_arr, ant_value_t new_target, bool explicit_new_target
) {
  return reflect_construct_from(js, target, args_arr, new_target, explicit_new_target, NULL, 0);
}

ant_value_t js_reflect_construct_listed(
  ant_t *js, ant_value_t target, ant_value_t new_target, bool explicit_new_target, ant_value_t *args, int argc
) {
  return reflect_construct_from(js, target, Ant_Value_Undefined, new_target, explicit_new_target, args, argc);
}

bool js_is_reflect_construct_builtin(ant_value_t func) {
  return vtype(func) == kTypeBuiltin && js_as_cfunc(func) == reflect_construct;
}
