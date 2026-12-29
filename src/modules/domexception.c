#include <string.h>

#include "ant.h"
#include "cfunc.h"
#include "common.h"
#include "gc/roots.h"
#include "errors.h"
#include "internal.h"
#include "modules/domexception.h"

static const struct { const char *name; int code; } domex_codes[] = {
  { "IndexSizeError",             1  },
  { "HierarchyRequestError",      3  },
  { "WrongDocumentError",         4  },
  { "InvalidCharacterError",      5  },
  { "NoModificationAllowedError", 7  },
  { "NotFoundError",              8  },
  { "NotSupportedError",          9  },
  { "InUseAttributeError",        10 },
  { "InvalidStateError",          11 },
  { "SyntaxError",                12 },
  { "InvalidModificationError",   13 },
  { "NamespaceError",             14 },
  { "InvalidAccessError",         15 },
  { "TypeMismatchError",          17 },
  { "SecurityError",              18 },
  { "NetworkError",               19 },
  { "AbortError",                 20 },
  { "URLMismatchError",           21 },
  { "QuotaExceededError",         22 },
  { "TimeoutError",               23 },
  { "InvalidNodeTypeError",       24 },
  { "DataCloneError",             25 },
};

static const struct { const char *prop; int code; } domex_constants[] = {
  { "INDEX_SIZE_ERR",              1  },
  { "DOMSTRING_SIZE_ERR",          2  },
  { "HIERARCHY_REQUEST_ERR",       3  },
  { "WRONG_DOCUMENT_ERR",          4  },
  { "INVALID_CHARACTER_ERR",       5  },
  { "NO_DATA_ALLOWED_ERR",         6  },
  { "NO_MODIFICATION_ALLOWED_ERR", 7  },
  { "NOT_FOUND_ERR",               8  },
  { "NOT_SUPPORTED_ERR",           9  },
  { "INUSE_ATTRIBUTE_ERR",         10 },
  { "INVALID_STATE_ERR",           11 },
  { "SYNTAX_ERR",                  12 },
  { "INVALID_MODIFICATION_ERR",    13 },
  { "NAMESPACE_ERR",               14 },
  { "INVALID_ACCESS_ERR",          15 },
  { "VALIDATION_ERR",              16 },
  { "TYPE_MISMATCH_ERR",           17 },
  { "SECURITY_ERR",                18 },
  { "NETWORK_ERR",                 19 },
  { "ABORT_ERR",                   20 },
  { "URL_MISMATCH_ERR",            21 },
  { "QUOTA_EXCEEDED_ERR",          22 },
  { "TIMEOUT_ERR",                 23 },
  { "INVALID_NODE_TYPE_ERR",       24 },
  { "DATA_CLONE_ERR",              25 },
};

#define DOMEX_CONSTANTS_LEN (sizeof(domex_constants) / sizeof(domex_constants[0]))

static int name_to_code(const char *name) {
  if (!name) return 0;
  for (size_t i = 0; i < sizeof(domex_codes) / sizeof(domex_codes[0]); i++) {
    if (strcmp(name, domex_codes[i].name) == 0) return domex_codes[i].code;
  }
  return 0;
}

static void set_constants(ant_t *js, ant_value_t obj) {
  for (size_t i = 0; i < DOMEX_CONSTANTS_LEN; i++) mkprop_exact_attrs(
    js, obj, js_mkstr(js, domex_constants[i].prop, strlen(domex_constants[i].prop)),
    Ant_Value_FromNumber(domex_constants[i].code), ANT_PROP_ATTR_ENUMERABLE
  );
}

static void domexception_init(ant_t *js, ant_value_t obj, ant_value_t message, ant_value_t name) {
  js_reserve_slots(obj, 5);
  js_set(js, obj, "message", message);
  js_set(js, obj, "name", name);
  js_set(js, obj, "code", Ant_Value_FromNumber(name_to_code(js_getstr(js, name, NULL))));
  js_set_slot(obj, SLOT_BRAND, Ant_Value_FromNumber(BRAND_DOMEXCEPTION));
  js_set_slot(obj, SLOT_ERROR_BRAND, Ant_Value_True);
}

// new DOMException(message?, name?)
static ant_value_t domexception_ctor(ant_params_t) {
  if (vtype(call_new_target) == kTypeUndefined)
    return js_mkerr_typed(js, JS_ERR_TYPE, "DOMException constructor requires 'new'");

  GC_ROOT_SCOPE(mark, js);
  ant_value_t message = nargs > 0 && !is_undefined(args[0]) ? js_tostring_val(js, args[0]) : js_mkstr(js, "", 0);
  if (is_err(message)) return message;
  GC_ROOT_PIN(js, message);

  ant_value_t name = nargs > 1 && vtype(args[1]) == kTypeString ? args[1] : Ant_String_FromLiteral(js, "Error");
  GC_ROOT_PIN(js, name);
  domexception_init(js, call_this, message, name);
  js_capture_stack_above(js, call_func, call_this, call_new_target);
  
  return Ant_Value_Undefined;
}

ant_value_t Ant_DOMException_Create(ant_t *js, ant_value_t message, ant_value_t name, ant_value_t stack) {
  GC_ROOT_SCOPE(mark, js);
  if (vtype(message) != kTypeString) message = js_mkstr(js, "", 0);
  
  GC_ROOT_PIN(js, message);
  if (vtype(name) != kTypeString) name = Ant_String_FromLiteral(js, "Error");
  
  GC_ROOT_PIN(js, name);
  GC_ROOT_PIN(js, stack);

  ant_value_t obj = Ant_Object_CreateBare(js);
  GC_ROOT_PIN(js, obj);
  if (is_object_type(js->builtins.domexception_proto)) js_set_proto_init(obj, js->builtins.domexception_proto);

  domexception_init(js, obj, message, name);
  if (vtype(stack) == kTypeString) js_error_define_stack(js, obj, Ant_Value_Undefined, stack);
  
  return obj;
}

ant_value_t make_dom_exception(ant_t *js, const char *message, const char *name) {
  GC_ROOT_SCOPE(mark, js);
  ant_value_t text = js_mkstr(js, message, strlen(message));
  GC_ROOT_PIN(js, text);
  return Ant_DOMException_Create(js, text, js_mkstr(js, name, strlen(name)), Ant_Value_Undefined);
}

void init_domexception_module(ant_t *js) {
  ant_value_t proto = Ant_Object_CreateBare(js);
  js->builtins.domexception_proto = proto;

  ant_value_t error_proto = js->builtins.error_protos[JS_ERR_GENERIC];
  if (vtype(error_proto) != kTypeUndefined) js_set_proto_init(proto, error_proto);

  js_set(js, proto, "name",    js_mkstr(js, "Error", 5));
  js_set(js, proto, "message", js_mkstr(js, "",      0));
  js_set(js, proto, "code",    Ant_Value_FromNumber(0));
  
  js_set_tostringtag(js, proto, js_mkstr(js, "DOMException", 12));
  set_constants(js, proto);

  ant_value_t fn = Ant_Function_CreateIntrinsicConstructor(js, domexception_ctor, proto, "DOMException", 0);
  set_constants(js, fn);
  js_set_global_builtin(js, "DOMException", fn);
}
