#pragma once

#include "ant.h"
#include "async.h"
#include "utf8.h"
#include "arrays.h"
#include "property.h"
#include "protectors.h"
#include "silver/vm.h"
#include "silver/engine.h"
#include "modules/buffer.h"
#include "modules/collections.h"
#include "modules/generator.h"
#include "modules/iterator.h"

enum: uint8_t {
  SV_ITER_GENERIC,
  SV_ITER_ARRAY,
  SV_ITER_MAP,
  SV_ITER_SET,
  SV_ITER_STRING,
  SV_ITER_DONE,
  SV_ITER_ASYNC,
  SV_ITER_ASYNC_STEP,
  SV_ITER_ARRAY_EXHAUSTED,
  SV_ITER_TYPED_ARRAY,
};

static constexpr int SV_AITER_KIND_MASK = 15;
static constexpr int SV_AITER_WRAPPED = 16;
static constexpr int SV_AITER_DEFERRED = 32;

static inline ant_value_t sv_op_for_in(sv_vm_t *vm, ant_t *js) {
  ant_value_t *state = &vm->stack[vm->sp - 1];
  ant_value_t result = js_for_in_start(js, state[0], state);
  if (!is_err(result)) vm->sp += 3;
  return result;
}

static inline ant_value_t sv_for_in_next(ant_t *js, ant_value_t *state) {
  const ant_object_t *keys = (const ant_object_t *)vptr(state[3]);
  uint32_t index = (uint32_t)Ant_Value_AsNumberUnchecked(state[2]);

  if (index >= keys->u.array.len) {
    state[0] = Ant_Value_Undefined;
    state[3] = Ant_Value_True;
    return Ant_Value_Undefined;
  }

  if (__builtin_expect((uint32_t)vdata(state[1]) != js->ic.epoch, 0)) return js_for_in_next_checked(js, state);
  state[0] = keys->u.array.data[index];
  state[2] = Ant_Value_FromNumber((double)(index + 1));
  state[3] = Ant_Value_False;
  
  return Ant_Value_Undefined;
}

static inline ant_value_t sv_op_for_in_next(sv_vm_t *vm, ant_t *js) {
  return sv_for_in_next(js, &vm->stack[vm->sp - 4]);
}

static inline bool sv_iter_has_own(ant_t *js, ant_value_t obj, const char *interned) {
  if (!is_object_type(obj)) return false;
  const ant_object_t *ptr = js_obj_ptr(js_as_obj(obj));
  return ptr->shape && !ant_shape_is_empty(ptr->shape) && ant_shape_lookup_interned(ptr->shape, interned) >= 0;
}

static inline bool sv_iter_native_collection(ant_t *js, ant_value_t iterable) {
  if (vtype(iterable) != kTypeObject) return false;
  const ant_object_t *ptr = js_obj_ptr(iterable);
  ant_value_t proto = ptr->type_tag == kTypeSet ? js->builtins.set_proto
    : ptr->type_tag == kTypeMap ? js->builtins.map_proto : Ant_Value_Undefined;

  return
    !is_undefined(proto) && ptr->shape && ant_shape_is_empty(ptr->shape) &&
    ant_shape_proto(ptr->shape) == proto && ant_protector_intact(js, ANT_PROTECTOR_COLLECTION_ITERATION);
}

static inline bool sv_iter_close_skippable(ant_t *js, const ant_value_t *state, int tag) {
  if (tag == SV_ITER_DONE) return true;
  if (tag == SV_ITER_GENERIC || !ant_protector_intact(js, ANT_PROTECTOR_ITERATOR_RETURN)) return false;
  if (tag != SV_ITER_MAP && tag != SV_ITER_SET) return true;

  ant_value_t proto = tag == SV_ITER_MAP ? js->builtins.map_iter_proto : js->builtins.set_iter_proto;
  return js_get_proto(js, state[0]) == proto && !sv_iter_has_own(js, state[0], js->intern.ret);
}

static inline bool sv_is_map_iter(
  ant_t *js, ant_value_t obj,
  map_iterator_state_t **out_state,
  iter_type_t *out_type
) {
  if (vtype(obj) != kTypeObject || !ant_protector_intact(js, ANT_PROTECTOR_COLLECTION_ITERATION)) return false;

  if (
    !js->builtins.map_iter_proto ||
    js_get_proto(js, obj) != js->builtins.map_iter_proto
  ) return false;

  map_iterator_state_t *st = get_map_iter_state(obj);
  if (!st || sv_iter_has_own(js, obj, js->intern.next)) return false;

  *out_state = st;
  *out_type = st->type;

  return true;
}

static inline bool sv_is_set_iter(
  ant_t *js, ant_value_t obj,
  set_iterator_state_t **out_state,
  iter_type_t *out_type
) {
  if (vtype(obj) != kTypeObject || !ant_protector_intact(js, ANT_PROTECTOR_COLLECTION_ITERATION)) return false;

  if (
    !js->builtins.set_iter_proto ||
    js_get_proto(js, obj) != js->builtins.set_iter_proto
  ) return false;

  set_iterator_state_t *st = get_set_iter_state(obj);
  if (!st || sv_iter_has_own(js, obj, js->intern.next)) return false;

  *out_state = st;
  *out_type = st->type;

  return true;
}

static inline const char *sv_iterable_kind_name(ant_value_t value) {
  uint8_t t = vtype(value);
  if (t == kTypeUndefined) return "undefined";
  if (t == kTypeNull) return "null";
  return is_object_type(value) ? "object" : typestr(t);
}

