#pragma once

#include "ant.h"
#include "async.h"
#include "utf8.h"
#include "arrays.h"
#include "property.h"
#include "protectors.h"
#include "silver/vm.h"
#include "silver/engine.h"
#include "modules/collections.h"
#include "modules/generator.h"
#include "modules/iterator.h"

enum: uint8_t {
  SV_ITER_GENERIC = 0,
  SV_ITER_ARRAY   = 1,
  SV_ITER_MAP     = 2,
  SV_ITER_SET     = 3,
  SV_ITER_STRING  = 4,
  SV_ITER_DONE    = 5,
  SV_ITER_ASYNC   = 6,
  SV_ITER_ASYNC_STEP = 7,
};

static constexpr int SV_AITER_KIND_MASK = 15;
static constexpr int SV_AITER_TICK = 16;
static constexpr int SV_AITER_WRAPPED = 32;

static inline ant_value_t sv_op_for_in(sv_vm_t *vm, ant_t *js) {
  ant_value_t obj = vm->stack[--vm->sp];
  ant_value_t keys = js_for_in_keys(js, obj);
  if (is_err(keys)) return keys;
  vm->stack[vm->sp++] = keys;
  return Ant_Value_FromNumber(0);
}

static inline bool sv_iter_has_own(ant_t *js, ant_value_t obj, const char *interned) {
  if (!is_object_type(obj)) return false;
  const ant_object_t *ptr = js_obj_ptr(js_as_obj(obj));
  return ptr->shape && ant_shape_lookup_interned(ptr->shape, interned) >= 0;
}

static inline bool sv_iter_close_skippable(ant_t *js, const ant_value_t *state, int tag) {
  if (tag == SV_ITER_DONE) return true;
  if (tag == SV_ITER_GENERIC || !ant_protector_intact(js, ANT_PROTECTOR_ITERATOR_RETURN)) return false;
  return !((tag == SV_ITER_MAP || tag == SV_ITER_SET) && sv_iter_has_own(js, state[0], js->intern.ret));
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

static inline ant_value_t sv_op_for_await_of(sv_vm_t *vm, ant_t *js) {
  ant_value_t iterable = vm->stack[--vm->sp];
  ant_value_t iter_fn = Ant_Value_Undefined;

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, iterable);

  if (!sv_array_lacks_async_iterator(js, iterable)) {
    iter_fn = js_get_sym(js, iterable, js->sym.asyncIterator_sym);
    GC_ROOT_PIN(js, iter_fn);
  }

  if (!is_callable(iter_fn)) {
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

  ant_value_t next_method = js_getprop_fallback(js, iterator, "next");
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

static inline void sv_iter_result_unpack_obj(
  ant_t *js, ant_value_t result, ant_object_t *ptr,
  ant_value_t *out_done, ant_value_t *out_value
) {
  bool should_fallback = false;

  if (js->intern.done && sv_try_get_shape_data_prop(js, ptr, js->intern.done, out_done, &should_fallback)) {
    if (!js->intern.value || !sv_try_get_shape_data_prop(js, ptr, js->intern.value, out_value, &should_fallback)) {
      GC_ROOT_SAVE(root_mark, js);
      GC_ROOT_PIN(js, *out_done);
      *out_value = js_getprop_fallback_len(js, result, "value", 5);
      GC_ROOT_RESTORE(js, root_mark);
    }
    return;
  }

  *out_done = js_getprop_fallback_len(js, result, "done", 4);
  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, *out_done);
  
  *out_value = sv_iter_result_get_named(js, result, js->intern.value, "value", 5);
  GC_ROOT_RESTORE(js, root_mark);
}

static inline void sv_iter_result_unpack(
  ant_t *js, ant_value_t result,
  ant_value_t *out_done, ant_value_t *out_value
) {
  ant_object_t *ptr = is_object_type(result) ? js_obj_ptr(js_as_obj(result)) : NULL;
  sv_iter_result_unpack_obj(js, result, ptr, out_done, out_value);
}

static inline ant_value_t sv_iter_step_generic(
  sv_vm_t *vm, ant_t *js, ant_value_t iterator, ant_value_t next_method,
  ant_value_t *out_value, bool *out_done
) {
  if (!is_callable(next_method))
    return js_mkerr_typed(js, JS_ERR_TYPE, "iterator.next is not a function");
  
  if (vtype(iterator) == kTypeGenerator && js_generator_can_resume_sync(iterator, next_method, SV_RESUME_NEXT)) {
    *out_value = js_generator_resume_sync(js, iterator, Ant_Value_Undefined, SV_RESUME_NEXT, out_done);
    return is_err(*out_value) ? *out_value : Ant_Value_FromNumber(0);
  }
  
  ant_value_t result = sv_vm_call(vm, js, next_method, iterator, NULL, 0, NULL, Ant_Value_Undefined);
  if (is_err(result)) return result;
  
  if (!is_object_type(result))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Iterator result is not an object");

  ant_value_t done = Ant_Value_Undefined;
  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, result);
  
  sv_iter_result_unpack(js, result, &done, out_value);
  GC_ROOT_RESTORE(js, root_mark);

  if (is_err(done)) return done;
  if (is_err(*out_value)) return *out_value;
  *out_done = js_truthy(js, done);

  return Ant_Value_FromNumber(0);
}

