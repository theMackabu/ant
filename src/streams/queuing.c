#include <string.h>

#include "ant.h"
#include "cfunc.h"
#include "errors.h"
#include "internal.h"
#include "descriptors.h"
#include "streams/queuing.h"

static ant_value_t js_count_size(ant_params_t) {
  return Ant_Value_FromNumber(1);
}

static ant_value_t js_bytelength_size(ant_params_t) {
  if (nargs < 1 || vtype(args[0]) == kTypeUndefined || is_null(args[0]))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Cannot get property 'byteLength' of undefined or null");
  if (!is_object_type(args[0])) return Ant_Value_Undefined;
  
  ant_value_t bl = js_get(js, args[0], "byteLength");
  if (is_err(bl)) return bl;
  if (vtype(bl) == kTypeNumber) return bl;
  
  return Ant_Value_Undefined;
}

static ant_value_t js_qs_get_highwatermark(ant_params_t) {
  ant_value_t s = js_get_slot(call_this, SLOT_DATA);
  if (vtype(s) == kTypeNumber) return s;
  return Ant_Value_Undefined;
}

static ant_value_t js_qs_get_size(ant_params_t) {
  ant_value_t proto = js_get_proto(js, call_this);
  return js_get_slot(proto, SLOT_DATA);
}

static ant_value_t qs_ctor(ant_native_params_t, ant_value_t new_target, ant_value_t proto, const char *name) {
  if (vtype(new_target) == kTypeUndefined)
    return js_mkerr_typed(js, JS_ERR_TYPE, "%s constructor requires 'new'", name);

  if (nargs < 1 || vtype(args[0]) == kTypeUndefined || is_null(args[0]))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Failed to construct '%s': 1 argument required", name);

  if (!is_object_type(args[0]))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Failed to construct '%s': argument is not an object", name);

  ant_value_t hv = js_get(js, args[0], "highWaterMark");
  if (is_err(hv)) return hv;
  if (vtype(hv) == kTypeUndefined)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Failed to construct '%s': member highWaterMark is required", name);

  double hwm = js_to_number(js, hv);

  ant_value_t obj = Ant_Object_CreateBare(js);
  ant_value_t resolved = js_instance_proto_from_new_target(js, proto, new_target);
  
  if (is_object_type(resolved)) js_set_proto_init(obj, resolved);
  js_set_slot(obj, SLOT_DATA, Ant_Value_FromNumber(hwm));

  return obj;
}

static ant_value_t js_count_qs_ctor(ant_params_t) {
  return qs_ctor(js, args, nargs, call_new_target, js->builtins.count_qs_proto, "CountQueuingStrategy");
}

static ant_value_t js_bytelength_qs_ctor(ant_params_t) {
  return qs_ctor(js, args, nargs, call_new_target, js->builtins.bytelength_qs_proto, "ByteLengthQueuingStrategy");
}

static ant_value_t make_size_fn(ant_t *js, ant_cfunc_t cfunc, int length) {
  ant_value_t obj = Ant_Object_CreateBare(js);
  
  js_set_slot(obj, SLOT_CFUNC, js_mkfun_dyn(cfunc));
  js_set_function_name(js, obj, "size", sizeof("size") - 1);
  js_mkprop_fast(js, obj, "length", 6, Ant_Value_FromNumber(length));
  js_set_descriptor(js, obj, "length", 6, 0);
  
  return js_obj_to_func(js, obj);
}

void init_queuing_strategies_module(ant_t *js) {
  ant_value_t g = js_glob(js);

  js->builtins.count_qs_proto = Ant_Object_CreateBare(js);
  js_set_slot_wb(js, js->builtins.count_qs_proto, SLOT_DATA, make_size_fn(js, js_count_size, 0));
  js_set_getter_desc(js, js->builtins.count_qs_proto, "highWaterMark", 13, Ant_Function_Create(js_qs_get_highwatermark), JS_DESC_C);
  js_set_getter_desc(js, js->builtins.count_qs_proto, "size", 4, Ant_Function_Create(js_qs_get_size), JS_DESC_C);
  js_set_tostringtag(js, js->builtins.count_qs_proto, js_mkstr(js, "CountQueuingStrategy", 20));

  ant_value_t cqs_ctor = Ant_Function_CreateIntrinsicConstructor(js, js_count_qs_ctor, js->builtins.count_qs_proto, "CountQueuingStrategy", 1);
  js_set(js, g, "CountQueuingStrategy", cqs_ctor);
  js_set_descriptor(js, g, "CountQueuingStrategy", 20, JS_DESC_W | JS_DESC_C);

  js->builtins.bytelength_qs_proto = Ant_Object_CreateBare(js);
  js_set_slot_wb(js, js->builtins.bytelength_qs_proto, SLOT_DATA, make_size_fn(js, js_bytelength_size, 1));
  js_set_getter_desc(js, js->builtins.bytelength_qs_proto, "highWaterMark", 13, Ant_Function_Create(js_qs_get_highwatermark), JS_DESC_C);
  js_set_getter_desc(js, js->builtins.bytelength_qs_proto, "size", 4, Ant_Function_Create(js_qs_get_size), JS_DESC_C);
  js_set_tostringtag(js, js->builtins.bytelength_qs_proto, js_mkstr(js, "ByteLengthQueuingStrategy", 25));

  ant_value_t blqs_ctor = Ant_Function_CreateIntrinsicConstructor(js, js_bytelength_qs_ctor, js->builtins.bytelength_qs_proto, "ByteLengthQueuingStrategy", 1);
  js_set(js, g, "ByteLengthQueuingStrategy", blqs_ctor);
  js_set_descriptor(js, g, "ByteLengthQueuingStrategy", 25, JS_DESC_W | JS_DESC_C);
}