ant_value_t sv_iter_open(sv_vm_t *vm, ant_t *js, ant_value_t iterable, ant_value_t *out, bool for_await);

static inline ant_value_t sv_op_for_of(sv_vm_t *vm, ant_t *js) {
  ant_value_t iterable = vm->stack[--vm->sp];
  ant_value_t out[3];
  
  ant_value_t status = sv_iter_open(vm, js, iterable, out, false);
  if (is_err(status)) return status;
  
  vm->stack[vm->sp++] = out[0];
  vm->stack[vm->sp++] = out[1];
  vm->stack[vm->sp++] = out[2];
  
  return status;
}

static inline bool sv_array_lacks_async_iterator(ant_t *js, ant_value_t arr) {
  if (!ant_protector_intact(js, ANT_PROTECTOR_ARRAY_ASYNC_ITERATION) || vtype(arr) != kTypeArray) return false;
  ant_object_t *ptr = js_obj_ptr(arr);
  ant_object_t *array_proto = js_obj_ptr(js->sym.array_proto);
  return ptr && array_proto && ant_object_proto(ptr) == js->sym.array_proto && ant_object_proto(array_proto) == js->sym.object_proto;
}

static inline bool sv_iter_result_is_object(ant_value_t value) {
  return is_object_type(value) || vtype(value) == kTypeBuiltin;
}

static inline ant_value_t sv_op_for_await_of(sv_vm_t *vm, ant_t *js) {
  ant_value_t iterable = vm->stack[--vm->sp];
  ant_value_t iter_fn = Ant_Value_Undefined;

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, iterable);

  if (!sv_array_lacks_async_iterator(js, iterable)) {
    iter_fn = js_get_sym(js, iterable, js->sym.asyncIterator_sym);
    GC_ROOT_PIN(js, iter_fn);
  }

  if (is_err(iter_fn)) {
    GC_ROOT_RESTORE(js, root_mark);
    return iter_fn;
  }

  bool nullish = vtype(iter_fn) == kTypeUndefined || vtype(iter_fn) == kTypeNull;
  if (!nullish && !is_callable(iter_fn)) {
    GC_ROOT_RESTORE(js, root_mark);
    return js_mkerr_typed(js, JS_ERR_TYPE, "Symbol.asyncIterator is not a function");
  }

  if (nullish) {
    ant_value_t out[3];
    ant_value_t status = sv_iter_open(vm, js, iterable, out, true);
    GC_ROOT_RESTORE(js, root_mark);
    if (is_err(status)) return status;

    vm->stack[vm->sp++] = out[0];
    vm->stack[vm->sp++] = out[1];
    vm->stack[vm->sp++] = out[2];
    return Ant_Value_FromNumber(0);
  }

  ant_value_t iterator = sv_vm_call(vm, js, iter_fn, iterable, NULL, 0, NULL, Ant_Value_Undefined);
  if (is_err(iterator)) {
    GC_ROOT_RESTORE(js, root_mark);
    return iterator;
  }
  GC_ROOT_PIN(js, iterator);

  if (!sv_iter_result_is_object(iterator)) {
    GC_ROOT_RESTORE(js, root_mark);
    return js_mkerr_typed(js, JS_ERR_TYPE, "Result of the Symbol.asyncIterator method is not an object");
  }

  ant_value_t next_method = js_getprop_fallback(js, iterator, "next");
  if (is_err(next_method)) {
    GC_ROOT_RESTORE(js, root_mark);
    return next_method;
  }

  GC_ROOT_PIN(js, next_method);
  vm->stack[vm->sp++] = iterator;
  vm->stack[vm->sp++] = next_method;
  vm->stack[vm->sp++] = Ant_Value_FromNumber(SV_ITER_ASYNC);
  GC_ROOT_RESTORE(js, root_mark);
  return Ant_Value_FromNumber(0);
}

static inline ant_value_t sv_iter_result_get_named(
  ant_t *js,
  ant_value_t result,
  const char *interned,
  const char *key,
  ant_offset_t key_len
) {
  ant_object_t *ptr = is_object_type(result) 
    ? js_obj_ptr(js_as_obj(result)) 
    : NULL;
    
  ant_value_t out = Ant_Value_Undefined;
  bool should_fallback = false;

  if (interned && sv_try_get_shape_data_prop(js, ptr, interned, &out, &should_fallback)) return out;
  return js_getprop_fallback_len(js, result, key, (size_t)key_len);
}

static inline bool sv_iter_done_truthy(ant_t *js, ant_value_t done) {
  return done == Ant_Value_True || (done != Ant_Value_False && js_truthy(js, done));
}

static inline void sv_iter_result_unpack_obj(
  ant_t *js, ant_value_t result, ant_object_t *ptr,
  ant_value_t *out_done, ant_value_t *out_value, bool value_if_done
) {
  bool should_fallback = false;
  *out_value = Ant_Value_Undefined;

  bool shaped = js->intern.done && sv_try_get_shape_data_prop(js, ptr, js->intern.done, out_done, &should_fallback);
  if (shaped) {
    if (!value_if_done && sv_iter_done_truthy(js, *out_done)) return;
    if (js->intern.value && sv_try_get_shape_data_prop(js, ptr, js->intern.value, out_value, &should_fallback)) return;
  }

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, result);

  if (!shaped) {
    *out_done = js_getprop_fallback_len(js, result, "done", 4);
    if (is_err(*out_done) || (!value_if_done && sv_iter_done_truthy(js, *out_done))) {
      GC_ROOT_RESTORE(js, root_mark);
      return;
    }
  }

  GC_ROOT_PIN(js, *out_done);
  *out_value = js_getprop_fallback_len(js, result, "value", 5);
  GC_ROOT_RESTORE(js, root_mark);
}