static inline bool sv_iter_array_dense_read(ant_value_t source, int idx, ant_value_t *out) {
  const ant_object_t *array = (const ant_object_t *)vptr(source);
  return ant_object_is_array(array) && array_dense_read(array, (ant_offset_t)idx, out);
}

static inline ant_value_t sv_iter_advance_values(
  sv_vm_t *vm, ant_t *js, ant_value_t *state,
  ant_value_t *out_value, bool *out_done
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
    ant_value_t status = sv_iter_step_generic(vm, js, source, cursor, out_value, out_done);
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

  ant_value_t cursor = sv_iter_advance_values(vm, js, state, out_value, out_done);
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
      return js_array_iterator_at(js, state[0], (uint32_t)Ant_Value_AsNumberUnchecked(state[1]));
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

static inline __attribute__((noinline)) ant_value_t sv_aiter_close_sync(sv_vm_t *vm, ant_t *js, const ant_value_t *state) {
  int tag = (int)Ant_Value_AsNumberUnchecked(state[2]);
  if (sv_iter_close_skippable(js, state, tag)) return SV_AITER_CLOSE_SKIP;

  ant_value_t iterator = sv_iter_record_iterator(js, state);
  if (is_err(iterator)) return iterator;

  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, iterator);

  ant_value_t result = js_getprop_fallback(js, iterator, "return");
  GC_ROOT_PIN(js, result);
  int return_type = vtype(result);

  if (is_err(result) || return_type == kTypeUndefined || return_type == kTypeNull) {
    GC_ROOT_RESTORE(js, root_mark);
    return is_err(result) ? result : SV_AITER_CLOSE_SKIP;
  }

  result = is_callable(result)
    ? sv_vm_call(vm, js, result, iterator, NULL, 0, NULL, Ant_Value_Undefined)
    : js_mkerr_typed(js, JS_ERR_TYPE, "iterator.return is not a function");
  if (!is_err(result) && !is_object_type(result))
    result = js_mkerr_typed(js, JS_ERR_TYPE, "Iterator result is not an object");

  ant_value_t done = is_err(result) ? result : js_getprop_fallback(js, result, "done");
  GC_ROOT_PIN(js, done);
  ant_value_t value = is_err(done) ? done : js_getprop_fallback(js, result, "value");
  GC_ROOT_PIN(js, value);
  if (!is_err(value)) value = js_promise_assimilate_awaitable(js, value);
  GC_ROOT_PIN(js, value);

  if (!is_err(value)) {
    ant_value_t settled = js_heavy_mkfun(js, sv_aiter_wrap_result, mkval(kTypeBool, js_truthy(js, done)));
    GC_ROOT_PIN(js, settled);
    value = js_promise_then(js, value, settled, Ant_Value_Undefined);
  }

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

  int tag = (int)Ant_Value_AsNumberUnchecked(state[2]) & SV_AITER_KIND_MASK;
  state[2] = Ant_Value_FromNumber(tag);
  vm->sp -= 3;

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
    if (is_err(result)) return result;
  }

  vm->stack[vm->sp++] = result;
  return Ant_Value_FromNumber(0);
}

