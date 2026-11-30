#ifdef ANT_HAVE_TEMPORAL
#include "temporal_internal.h"
#include "cfunc.h"

#ifdef ANT_HAVE_INTL
#include "modules/intl.h"

static const char *temporal_type_name(uint32_t tag) {
  switch (tag) {
#define TEMPORAL_TYPE(id, name) case TEMPORAL_##id##_TAG: return name;
#include "temporal/types.h"
    default: return "";
  }
}

static ant_value_t temporal_to_locale_string(ant_params_t) {
  uint32_t tag = (uint32_t)Ant_Value_AsNumberUnchecked(js_func_data(call_func));
  if (!is_object_type(call_this) || !js_get_native(call_this, tag)) return js_mkerr_typed(
    js, JS_ERR_TYPE, "Temporal.%s.prototype.toLocaleString called on incompatible receiver", temporal_type_name(tag)
  );

  ant_value_t locales = nargs > 0 ? args[0] : Ant_Value_Undefined;
  ant_value_t options = nargs > 1 ? args[1] : Ant_Value_Undefined;
  if (tag == TEMPORAL_DURATION_TAG) return Ant_Intl_DurationToLocaleString(js, call_this, locales, options);
  return Ant_Intl_TemporalToLocaleString(js, call_this, locales, options);
}
#endif

void temporal_define_to_locale_string(ant_t *js, ant_value_t proto, uint32_t tag, ant_cfunc_t to_string) {
#ifdef ANT_HAVE_INTL
  ant_value_t method = Ant_Function_CreateWithData(js, temporal_to_locale_string, "toLocaleString", 0, Ant_Value_FromNumber(tag));
  defmethod(js, proto, "toLocaleString", 14, method);
#else
  TEMPORAL_METHOD(js, proto, "toLocaleString", to_string, 0);
#endif
}
#endif