static inline void sv_iter_result_unpack(
  ant_t *js, ant_value_t result,
  ant_value_t *out_done, ant_value_t *out_value, bool value_if_done
) {
  ant_object_t *ptr = is_object_type(result) ? js_obj_ptr(js_as_obj(result)) : NULL;
  sv_iter_result_unpack_obj(js, result, ptr, out_done, out_value, value_if_done);
}

static inline ant_value_t sv_iter_step_generic(
  sv_vm_t *vm, ant_t *js, ant_value_t iterator, ant_value_t next_method,
  ant_value_t *out_value, bool *out_done, bool value_if_done
) {
  if (!is_callable(next_method))
    return js_mkerr_typed(js, JS_ERR_TYPE, "iterator.next is not a function");
  
  if (vtype(iterator) == kTypeGenerator && js_generator_can_resume_sync(iterator, next_method, SV_RESUME_NEXT)) {
    *out_value = js_generator_resume_sync(js, iterator, Ant_Value_Undefined, SV_RESUME_NEXT, out_done);
    return is_err(*out_value) ? *out_value : Ant_Value_FromNumber(0);
  }
  
  ant_value_t result = sv_vm_call(vm, js, next_method, iterator, NULL, 0, NULL, Ant_Value_Undefined);
  if (is_err(result)) return result;
  
  if (!sv_iter_result_is_object(result))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Iterator result is not an object");

  ant_value_t done = Ant_Value_Undefined;
  sv_iter_result_unpack(js, result, &done, out_value, value_if_done);

  if (is_err(done)) return done;
  if (is_err(*out_value)) return *out_value;
  *out_done = sv_iter_done_truthy(js, done);

  return Ant_Value_FromNumber(0);
}

static inline bool sv_iter_array_dense_read(ant_value_t source, int idx, ant_value_t *out) {
  const ant_object_t *array = (const ant_object_t *)vptr(source);
  return ant_object_is_array(array) && array_dense_read(array, (ant_offset_t)idx, out);
}

static inline ant_value_t sv_iter_advance_values(
  sv_vm_t *vm, ant_t *js, ant_value_t *state,
  ant_value_t *out_value, bool *out_done, bool value_if_done
) {
  ant_value_t source = state[0];
  ant_value_t cursor = state[1];
  ant_value_t tag_val = state[2];
  int tag = vtype(tag_val) == kTypeNumber ? (int)Ant_Value_AsNumberUnchecked(tag_val) : SV_ITER_DONE;

  *out_value = Ant_Value_Undefined;
  *out_done = true;

  switch (tag) {
  case SV_ITER_ARRAY: {
    int idx = (int)Ant_Value_AsNumberUnchecked(cursor);
    ant_value_t value;

    if (!sv_iter_array_dense_read(source, idx, &value)) {
      if (idx >= (int)js_arr_len(js, source)) return Ant_Value_FromNumber(0);
      value = js_arr_get(js, source, (ant_offset_t)idx);
      if (is_err(value)) return value;
    }

    *out_value = value;
    *out_done = false;
    return Ant_Value_FromNumber(idx + 1);
  }

  case SV_ITER_TYPED_ARRAY: {
    size_t idx = (size_t)Ant_Value_AsNumberUnchecked(cursor);
    ant_value_t status = js_typedarray_iterator_read(js, buffer_get_typedarray_data(source), idx, out_value, out_done);
    return is_err(status) ? status : Ant_Value_FromNumber((double)idx + 1);
  }

  case SV_ITER_MAP: {
    map_iterator_state_t *st = collections_iter_from_slot(cursor);
    map_entry_t *entry = map_iter_take(st);
    if (!entry) return cursor;
    *out_value = map_iter_value(js, st, entry);
    *out_done = false;
    return cursor;
  }

  case SV_ITER_SET: {
    set_iterator_state_t *st = collections_iter_from_slot(cursor);
    set_entry_t *entry = set_iter_take(st);
    if (!entry) return cursor;
    *out_value = set_iter_value(js, st, entry);
    *out_done = false;
    return cursor;
  }

  case SV_ITER_STRING: {
    int idx = (int)Ant_Value_AsNumberUnchecked(cursor);
    ant_offset_t slen = str_len_fast(js, source);
    if (idx >= (int)slen) return Ant_Value_FromNumber(0);

    ant_offset_t off = vstr(js, source, NULL);
    unsigned char lead = *(const unsigned char *)(uintptr_t)(off + idx);
    if (lead < 0x80) {
      *out_value = js_string_from_utf16_code_unit(js, lead);
      *out_done = false;
      return Ant_Value_FromNumber(idx + 1);
    }

    ant_offset_t cb_len = (ant_offset_t)utf8_char_len_at(
      (const char *)(uintptr_t)off, (size_t)slen, (size_t)idx);
    
    *out_value = js_mkstr(js, (const void *)(uintptr_t)(off + idx), cb_len);
    *out_done = false;
    
    return Ant_Value_FromNumber(idx + (int)cb_len);
  }

  case SV_ITER_GENERIC: {
    ant_value_t status = sv_iter_step_generic(vm, js, source, cursor, out_value, out_done, value_if_done);
    return is_err(status) ? status : cursor;
  }

  default:
    return cursor;
  }
}