static inline ant_value_t sv_op_iter_close_check(sv_vm_t *vm, ant_t *js) {
  ant_value_t result = vm->stack[--vm->sp];
  if (result == SV_AITER_CLOSE_SKIP || is_object_type(result)) return Ant_Value_FromNumber(0);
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

static inline ant_value_t sv_await_iter_settle(
  sv_vm_t *vm, ant_t *js, ant_value_t result, ant_object_t *ptr, ant_value_t *tag
) {
  ant_value_t done = Ant_Value_Undefined;
  ant_value_t value = Ant_Value_Undefined;
  sv_iter_result_unpack_obj(js, result, ptr, &done, &value);

  if (is_err(done)) return done;
  if (is_err(value)) return value;

  bool finished = js_truthy(js, done);
  *tag = Ant_Value_FromNumber(finished ? SV_ITER_DONE : SV_ITER_ASYNC);
  return sv_await_iter_settled(vm, value, finished);
}

static inline ant_value_t sv_await_iter_step(sv_vm_t *vm, ant_t *js, ant_value_t *tag) {
  ant_value_t state[3] = { tag[-2], tag[-1], tag[0] };

  if ((int)Ant_Value_AsNumberUnchecked(state[2]) == SV_ITER_ASYNC) {
    *tag = Ant_Value_FromNumber(SV_ITER_ASYNC_STEP);
    if (!is_callable(state[1])) return js_mkerr_typed(js, JS_ERR_TYPE, "iterator.next is not a function");

    ant_value_t result = sv_vm_call(vm, js, state[1], state[0], NULL, 0, NULL, Ant_Value_Undefined);
    if (is_err(result)) return result;
    if (vtype(result) == kTypePromise) return sv_await_iter_pending(vm, result);

    if (vtype(result) == kTypeObject) {
      ant_object_t *ptr = js_obj_ptr(js_as_obj(result));
      if (js_then_absent_hit(js, ptr)) return sv_await_iter_settle(vm, js, result, ptr, tag);
    }

    result = js_promise_adopt_thenable(js, result);
    if (is_err(result)) return result;
    if (vtype(result) == kTypePromise) return sv_await_iter_pending(vm, result);
    if (!is_object_type(result)) return js_mkerr_typed(js, JS_ERR_TYPE, "Iterator result is not an object");

    return sv_await_iter_settle(vm, js, result, js_obj_ptr(js_as_obj(result)), tag);
  }

  ant_value_t value = Ant_Value_Undefined;
  bool done = false;

  ant_value_t cursor = sv_iter_advance_values(vm, js, state, &value, &done);
  if (is_err(cursor) || done) *tag = Ant_Value_FromNumber(SV_ITER_DONE);
  if (is_err(cursor)) return cursor;
  if (!done) tag[-1] = cursor;

  bool array = (int)Ant_Value_AsNumberUnchecked(state[2]) == SV_ITER_ARRAY;
  if (array && is_object_type(value)) return sv_await_iter_pending(vm, value);

  value = sv_adopt_thenable(js, value);
  if (is_err(value)) return value;
  if (vtype(value) == kTypePromise) return sv_await_iter_pending(vm, value);

  return sv_await_iter_settled(vm, done ? Ant_Value_Undefined : value, done);
}

static __attribute__((noinline, preserve_most)) ant_value_t sv_op_await_iter_next_slow(sv_vm_t *vm, ant_t *js) {
  return sv_await_iter_step(vm, js, &vm->stack[vm->sp - 1]);
}

static inline bool sv_await_iter_quiet(sv_vm_t *vm, ant_t *js, int entry_fp) {
  return
    js->microtasks_draining && js->vm_exec_depth == 1 && js->jit_active_depth == 0 &&
    vm->fp == entry_fp && js->microtask_siblings == 0 &&
    !js->timers.microtasks && !js->timers.next_ticks &&
    !js->timers.microtasks_processing && !js->timers.next_ticks_processing;
}

static inline bool sv_await_iter_sync_source(sv_vm_t *vm) {
  return (int)Ant_Value_AsNumberUnchecked(vm->stack[vm->sp - 1]) != SV_ITER_ASYNC;
}

static ant_value_t sv_await_iter_wrap(ant_t *js, ant_value_t *tag, ant_value_t promise, bool done) {
  GC_ROOT_SAVE(root_mark, js);
  GC_ROOT_PIN(js, promise);

  ant_value_t wrap = js_heavy_mkfun(js, sv_aiter_wrap_result, mkval(kTypeBool, done));
  GC_ROOT_PIN(js, wrap);
  ant_value_t wrapped = is_err(wrap) ? wrap : js_promise_then(js, promise, wrap, Ant_Value_Undefined);

  GC_ROOT_RESTORE(js, root_mark);
  if (!is_err(wrapped)) *tag = Ant_Value_FromNumber((int)Ant_Value_AsNumberUnchecked(*tag) | SV_AITER_WRAPPED);
  return wrapped;
}

static inline __attribute__((noinline)) ant_value_t sv_await_iter_defer(sv_vm_t *vm, ant_t *js, bool sync_source) {
  ant_value_t *tag = &vm->stack[vm->sp - 3];
  ant_value_t value = vm->stack[vm->sp - 2];
  bool done = vm->stack[vm->sp - 1] == Ant_Value_True;

  if (!sync_source) {
    *tag = Ant_Value_FromNumber((int)Ant_Value_AsNumberUnchecked(*tag) | SV_AITER_TICK);
    vm->stack[vm->sp - 1] = Ant_Value_Undefined;
    return Ant_Value_Undefined;
  }

  ant_value_t settled = js_mkpromise(js);
  if (is_err(settled)) return settled;
  vm->stack[vm->sp - 1] = settled;
  js_fulfill_promise(js, settled, value);

  ant_value_t wrapped = sv_await_iter_wrap(js, tag, settled, done);
  if (is_err(wrapped)) return wrapped;

  vm->stack[vm->sp - 2] = Ant_Value_Undefined;
  vm->stack[vm->sp - 1] = wrapped;
  return Ant_Value_Undefined;
}

static inline __attribute__((noinline)) ant_value_t sv_await_iter_wrap_pending(sv_vm_t *vm, ant_t *js) {
  ant_value_t *tag = &vm->stack[vm->sp - 3];
  bool done = ((int)Ant_Value_AsNumberUnchecked(*tag) & SV_AITER_KIND_MASK) == SV_ITER_DONE;

  ant_value_t promise = js_promise_assimilate_awaitable(js, vm->stack[vm->sp - 1]);
  if (is_err(promise)) return promise;
  vm->stack[vm->sp - 1] = promise;

  ant_value_t wrapped = sv_await_iter_wrap(js, tag, promise, done);
  if (is_err(wrapped)) return wrapped;

  vm->stack[vm->sp - 1] = wrapped;
  return Ant_Value_Undefined;
}

static inline ant_value_t sv_op_await_iter_next(sv_vm_t *vm, ant_t *js) {
  if ((int)Ant_Value_AsNumberUnchecked(vm->stack[vm->sp - 1]) == SV_ITER_ARRAY) {
    int idx = (int)Ant_Value_AsNumberUnchecked(vm->stack[vm->sp - 2]);
    ant_value_t value;

    if (sv_iter_array_dense_read(vm->stack[vm->sp - 3], idx, &value) && !is_object_type(value)) {
      vm->stack[vm->sp - 2] = Ant_Value_FromNumber(idx + 1);
      return sv_await_iter_settled(vm, value, false);
    }
  }

  return sv_op_await_iter_next_slow(vm, js);
}

static inline ant_value_t sv_op_await_iter_result(sv_vm_t *vm, ant_t *js) {
  ant_value_t awaited = vm->stack[vm->sp - 1];
  ant_value_t *tag = &vm->stack[vm->sp - 3];
  vm->sp -= 2;

  int kind = (int)Ant_Value_AsNumberUnchecked(*tag);
  if (kind & SV_AITER_WRAPPED) {
    kind &= ~SV_AITER_WRAPPED;
    *tag = Ant_Value_FromNumber(kind);

    ant_value_t done = Ant_Value_Undefined;
    ant_value_t value = Ant_Value_Undefined;
    sv_iter_result_unpack(js, awaited, &done, &value);

    return sv_await_iter_settled(vm, value, js_truthy(js, done));
  }

  if (kind & SV_AITER_TICK) {
    kind &= ~SV_AITER_TICK;
    *tag = Ant_Value_FromNumber(kind);
    return sv_await_iter_settled(vm, vm->stack[vm->sp], kind == SV_ITER_DONE);
  }

  if (kind == SV_ITER_DONE) return sv_await_iter_settled(vm, Ant_Value_Undefined, true);
  if (kind != SV_ITER_ASYNC_STEP) return sv_await_iter_settled(vm, awaited, false);
  if (!is_object_type(awaited)) return js_mkerr_typed(js, JS_ERR_TYPE, "Iterator result is not an object");

  return sv_await_iter_settle(vm, js, awaited, js_obj_ptr(js_as_obj(awaited)), tag);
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

  ant_value_t iterator = sv_vm_call(vm, js, iter_fn, iterable, NULL, 0, NULL, Ant_Value_Undefined);
  if (is_err(iterator)) {
    GC_ROOT_RESTORE(js, root_mark);
    return iterator;
  }
  
  if (!is_object_type(iterator)) {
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
  if (!is_err(result) && !is_object_type(result))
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
