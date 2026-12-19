#include "json_internal.h"

void init_json_module(ant_t *js) {
  ant_value_t json_obj = Ant_Object_Create(js);
  
  defmethod(js, json_obj, "parse", 5, Ant_Function_CreateWithArity(js_json_parse, 2));
  defmethod(js, json_obj, "stringify", 9, Ant_Function_CreateWithArity(js_json_stringify, 3));
  defmethod(js, json_obj, "rawJSON", 7, Ant_Function_CreateWithArity(js_json_raw_json, 1));
  defmethod(js, json_obj, "isRawJSON", 9, Ant_Function_CreateWithArity(js_json_is_raw_json, 1));
  
  js_set_tostringtag(js, json_obj, js_mkstr(js, "JSON", 4));
  js_set_global_builtin(js, "JSON", json_obj);
}