static inline ant_value_t sv_iter_advance(
  sv_vm_t *vm, ant_t *js, ant_value_t *out_value, bool *out_done
) {
  ant_value_t state[3] = {
    vm->stack[vm->sp - 3],
    vm->stack[vm->sp - 2],
    vm->stack[vm->sp - 1],
  };

  ant_value_t cursor = sv_iter_advance_values(vm, js, state, out_value, out_done, false);
  if (is_err(cursor) || *out_done) {
    vm->stack[vm->sp - 1] = Ant_Value_FromNumber(SV_ITER_DONE);
    return cursor;
  }

  vm->stack[vm->sp - 2] = cursor;
  return Ant_Value_FromNumber(0);
}

static inline ant_value_t sv_op_iter_next(sv_vm_t *vm, ant_t *js) {
  ant_value_t value;
  bool done = false;

  ant_value_t status = sv_iter_advance(vm, js, &value, &done);
  if (is_err(status)) return status;
  vm->stack[vm->sp++] = value;
  vm->stack[vm->sp++] = done ? Ant_Value_True : Ant_Value_False;

  return Ant_Value_FromNumber(0);
}

ant_value_t sv_iter_close(
  sv_vm_t *vm, ant_t *js, ant_value_t iterator, bool suppress_error
);

static inline ant_value_t sv_iter_record_iterator(ant_t *js, const ant_value_t *state) {
  int tag = vtype(state[2]) == kTypeNumber ? (int)Ant_Value_AsNumberUnchecked(state[2]) : SV_ITER_DONE;
  switch (tag) {
    case SV_ITER_GENERIC:
    case SV_ITER_MAP:
    case SV_ITER_SET:
      return state[0];
    case SV_ITER_ARRAY:
    case SV_ITER_TYPED_ARRAY:
      return js_array_iterator_at(js, state[0], (uint32_t)Ant_Value_AsNumberUnchecked(state[1]));
    case SV_ITER_ARRAY_EXHAUSTED: {
      ant_value_t empty = Ant_Array_Create(js);
      return is_err(empty) ? empty : js_array_iterator_at(js, empty, 0);
    }
    case SV_ITER_STRING:
      return js_string_iterator_at(js, state[0], (uint32_t)Ant_Value_AsNumberUnchecked(state[1]));
    default:
      return Ant_Value_Undefined;
  }
}

static inline ant_value_t sv_iter_close_record(
  sv_vm_t *vm, ant_t *js, const ant_value_t *state, bool suppress_error
) {
  if (vtype(state[2]) != kTypeNumber) return Ant_Value_Undefined;
  int tag = (int)Ant_Value_AsNumberUnchecked(state[2]);

  if (tag == SV_ITER_GENERIC) return sv_iter_close(vm, js, state[0], suppress_error);
  if (sv_iter_close_skippable(js, state, tag)) return Ant_Value_Undefined;

  ant_value_t iterator = sv_iter_record_iterator(js, state);
  if (is_err(iterator)) {
    if (!suppress_error) return iterator;
    js_take_thrown(js, iterator);
    return Ant_Value_Undefined;
  }

  return sv_iter_close(vm, js, iterator, suppress_error);
}

static inline ant_value_t sv_op_iter_close(sv_vm_t *vm, ant_t *js, bool suppress_error) {
  ant_value_t state[3] = {
    vm->stack[vm->sp - 3],
    vm->stack[vm->sp - 2],
    vm->stack[vm->sp - 1],
  };

  ant_value_t result = sv_iter_close_record(vm, js, state, suppress_error);
  vm->sp -= 3;
  
  return result;
}

static ant_value_t sv_aiter_wrap_result(ant_params_t) {
  ant_value_t value = nargs > 0 ? args[0] : Ant_Value_Undefined;
  return Ant_Iterator_CreateResult(js, value, js_get_slot(call_func, SLOT_DATA) == Ant_Value_True);
}

static ant_value_t sv_aiter_wrap_rejected(ant_params_t) {
  ant_value_t record = js_get_slot(call_func, SLOT_DATA);
  ant_value_t reason = nargs > 0 ? args[0] : Ant_Value_Undefined;

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, reason);

  ant_value_t state[3] = {
    js_get_slot(record, SLOT_DATA),
    js_get_slot(record, SLOT_AUX),
    js_get_slot(record, SLOT_ITER_STATE),
  };

  ant_value_t closed = sv_iter_close_record(js->vm, js, state, true);
  GC_ROOT_RESTORE(js, root_mark);

  if (is_err(closed) && js_terminating_error(js, closed)) return closed;
  return js_throw(js, reason);
}

static ant_value_t sv_aiter_wrap(ant_t *js, ant_value_t promise, bool done, const ant_value_t *close) {
  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, promise);

  ant_value_t on_rejected = Ant_Value_Undefined;
  if (close) {
    GC_ROOT_SAVE(record_mark, js);
    ant_value_t record = Ant_Object_CreateBare(js);
    GC_ROOT_PIN(js, record);
    js_set_slot_wb(js, record, SLOT_DATA, close[0]);
    js_set_slot_wb(js, record, SLOT_AUX, close[1]);
    js_set_slot_wb(js, record, SLOT_ITER_STATE, close[2]);
    on_rejected = js_heavy_mkfun(js, sv_aiter_wrap_rejected, record);
    GC_ROOT_RESTORE(js, record_mark);
  }
  GC_ROOT_PIN(js, on_rejected);

  ant_value_t wrap = js_heavy_mkfun(js, sv_aiter_wrap_result, mkval(kTypeBool, done));
  GC_ROOT_PIN(js, wrap);
  ant_value_t wrapped = is_err(wrap) ? wrap : js_promise_react(js, promise, wrap, on_rejected);

  GC_ROOT_RESTORE(js, root_mark);
  return wrapped;
}

