#ifdef JIT_FORWARD
JIT_FORWARD(
  put_global,
  (sv_vm_t *vm, ant_t *js, ant_value_t val, const char *str, uint32_t len, int is_strict),
  sv_global_put(js, str, len, val, is_strict != 0)
)
JIT_FORWARD(
  put_private,
  (sv_vm_t *vm, ant_t *js, ant_value_t obj, ant_value_t val, ant_value_t token),
  sv_private_put_value(vm, js, obj, val, token)
)
JIT_FORWARD(
  def_private,
  (sv_vm_t *vm, ant_t *js, ant_value_t obj, ant_value_t token, ant_value_t val, int32_t kind),
  sv_private_define(js, obj, token, val, (uint8_t)kind)
)
JIT_FORWARD(
  get_private,
  (sv_vm_t *vm, ant_t *js, ant_value_t obj, ant_value_t token),
  sv_private_get_value(vm, js, obj, token, false)
)
JIT_FORWARD(
  get_private_opt,
  (sv_vm_t *vm, ant_t *js, ant_value_t obj, ant_value_t token),
  sv_private_get_value(vm, js, obj, token, true)
)
JIT_FORWARD(
  has_private,
  (sv_vm_t *vm, ant_t *js, ant_value_t obj, ant_value_t token),
  is_object_type(obj)
    ? Ant_Value_FromBool(sv_private_find_entry(obj, token) != NULL)
    : js_mkerr_typed(js, JS_ERR_TYPE, "Right operand of private brand check must be an object")
)
JIT_FORWARD(
  to_numeric,
  (sv_vm_t *vm, ant_t *js, ant_value_t v),
  js_to_numeric(js, v)
)
JIT_FORWARD(
  neg,
  (sv_vm_t *vm, ant_t *js, ant_value_t v),
  sv_negate_value(js, v)
)
JIT_FORWARD(
  inc,
  (sv_vm_t *vm, ant_t *js, ant_value_t v),
  sv_update_value(js, v, true)
)
JIT_FORWARD(
  dec,
  (sv_vm_t *vm, ant_t *js, ant_value_t v),
  sv_update_value(js, v, false)
)
#undef JIT_FORWARD
#endif