static ant_value_t sv_aiter_close_absent(ant_t *js) {
  ant_value_t promise = js_mkpromise(js);
  if (is_err(promise)) return promise;

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, promise);
  ant_value_t result = Ant_Iterator_CreateResult(js, Ant_Value_Undefined, true);
  GC_ROOT_PIN(js, result);
  js_resolve_promise(js, promise, result);
  GC_ROOT_RESTORE(js, root_mark);

  return promise;
}

static ant_value_t sv_aiter_rejected(sv_vm_t *vm, ant_t *js, ant_value_t error, const ant_value_t *close) {
  if (js_terminating_error(js, error)) return error;
  GC_ROOT_SAVE(root_mark, js);
  ant_value_t reason = js_take_thrown(js, error);
  GC_ROOT_PIN(js, reason);

  if (close) {
    ant_value_t closed = sv_iter_close_record(vm, js, close, true);
    if (js_terminating_error(js, closed)) {
      GC_ROOT_RESTORE(js, root_mark);
      return closed;
    }
  }

  ant_value_t promise = js_mkpromise(js);
  if (!is_err(promise)) js_reject_promise(js, promise, reason);
  GC_ROOT_RESTORE(js, root_mark);
  return promise;
}

static inline __attribute__((noinline)) ant_value_t sv_aiter_close_sync(sv_vm_t *vm, ant_t *js, const ant_value_t *state) {
  int tag = (int)Ant_Value_AsNumberUnchecked(state[2]);
  if (tag == SV_ITER_DONE) return SV_AITER_CLOSE_SKIP;
  if (sv_iter_close_skippable(js, state, tag)) return sv_aiter_close_absent(js);

  ant_value_t iterator = sv_iter_record_iterator(js, state);
  if (is_err(iterator)) return iterator;

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, iterator);

  ant_value_t result = js_getprop_fallback(js, iterator, "return");
  GC_ROOT_PIN(js, result);
  int return_type = vtype(result);

  if (is_err(result) || return_type == kTypeUndefined || return_type == kTypeNull) {
    GC_ROOT_RESTORE(js, root_mark);
    return is_err(result) ? result : sv_aiter_close_absent(js);
  }

  result = is_callable(result)
    ? sv_vm_call(vm, js, result, iterator, NULL, 0, NULL, Ant_Value_Undefined)
    : js_mkerr_typed(js, JS_ERR_TYPE, "iterator.return is not a function");
  if (!is_err(result) && !sv_iter_result_is_object(result))
    result = js_mkerr_typed(js, JS_ERR_TYPE, "Iterator result is not an object");

  ant_value_t done = is_err(result) ? result : js_getprop_fallback(js, result, "done");
  GC_ROOT_PIN(js, done);
  ant_value_t value = is_err(done) ? done : js_getprop_fallback(js, result, "value");
  GC_ROOT_PIN(js, value);
  if (!is_err(value)) value = js_promise_assimilate_awaitable(js, value);
  GC_ROOT_PIN(js, value);
  if (!is_err(value)) value = sv_aiter_wrap(js, value, js_truthy(js, done), NULL);

  GC_ROOT_RESTORE(js, root_mark);
  return value;
}

static inline ant_value_t sv_op_iter_close_async(sv_vm_t *vm, ant_t *js) {
  ant_value_t result = SV_AITER_CLOSE_SKIP;
  ant_value_t state[3] = {
    vm->stack[vm->sp - 3],
    vm->stack[vm->sp - 2],
    vm->stack[vm->sp - 1],
  };

  int flags = (int)Ant_Value_AsNumberUnchecked(state[2]);
  int tag = flags & SV_AITER_KIND_MASK;
  state[2] = Ant_Value_FromNumber(tag);
  vm->sp -= 3;

  if (flags & SV_AITER_WRAPPED) {
    vm->stack[vm->sp++] = result;
    return Ant_Value_FromNumber(0);
  }

  if (tag == SV_ITER_ASYNC) {
    ant_value_t return_fn = js_getprop_fallback(js, state[0], "return");
    if (is_err(return_fn)) return return_fn;

    int return_type = vtype(return_fn);
    if (return_type != kTypeUndefined && return_type != kTypeNull) {
      if (!is_callable(return_fn)) return js_mkerr_typed(js, JS_ERR_TYPE, "iterator.return is not a function");
      result = sv_vm_call(vm, js, return_fn, state[0], NULL, 0, NULL, Ant_Value_Undefined);
      if (is_err(result)) return result;
    }
  } else if (tag != SV_ITER_ASYNC_STEP) {
    result = sv_aiter_close_sync(vm, js, state);
    if (is_err(result)) result = sv_aiter_rejected(vm, js, result, NULL);
    if (is_err(result)) return result;
  }

  vm->stack[vm->sp++] = result;
  return Ant_Value_FromNumber(0);
}

static inline ant_value_t sv_op_iter_close_check(sv_vm_t *vm, ant_t *js) {
  ant_value_t result = vm->stack[--vm->sp];
  if (result == SV_AITER_CLOSE_SKIP || sv_iter_result_is_object(result)) return Ant_Value_FromNumber(0);
  return js_mkerr_typed(js, JS_ERR_TYPE, "Async iterator return result is not an object");
}

static inline ant_value_t sv_op_destructure_init(sv_vm_t *vm, ant_t *js) {
  return sv_op_for_of(vm, js);
}

static inline ant_value_t sv_op_destructure_close(sv_vm_t *vm, ant_t *js, bool suppress_error) {
  return sv_op_iter_close(vm, js, suppress_error);
}

static inline ant_value_t sv_op_destructure_next(sv_vm_t *vm, ant_t *js) {
  ant_value_t value;
  bool done = false;
  
  ant_value_t status = sv_iter_advance(vm, js, &value, &done);
  if (is_err(status)) return status;
  vm->stack[vm->sp++] = done ? Ant_Value_Undefined : value;
  
  return Ant_Value_FromNumber(0);
}

static inline ant_value_t sv_op_destructure_rest(sv_vm_t *vm, ant_t *js) {
  ant_value_t rest = Ant_Array_Create(js);
  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, rest);
  
  for (;;) {
    ant_value_t value;
    bool done = false;
    ant_value_t status = sv_iter_advance(vm, js, &value, &done);
    
    if (is_err(status)) { 
      GC_ROOT_RESTORE(js, root_mark);
      return status;
    }
    
    if (done) break;
    js_arr_push(js, rest, value);
  }
  
  GC_ROOT_RESTORE(js, root_mark);
  vm->stack[vm->sp++] = rest;
  
  return Ant_Value_FromNumber(0);
}

static inline ant_value_t sv_await_iter_settled(sv_vm_t *vm, ant_value_t value, bool done) {
  vm->stack[vm->sp++] = value;
  vm->stack[vm->sp++] = mkval(kTypeBool, done);
  return Ant_Value_True;
}

static inline ant_value_t sv_await_iter_pending(sv_vm_t *vm, ant_value_t awaitable) {
  vm->stack[vm->sp++] = Ant_Value_Undefined;
  vm->stack[vm->sp++] = awaitable;
  return Ant_Value_False;
}

static inline bool sv_await_iter_quiet(sv_vm_t *vm, ant_t *js, int entry_fp) {
  return
    js->microtasks_draining && js->vm_exec_depth == 1 && js->jit_active_depth == 0 &&
    vm->fp == entry_fp && js->microtask_siblings == 0 && !has_pending_microtasks(js);
}

static inline bool sv_await_iter_quiet_sync(sv_vm_t *vm, ant_t *js, int entry_fp) {
  return sv_await_iter_quiet(vm, js, entry_fp) && ant_protector_intact(js, ANT_PROTECTOR_OBJECT_THEN);
}

static inline bool sv_await_iter_truthy(ant_t *js, ant_value_t done) {
  return done == Ant_Value_True || (done != Ant_Value_False && js_truthy(js, done));
}

static __attribute__((noinline)) ant_value_t sv_await_iter_read_slow(
  ant_t *js, ant_value_t result, ant_value_t done, bool have_done, ant_value_t *out_value, bool *out_done
) {
  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, result);

  if (!have_done) done = js_getprop_fallback_len(js, result, "done", 4);
  *out_value = Ant_Value_Undefined;
  *out_done = !is_err(done) && sv_await_iter_truthy(js, done);

  if (!is_err(done) && !*out_done) *out_value = js_getprop_fallback_len(js, result, "value", 5);

  GC_ROOT_RESTORE(js, root_mark);
  if (is_err(done)) return done;
  return is_err(*out_value) ? *out_value : Ant_Value_Undefined;
}

static inline ant_value_t sv_await_iter_read(ant_t *js, ant_value_t result, ant_value_t *out_value, bool *out_done) {
  ant_object_t *ptr = is_object_type(result) ? js_obj_ptr(js_as_obj(result)) : NULL;
  bool fallback = false;
  ant_value_t done = Ant_Value_Undefined;

  if (!ptr || !sv_try_get_shape_data_prop(js, ptr, js->intern.done, &done, &fallback))
    return sv_await_iter_read_slow(js, result, done, false, out_value, out_done);

  *out_done = sv_await_iter_truthy(js, done);
  *out_value = Ant_Value_Undefined;
  if (*out_done || sv_try_get_shape_data_prop(js, ptr, js->intern.value, out_value, &fallback)) return Ant_Value_Undefined;

  return sv_await_iter_read_slow(js, result, done, true, out_value, out_done);
}

static inline ant_value_t sv_await_iter_settle(sv_vm_t *vm, ant_t *js, ant_value_t result, ant_value_t *tag, int more) {
  if (!sv_iter_result_is_object(result)) return js_mkerr_typed(js, JS_ERR_TYPE, "Iterator result is not an object");

  ant_value_t value;
  bool done;
  ant_value_t status = sv_await_iter_read(js, result, &value, &done);
  if (is_err(status)) return status;

  *tag = Ant_Value_FromNumber(done ? SV_ITER_DONE : more);
  return sv_await_iter_settled(vm, value, done);
}

static inline ant_value_t sv_await_iter_fulfilled(ant_t *js, ant_value_t value) {
  ant_value_t promise = js_mkpromise(js);
  if (!is_err(promise)) js_fulfill_promise(js, promise, value);
  return promise;
}

static inline ant_value_t sv_await_iter_wrapped(
  sv_vm_t *vm, ant_t *js, ant_value_t *tag, ant_value_t promise, bool done, bool close_on_rejection
) {
  ant_value_t close[3] = { tag[-2], tag[-1], *tag };
  ant_value_t wrapped = sv_aiter_wrap(js, promise, done, close_on_rejection ? close : NULL);
  if (is_err(wrapped)) return wrapped;

  *tag = Ant_Value_FromNumber((int)Ant_Value_AsNumberUnchecked(*tag) | SV_AITER_WRAPPED);
  return sv_await_iter_pending(vm, wrapped);
}

static inline ant_value_t sv_await_iter_step_async(sv_vm_t *vm, ant_t *js, ant_value_t *tag, int entry_fp) {
  ant_value_t iterator = tag[-2];
  ant_value_t next = tag[-1];

  *tag = Ant_Value_FromNumber(SV_ITER_ASYNC_STEP);
  if (!is_callable(next)) return js_mkerr_typed(js, JS_ERR_TYPE, "iterator.next is not a function");

  ant_value_t result = sv_vm_call(vm, js, next, iterator, NULL, 0, NULL, Ant_Value_Undefined);
  if (is_err(result)) return result;
  if (vtype(result) == kTypePromise || !sv_iter_result_is_object(result)) return sv_await_iter_pending(vm, result);

  bool plain = vtype(result) == kTypeObject && js_then_known_absent(js, js_obj_ptr(js_as_obj(result)));
  if (!plain) {
    ant_value_t adopted = js_promise_adopt_thenable(js, result);
    if (is_err(adopted)) return adopted;
    if (vtype(adopted) == kTypePromise) return sv_await_iter_pending(vm, adopted);
  }

  if (sv_await_iter_quiet(vm, js, entry_fp)) return sv_await_iter_settle(vm, js, result, tag, SV_ITER_ASYNC);

  *tag = Ant_Value_FromNumber(SV_ITER_ASYNC_STEP | SV_AITER_DEFERRED);
  vm->stack[vm->sp++] = result;
  vm->stack[vm->sp++] = Ant_Value_Undefined;
  return Ant_Value_False;
}

static inline ant_value_t sv_await_iter_step_sync(sv_vm_t *vm, ant_t *js, ant_value_t *tag, int entry_fp) {
  ant_value_t state[3] = { tag[-2], tag[-1], tag[0] };
  ant_value_t value = Ant_Value_Undefined;
  bool done = false;

  ant_value_t cursor = sv_iter_advance_values(vm, js, state, &value, &done, true);
  if (is_err(cursor)) {
    *tag = Ant_Value_FromNumber(SV_ITER_DONE);
    ant_value_t rejected = sv_aiter_rejected(vm, js, cursor, NULL);
    return is_err(rejected) ? rejected : sv_await_iter_pending(vm, rejected);
  }
  
  if (!done) tag[-1] = cursor;
  else if (
    state[2] == Ant_Value_FromNumber(SV_ITER_ARRAY) || 
    state[2] == Ant_Value_FromNumber(SV_ITER_TYPED_ARRAY)
  ) *tag = Ant_Value_FromNumber(SV_ITER_ARRAY_EXHAUSTED);

  ant_value_t adopted = vtype(value) == kTypePromise ? js_promise_assimilate_awaitable(js, value) : sv_adopt_thenable(js, value);
  if (is_err(adopted)) {
    ant_value_t rejected = sv_aiter_rejected(vm, js, adopted, done ? NULL : tag - 2);
    *tag = Ant_Value_FromNumber(SV_ITER_DONE);
    return is_err(rejected) ? rejected : sv_await_iter_pending(vm, rejected);
  }
  if (vtype(adopted) == kTypePromise) return sv_await_iter_wrapped(vm, js, tag, adopted, done, !done);

  if (sv_await_iter_quiet_sync(vm, js, entry_fp))
    return sv_await_iter_settled(vm, done ? Ant_Value_Undefined : value, done);

  ant_value_t settled = sv_await_iter_fulfilled(js, value);
  if (is_err(settled)) return settled;
  return sv_await_iter_wrapped(vm, js, tag, settled, done, false);
}

static __attribute__((noinline, preserve_most)) ant_value_t sv_op_await_iter_next_slow(sv_vm_t *vm, ant_t *js, int entry_fp) {
  ant_value_t *tag = &vm->stack[vm->sp - 1];
  return (int)Ant_Value_AsNumberUnchecked(*tag) == SV_ITER_ASYNC
    ? sv_await_iter_step_async(vm, js, tag, entry_fp)
    : sv_await_iter_step_sync(vm, js, tag, entry_fp);
}

static inline ant_value_t sv_op_await_iter_next(sv_vm_t *vm, ant_t *js, int entry_fp) {
  if ((int)Ant_Value_AsNumberUnchecked(vm->stack[vm->sp - 1]) == SV_ITER_ARRAY) {
    int idx = (int)Ant_Value_AsNumberUnchecked(vm->stack[vm->sp - 2]);
    ant_value_t value;

    bool fast =
      sv_iter_array_dense_read(vm->stack[vm->sp - 3], idx, &value) &&
      sv_await_type_is_primitive(vtype(value)) && sv_await_iter_quiet_sync(vm, js, entry_fp);

    if (fast) {
      vm->stack[vm->sp - 2] = Ant_Value_FromNumber(idx + 1);
      return sv_await_iter_settled(vm, value, false);
    }
  }

  return sv_op_await_iter_next_slow(vm, js, entry_fp);
}

static inline ant_value_t sv_op_await_iter_result(sv_vm_t *vm, ant_t *js) {
  ant_value_t awaited = vm->stack[vm->sp - 1];
  ant_value_t *tag = &vm->stack[vm->sp - 3];
  vm->sp -= 2;

  int kind = (int)Ant_Value_AsNumberUnchecked(*tag);
  if (kind & SV_AITER_DEFERRED) awaited = vm->stack[vm->sp];

  int more = (kind & SV_AITER_WRAPPED) ? kind & ~SV_AITER_WRAPPED : SV_ITER_ASYNC;
  return sv_await_iter_settle(vm, js, awaited, tag, more);
}

#ifdef SV_OPS_IMPLEMENTATION

ant_value_t sv_iter_open(sv_vm_t *vm, ant_t *js, ant_value_t iterable, ant_value_t *out, bool for_await) {
  if (vtype(iterable) == kTypeArray && js_array_iteration_default(js, iterable)) {
    out[0] = iterable;
    out[1] = Ant_Value_FromNumber(0);
    out[2] = Ant_Value_FromNumber(SV_ITER_ARRAY);
    return Ant_Value_FromNumber(0);
  }

  if (vtype(iterable) == kTypeString && ant_protector_intact(js, ANT_PROTECTOR_STRING_ITERATION)) {
    if (str_is_heap_rope(iterable) || str_is_heap_builder(iterable)) {
      GC_ROOT_SAVE(str_root_mark, js);
      GC_ROOT_PIN(js, iterable);
      iterable = str_materialize(js, iterable);
      GC_ROOT_RESTORE(js, str_root_mark);
      if (is_err(iterable)) return iterable;
    }
    out[0] = iterable;
    out[1] = Ant_Value_FromNumber(0);
    out[2] = Ant_Value_FromNumber(SV_ITER_STRING);
    return Ant_Value_FromNumber(0);
  }

  if (sv_iter_native_collection(js, iterable)) {
    ant_value_t iterator = collections_default_iterator(js, iterable);
    if (is_err(iterator)) return iterator;
    bool set = js_obj_ptr(iterable)->type_tag == kTypeSet;
    out[0] = iterator;
    out[1] = collections_iter_slot(set ? (void *)get_set_iter_state(iterator) : (void *)get_map_iter_state(iterator));
    out[2] = Ant_Value_FromNumber(set ? SV_ITER_SET : SV_ITER_MAP);
    return Ant_Value_FromNumber(0);
  }

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, iterable);

  ant_value_t iter_fn = js_get_sym(js, iterable, js->sym.iterator_sym);
  GC_ROOT_PIN(js, iter_fn);
  
  if (is_err(iter_fn)) {
    GC_ROOT_RESTORE(js, root_mark);
    return iter_fn;
  }
  
  if (!is_callable(iter_fn)) {
    GC_ROOT_RESTORE(js, root_mark);
    return js_mkerr_typed(
      js, JS_ERR_TYPE, for_await ? "%s is not async iterable" : "%s is not iterable",
      sv_iterable_kind_name(iterable)
    );
  }

  if (js_iter_is_typedarray_values(js, iterable, iter_fn)) {
    out[0] = iterable;
    out[1] = Ant_Value_FromNumber(0);
    out[2] = Ant_Value_FromNumber(SV_ITER_TYPED_ARRAY);
    GC_ROOT_RESTORE(js, root_mark);
    return Ant_Value_FromNumber(0);
  }

  ant_value_t iterator = sv_vm_call(vm, js, iter_fn, iterable, NULL, 0, NULL, Ant_Value_Undefined);
  if (is_err(iterator)) {
    GC_ROOT_RESTORE(js, root_mark);
    return iterator;
  }
  
  if (!sv_iter_result_is_object(iterator)) {
    GC_ROOT_RESTORE(js, root_mark);
    return js_mkerr_typed(js, JS_ERR_TYPE, "Result of the Symbol.iterator method is not an object");
  }

  GC_ROOT_PIN(js, iterator);
  map_iterator_state_t *map_st;
  iter_type_t map_type;

  if (sv_is_map_iter(js, iterator, &map_st, &map_type)) {
    out[0] = iterator;
    out[1] = collections_iter_slot(map_st);
    out[2] = Ant_Value_FromNumber(SV_ITER_MAP);
    GC_ROOT_RESTORE(js, root_mark);
    return Ant_Value_FromNumber(0);
  }

  set_iterator_state_t *set_st;
  iter_type_t set_type;
  if (sv_is_set_iter(js, iterator, &set_st, &set_type)) {
    out[0] = iterator;
    out[1] = collections_iter_slot(set_st);
    out[2] = Ant_Value_FromNumber(SV_ITER_SET);
    GC_ROOT_RESTORE(js, root_mark);
    return Ant_Value_FromNumber(0);
  }

  ant_value_t next_method = js_getprop_fallback(js, iterator, "next");
  if (is_err(next_method)) {
    GC_ROOT_RESTORE(js, root_mark);
    return next_method;
  }
  
  GC_ROOT_PIN(js, next_method);
  out[0] = iterator;
  out[1] = next_method;
  out[2] = Ant_Value_FromNumber(SV_ITER_GENERIC);
  GC_ROOT_RESTORE(js, root_mark);

  return Ant_Value_FromNumber(0);
}

ant_value_t sv_iter_close(
  sv_vm_t *vm, ant_t *js, ant_value_t iterator, bool suppress_error
) {
  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, iterator);

  ant_value_t result = js_getprop_fallback(js, iterator, "return");
  GC_ROOT_PIN(js, result);

  if (is_err(result) || is_undefined(result) || is_null(result)) goto done;
  if (!is_callable(result)) {
    result = js_mkerr_typed(js, JS_ERR_TYPE, "iterator.return is not a function");
    goto done;
  }

  result = sv_vm_call(vm, js, result, iterator, NULL, 0, NULL, Ant_Value_Undefined);
  if (!is_err(result) && !sv_iter_result_is_object(result))
    result = js_mkerr_typed(js, JS_ERR_TYPE, "iterator.return must return an object");

done:
  if (suppress_error && is_err(result)) {
    js_take_thrown(js, result);
    result = Ant_Value_Undefined;
  }
  GC_ROOT_RESTORE(js, root_mark);
  return is_err(result) ? result : Ant_Value_Undefined;
}

#endif
