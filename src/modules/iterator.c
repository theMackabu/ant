#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include "utf8.h"
#include "gc/roots.h"
#include "gc/modules.h"

#include "cfunc.h"
#include "errors.h"
#include "internal.h"
#include "protectors.h"
#include "ptr.h"
#include "silver/call.h"
#include "descriptors.h"
#include "arrays.h"

#include "modules/assert.h"
#include "modules/buffer.h"
#include "modules/collections.h"
#include "modules/iterator.h"
#include "modules/generator.h"
#include "modules/symbol.h"

static constexpr uintptr_t ARRAY_ITERATOR_KIND_MASK = 3;
static constexpr uintptr_t ARRAY_ITERATOR_STEP = 4;

ant_value_t Ant_Iterator_CreateResult(ant_t *js, ant_value_t value, bool done) {
  GC_ROOT_SCOPE(mark, js);
  GC_ROOT_PIN(js, value);

  ant_value_t seed = js->mutable_roots.iterator_result_template;
  if (vtype(seed) != kTypeObject) {
    seed = Ant_Object_Create(js);
    if (is_err(seed)) return seed;

    GC_ROOT_PIN(js, seed);
    js_mkprop_fast(js, seed, "value", 5, Ant_Value_Undefined);
    js_mkprop_fast(js, seed, "done", 4, Ant_Value_False);

    if (Ant_Exception_Pending(js)) return Ant_Exception_Current(js);

    js->mutable_roots.iterator_result_template = seed;
  }

  ant_value_t result = js_mkobj_from_template(js, seed);
  if (!is_err(result)) {
    ant_object_t *obj = js_obj_ptr(result);
    ant_object_prop_set_unchecked(obj, 0, value);
    ant_object_prop_set_unchecked(obj, 1, Ant_Value_FromBool(done));
    gc_write_barrier(js, obj, value);
  }

  return result;
}

ant_value_t js_iter_result(ant_t *js, bool has_value, ant_value_t value) {
  return Ant_Iterator_CreateResult(js, has_value ? value : Ant_Value_Undefined, !has_value);
}

static ant_value_t get_iterator_prototype(ant_t *js) {
  if (vtype(js->sym.iterator_proto) == kTypeObject) return js->sym.iterator_proto;

  js->sym.iterator_proto = Ant_Object_CreateBare(js);
  js_set_proto_init(js->sym.iterator_proto, js->sym.object_proto);
  
  defmethod_sym(js, js->sym.iterator_proto, js->sym.iterator_sym, Ant_Function_Create(js_return_this));
  ant_iterator_protector_holder_mark(js->sym.iterator_proto);

  return js->sym.iterator_proto;
}

static bool array_iterator_read(ant_t *js, ant_value_t iter, ant_value_t array, uintptr_t state, ant_value_t *out) {
  uint32_t kind = state & ARRAY_ITERATOR_KIND_MASK;
  size_t idx = state / ARRAY_ITERATOR_STEP;
  
  const ant_object_t *ptr = vtype(array) == kTypeArray ? vptr(array) : NULL;
  TypedArrayData *view = ptr ? NULL : buffer_get_typedarray_data(array);
  bool dense = ant_object_is_array(ptr) && array_dense_read(ptr, idx, out);
  
  ant_offset_t len;
  if (!dense && !view && (is_err(array_like_length_checked(js, array, &len)) || idx >= len)) return false;
  js_set_native(iter, (void *)(state + ARRAY_ITERATOR_STEP), ARRAY_ITERATOR_NATIVE_TAG);
  
  if (dense) return true;
  if (view && !(kind == ARR_ITER_KEYS && Ant_Buffer_ViewIsLive(view) && idx < view->length)) {
    bool done;
    js_typedarray_iterator_read(js, view, idx, out, &done);
    return !done;
  }

  if (kind != ARR_ITER_KEYS) *out = array_method_get_index(js, array, idx);
  return !Ant_Exception_Pending(js);
}

static bool advance_array(ant_t *js, iterator_t *it, ant_value_t *out) {
  ant_value_t iter = it->iterator;
  if (!js_check_native_tag(iter, ARRAY_ITERATOR_NATIVE_TAG)) {
    js_mkerr_typed(js, JS_ERR_TYPE, "Array Iterator next called on incompatible receiver");
    return false;
  }

  ant_value_t array = js_obj_ptr(iter)->u.data.value;
  if (is_undefined(array)) return false;

  uintptr_t state = (uintptr_t)js_get_native(iter, ARRAY_ITERATOR_NATIVE_TAG);
  if (!array_iterator_read(js, iter, array, state, out)) {
    js_set_slot(iter, SLOT_DATA, Ant_Value_Undefined);
    return false;
  }

  uint32_t kind = state & ARRAY_ITERATOR_KIND_MASK;
  size_t idx = state / ARRAY_ITERATOR_STEP;
  if (kind == ARR_ITER_KEYS) *out = Ant_Value_FromNumber((double)idx);
  if (kind == ARR_ITER_ENTRIES) *out = collections_entry_pair(js, Ant_Value_FromNumber((double)idx), *out);
  return true;
}

static bool string_iter_step(ant_t *js, iterator_t *it, ant_value_t *out) {
  ant_value_t iter = it->iterator;
  ant_object_t *obj = js_obj_ptr(iter);
  size_t idx = (size_t)(uintptr_t)js_get_native(iter, STRING_ITERATOR_NATIVE_TAG);

  size_t slen;
  char *s = js_getstr(js, obj->u.data.value, &slen);
  if (idx >= slen) return false;

  size_t char_bytes = (unsigned char)s[idx] < 0x80 ? 1 : utf8_char_len_at(s, slen, idx);
  *out = char_bytes == 1 && (unsigned char)s[idx] < 0x80
    ? js_string_from_utf16_code_unit(js, (unsigned char)s[idx])
    : js_mkstr(js, s + idx, (ant_offset_t)char_bytes);
  
  js_set_native(iter, (void *)(uintptr_t)(idx + char_bytes), STRING_ITERATOR_NATIVE_TAG);
  return true;
}

static bool advance_string(ant_t *js, iterator_t *it, ant_value_t *out) {
  if (js_check_native_tag(it->iterator, STRING_ITERATOR_NATIVE_TAG)) return string_iter_step(js, it, out);
  js_mkerr_typed(js, JS_ERR_TYPE, "String Iterator next called on incompatible receiver");
  return false;
}

static ant_value_t arr_iter_next(ant_params_t) {
  return js_iter_next_result(js, call_this, advance_array);
}

bool js_iter_is_array_values(ant_value_t iterator, ant_value_t next, ant_value_t source) {
  if (vtype(source) != kTypeArray || !js_check_native_tag(iterator, ARRAY_ITERATOR_NATIVE_TAG)) return false;
  if (vtype(next) != kTypeBuiltin || js_as_cfunc(next) != arr_iter_next) return false;

  bool untouched = js_get_native(iterator, ARRAY_ITERATOR_NATIVE_TAG) == (void *)(uintptr_t)ARR_ITER_VALUES;
  return untouched && js_get_slot(iterator, SLOT_DATA) == source;
}

static ant_value_t get_array_iterator_prototype(ant_t *js) {
  if (vtype(js->sym.array_iterator_proto) == kTypeObject) return js->sym.array_iterator_proto;

  ant_value_t iterator_proto = get_iterator_prototype(js);
  js->sym.array_iterator_proto = Ant_Object_CreateBare(js);
  
  bool iteration_intact = ant_protector_intact(js, ANT_PROTECTOR_ARRAY_ITERATION);
  js->sym.array_iterator_next = defmethod(js, js->sym.array_iterator_proto, "next", 4, Ant_Function_Create(arr_iter_next));
  
  if (iteration_intact) ant_protector_rearm(js, ANT_PROTECTOR_ARRAY_ITERATION);
  ant_iterator_protector_holder_mark(js->sym.array_iterator_proto);
  
  mkprop(js, js->sym.array_iterator_proto, js->sym.toStringTag_sym, Ant_String_FromLiteral(js, "Array Iterator"), ANT_PROP_ATTR_CONFIGURABLE);
  js_set_proto_init(js->sym.array_iterator_proto, iterator_proto);

  return js->sym.array_iterator_proto;
}

ant_value_t make_array_iterator(ant_t *js, ant_value_t array, array_iter_kind_t kind) {
  ant_value_t iter = Ant_Object_CreateBare(js);
  
  js_set_native(iter, (void *)(uintptr_t)kind, ARRAY_ITERATOR_NATIVE_TAG);
  js_set_slot_wb(js, iter, SLOT_DATA, array);
  js_set_proto_init(iter, get_array_iterator_prototype(js));
  
  return iter;
}

ant_value_t js_array_iterator_at(ant_t *js, ant_value_t array, uint32_t index) {
  GC_ROOT_SCOPE(mark, js);
  GC_ROOT_PIN(js, array);
  
  ant_value_t iter = make_array_iterator(js, array, ARR_ITER_VALUES);
  if (!is_err(iter)) js_set_native(iter, (void *)(index * ARRAY_ITERATOR_STEP + ARR_ITER_VALUES), ARRAY_ITERATOR_NATIVE_TAG);
  
  return iter;
}

static ant_value_t str_iter_next(ant_params_t) {
  if (!js_check_native_tag(call_this, STRING_ITERATOR_NATIVE_TAG))
    return js_mkerr_typed(js, JS_ERR_TYPE, "String Iterator next called on incompatible receiver");
  return js_iter_next_result(js, call_this, string_iter_step);
}

static ant_value_t get_string_iterator_prototype(ant_t *js) {
  if (vtype(js->sym.string_iterator_proto) == kTypeObject) return js->sym.string_iterator_proto;

  ant_value_t iterator_proto = get_iterator_prototype(js);
  js->sym.string_iterator_proto = Ant_Object_CreateBare(js);
  
  bool iteration_intact = ant_protector_intact(js, ANT_PROTECTOR_STRING_ITERATION);
  defmethod(js, js->sym.string_iterator_proto, "next", 4, Ant_Function_Create(str_iter_next));
  
  if (iteration_intact) ant_protector_rearm(js, ANT_PROTECTOR_STRING_ITERATION);
  mkprop(js, js->sym.string_iterator_proto, js->sym.toStringTag_sym, Ant_String_FromLiteral(js, "String Iterator"), ANT_PROP_ATTR_CONFIGURABLE);
  
  js_set_proto_init(js->sym.string_iterator_proto, iterator_proto);
  ant_iterator_protector_holder_mark(js->sym.string_iterator_proto);

  return js->sym.string_iterator_proto;
}

static ant_value_t string_iterator(ant_params_t) {
  if (is_null(call_this) || is_undefined(call_this)) return js_mkerr_typed(
    js, JS_ERR_TYPE, "String.prototype[Symbol.iterator] called on null or undefined"
  );

  ant_value_t str = js_template_to_string(js, call_this);
  if (is_err(str)) return str;

  GC_ROOT_SCOPE(mark, js);
  GC_ROOT_PIN(js, str);
  ant_value_t iter = Ant_Object_CreateBare(js);

  js_set_native(iter, (void *)(uintptr_t)0, STRING_ITERATOR_NATIVE_TAG);
  js_set_slot_wb(js, iter, SLOT_DATA, str);
  js_set_proto_init(iter, get_string_iterator_prototype(js));

  return iter;
}

ant_value_t js_string_iterator_at(ant_t *js, ant_value_t str, uint32_t offset) {
  GC_ROOT_SCOPE(mark, js);
  GC_ROOT_PIN(js, str);
  ant_value_t iter = Ant_Object_CreateBare(js);
  
  if (!is_err(iter)) {
    js_set_native(iter, (void *)(uintptr_t)offset, STRING_ITERATOR_NATIVE_TAG);
    js_set_slot_wb(js, iter, SLOT_DATA, str);
    js_set_proto_init(iter, get_string_iterator_prototype(js));
  }
  
  return iter;
}

typedef struct ant_iterator_entry {
  ant_value_t proto;
  ant_value_t next;
  js_iter_advance_fn advance;
} ant_iterator_entry_t;

void js_iter_register_advance(ant_t *js, ant_value_t proto, js_iter_advance_fn fn) {
  ant_value_t next = js_get(js, proto, "next");
  if (is_err(next)) return;

  for (size_t i = 0; i < js->iterators.len; i++) {
    if (js->iterators.entries[i].proto != proto) continue;
    js->iterators.entries[i] = (ant_iterator_entry_t){proto, next, fn};
    return;
  }

  if (js->iterators.len == js->iterators.cap) {
    size_t cap = js->iterators.cap ? js->iterators.cap * 2 : 8;
    if (cap < js->iterators.cap || cap > SIZE_MAX / sizeof(ant_iterator_entry_t)) return;

    ant_iterator_entry_t *entries = realloc(js->iterators.entries, cap * sizeof(*entries));
    if (!entries) return;

    js->iterators.entries = entries;
    js->iterators.cap = cap;
  }

  js->iterators.entries[js->iterators.len++] = (ant_iterator_entry_t){proto, next, fn};
}

void gc_mark_iterator_registry(ant_t *js, const ant_iterator_registry_t *registry, gc_mark_fn mark) {
  for (size_t i = 0; i < registry->len; i++) {
    mark(js, registry->entries[i].proto);
    mark(js, registry->entries[i].next);
  }
}

void gc_mark_iterators(ant_t *js, gc_mark_fn mark) {
  gc_mark_iterator_registry(js, &js->iterators, mark);
}

void cleanup_iterator_module(ant_t *js) {
  free(js->iterators.entries);
  js->iterators.entries = NULL;
  js->iterators.len = js->iterators.cap = 0;
}

static inline ant_value_t iterator_get_interned(
  ant_t *js, ant_value_t iterator, const char *key, const char *name, size_t len
) {
  ant_value_t current = iterator;

  for (int depth = 0; depth < MAX_PROTO_CHAIN_DEPTH; depth++) {
    if (vtype(current) != kTypeObject) break;
    ant_object_t *obj = js_obj_ptr(current);
    if (!obj || obj->flags.is_exotic) break;

    int32_t slot = key ? ant_shape_lookup_interned(obj->shape, key) : -1;
    if (slot >= 0) {
      const ant_shape_prop_t *prop = ant_shape_prop_at(obj->shape, (uint32_t)slot);
      if (!prop || prop->has_getter || prop->has_setter || (uint32_t)slot >= obj->prop_count) break;
      return ant_object_prop_get_unchecked(obj, (uint32_t)slot);
    }

    current = ant_object_proto(obj);
    if (is_null(current) || is_undefined(current)) return Ant_Value_Undefined;
  }

  return js_getprop_fallback_len(js, iterator, name, len);
}

static inline ant_value_t iterator_get_method(
  ant_t *js, ant_value_t iterator, const char *name, size_t len
) {
  return iterator_get_interned(js, iterator, intern_find(js, name, len), name, len);
}

bool js_iter_open(ant_t *js, ant_value_t iterable, iterator_t *it) {
  memset(it, 0, sizeof(*it));

  ant_value_t iter_fn = vtype(iterable) == kTypeArray && js_array_iteration_default(js, iterable)
    ? js->sym.array_values_fn
    : js_get_sym(js, iterable, js->sym.iterator_sym);
  
  if (!is_callable(iter_fn)) {
    if (!is_err(iter_fn) && !is_undefined(iter_fn) && !is_null(iter_fn))
      js_mkerr_typed(js, JS_ERR_TYPE, "iterator method is not callable");
    return false;
  }

  return js_iter_open_method(js, iterable, iter_fn, it);
}

bool js_iter_open_method(ant_t *js, ant_value_t iterable, ant_value_t iter_fn, iterator_t *it) {
  memset(it, 0, sizeof(*it));

  ant_value_t iterator = iter_fn == js->sym.array_values_fn && vtype(iterable) == kTypeArray
    ? make_array_iterator(js, iterable, ARR_ITER_VALUES)
    : sv_vm_call(js->vm, js, iter_fn, iterable, NULL, 0, NULL, Ant_Value_Undefined);
  
  if (is_err(iterator)) return false;
  
  if (!is_object_type(iterator) && vtype(iterator) != kTypeBuiltin) {
    js_mkerr_typed(js, JS_ERR_TYPE, "iterator method must return an object");
    return false;
  }

  it->iterator = iterator;
  it->next_fn = iterator_get_method(js, iterator, "next", 4);
  
  if (is_err(it->next_fn)) return false;
  it->advance = js_iter_find_advance(js, iterator, it->next_fn);

  return true;
}

js_iter_advance_fn js_iter_find_advance(ant_t *js, ant_value_t iterator, ant_value_t next_fn) {
  js_iter_advance_fn advance = Ant_Generator_IterAdvance(iterator, next_fn);
  if (advance) return advance;

  ant_value_t proto = (vtype(iterator) == kTypeObject) ? js_get_proto(js, iterator) : Ant_Value_Undefined;
  for (size_t i = 0; i < js->iterators.len; i++) {
    const ant_iterator_entry_t *entry = &js->iterators.entries[i];
    if (proto == entry->proto && next_fn == entry->next) return entry->advance;
  }

  return NULL;
}

ant_value_t Ant_Iterator_ToList(ant_t *js, ant_value_t iterable, const char *not_iterable) {
  ant_value_t list = Ant_Array_Create(js);
  if (is_err(list)) return list;
  
  GC_ROOT_SCOPE(mark, js);
  GC_ROOT_PIN(js, list);
  
  iterator_t it;
  if (!js_iter_open(js, iterable, &it)) {
    return Ant_Exception_Pending(js) ? Ant_Exception_Current(js) : js_mkerr_typed(js, JS_ERR_TYPE, "%s", not_iterable);
  }
  
  GC_ROOT_PIN(js, it.iterator);
  GC_ROOT_PIN(js, it.next_fn);
  
  ant_value_t value;
  while (js_iter_next(js, &it, &value)) js_arr_push(js, list, value);
  
  return Ant_Exception_Pending(js) ? Ant_Exception_Current(js) : list;
}

bool js_iter_next(ant_t *js, iterator_t *it, ant_value_t *out) {
  if (it->advance) return it->advance(js, it, out);

  ant_value_t next_fn = it->next_fn;
  if (!is_callable(next_fn)) {
    js_mkerr_typed(js, JS_ERR_TYPE, "iterator next is not callable");
    return false;
  }

  ant_value_t result = sv_call_value(js, next_fn, it->iterator, NULL, 0);
  if (is_err(result)) return false;
  
  if (!is_object_type(result) && vtype(result) != kTypeBuiltin) {
    js_mkerr_typed(js, JS_ERR_TYPE, "iterator next must return an object");
    return false;
  }
  
  ant_value_t done = js_getprop_fallback(js, result, "done");
  if (is_err(done)) return false;

  if (js_truthy(js, done)) return false;
  *out = js_getprop_fallback(js, result, "value");

  return !is_err(*out);
}

static void js_iter_call_return(ant_t *js, iterator_t *it) {
  ant_value_t return_fn = iterator_get_method(js, it->iterator, "return", 6);
  if (is_err(return_fn) || (is_undefined(return_fn) || is_null(return_fn))) return;
  
  if (!is_callable(return_fn)) {
    js_mkerr_typed(js, JS_ERR_TYPE, "iterator return is not callable");
    return;
  }
  
  ant_value_t result = sv_vm_call(js->vm, js, return_fn, it->iterator, NULL, 0, NULL, Ant_Value_Undefined);
  if (!is_err(result) && !is_object_type(result) && vtype(result) != kTypeBuiltin)
    js_mkerr_typed(js, JS_ERR_TYPE, "iterator return must return an object");
}

void js_iter_close(ant_t *js, iterator_t *it) {
  if (!Ant_Exception_Pending(js)) {
    js_iter_call_return(js, it);
    return;
  }

  GC_ROOT_SCOPE(root_mark, js);
  ant_value_t completion = Ant_Exception_Peek(js);

  GC_ROOT_PIN(js, completion);
  Ant_Exception_Clear(js);
  js_iter_call_return(js, it);

  Ant_Exception_Set(js, completion);
}

enum {
  WRAP_MAP     = 0,
  WRAP_FILTER  = 1,
  WRAP_TAKE    = 2,
  WRAP_DROP    = 3,
  WRAP_FLATMAP = 4,
  WRAP_PASS    = 5,
  WRAP_FROM_SYNC = 6,
  WRAP_CONCAT  = 7,
  WRAP_CLOSED  = 8,
  WRAP_RUNNING = 9,
  WRAP_VALID   = 10,
};

enum {
  ASYNC_TERM_EVERY   = 0,
  ASYNC_TERM_SOME    = 1,
  ASYNC_TERM_FIND    = 2,
  ASYNC_TERM_FOREACH = 3,
  ASYNC_TERM_REDUCE  = 4,
  ASYNC_TERM_TOARRAY = 5,
};

static constexpr uint32_t ASYNC_TERMINAL_STATE_TAG = Ant_NativeTag("ATIT");

typedef struct {
  double index;
  int mode;
  bool has_acc;
} async_terminal_state_t;

static inline ant_value_t call_indexed_callback(ant_t *js, ant_value_t fn, ant_value_t value, double index) {
  ant_value_t call_args[2] = { value, Ant_Value_FromNumber(index) };
  return sv_vm_call(js->vm, js, fn, Ant_Value_Undefined, call_args, 2, NULL, Ant_Value_Undefined);
}

static constexpr uint32_t WRAP_STATE_CLOSED = (uint32_t)WRAP_CLOSED << ITER_STATE_KIND_SHIFT;
static constexpr uint32_t WRAP_STATE_RUNNING = (uint32_t)WRAP_RUNNING << ITER_STATE_KIND_SHIFT;
static constexpr uint32_t WRAP_STATE_VALID = (uint32_t)WRAP_VALID << ITER_STATE_KIND_SHIFT;

static inline bool wrap_iter_state(ant_value_t iterator, ant_value_t proto, uint32_t *state) {
  if (vtype(iterator) != kTypeObject) return false;
  if (ant_object_proto(js_obj_ptr(iterator)) != proto) return false;

  ant_value_t state_v = js_get_slot(iterator, SLOT_ITER_STATE);
  if (vtype(state_v) != kTypeNumber) return false;

  *state = (uint32_t)Ant_Value_AsNumberUnchecked(state_v);
  return true;
}

static ant_value_t wrap_iter_close(ant_t *js, ant_value_t iterator) {
  if (!is_object_type(iterator)) return Ant_Value_Undefined;

  ant_value_t return_fn = iterator_get_interned(js, iterator, js->intern.ret, "return", 6);
  if (is_err(return_fn)) return return_fn;
  if (vtype(return_fn) == kTypeUndefined || vtype(return_fn) == kTypeNull) return Ant_Value_Undefined;
  if (!is_callable(return_fn)) return js_mkerr_typed(js, JS_ERR_TYPE, "iterator.return is not a function");

  ant_value_t result = sv_vm_call(js->vm, js, return_fn, iterator, NULL, 0, NULL, Ant_Value_Undefined);
  if (is_err(result)) return result;
  if (!is_object_type(result)) return js_mkerr_typed(js, JS_ERR_TYPE, "iterator.return() did not return an object");

  return Ant_Value_Undefined;
}

__attribute__((cold, noinline))
static ant_value_t wrap_iter_close_after(ant_t *js, ant_value_t iterator, ant_value_t completion) {
  if (!is_err(completion)) return wrap_iter_close(js, iterator);
  if (Ant_Exception_Pending(js)) completion = Ant_Exception_Peek(js);

  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, completion);

  Ant_Exception_Clear(js);
  wrap_iter_close(js, iterator);
  Ant_Exception_Set(js, completion);

  return completion;
}

static ant_value_t concat_iter_open(ant_t *js, ant_value_t self, ant_value_t items, uint32_t index) {
  ant_value_t iterable = js_arr_get(js, items, 2 * index);
  ant_value_t method = js_arr_get(js, items, 2 * index + 1);

  ant_value_t inner = sv_vm_call(js->vm, js, method, iterable, NULL, 0, NULL, Ant_Value_Undefined);
  if (is_err(inner)) return inner;
  if (!is_object_type(inner))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Iterator.concat: [Symbol.iterator]() did not return an object");

  ant_value_t next_fn = js_getprop_fallback(js, inner, "next");
  if (is_err(next_fn)) return next_fn;

  js_set_slot_wb(js, self, SLOT_ENTRIES, inner);
  js_set_slot_wb(js, self, SLOT_AUX, next_fn);

  return inner;
}

static ant_value_t concat_iter_step(ant_t *js, ant_value_t self, uint32_t index, uint32_t *state) {
  ant_value_t items = js_get_slot(self, SLOT_DATA);
  uint32_t count = (uint32_t)js_arr_len(js, items) / 2;
  *state = WRAP_STATE_CLOSED;

  for (;;) {
    ant_value_t inner = js_get_slot(self, SLOT_ENTRIES);

    if (vtype(inner) == kTypeUndefined) {
      if (index >= count) return Ant_Iterator_CreateResult(js, Ant_Value_Undefined, true);
      inner = concat_iter_open(js, self, items, index++);
      if (is_err(inner)) return inner;
    }

    ant_value_t step = sv_vm_call(js->vm, js, js_get_slot(self, SLOT_AUX), inner, NULL, 0, NULL, Ant_Value_Undefined);
    if (!is_err(step) && !is_object_type(step))
      step = js_mkerr_typed(js, JS_ERR_TYPE, "iterator.next() did not return an object");

    ant_value_t done = is_err(step) ? step : js_getprop_fallback(js, step, "done");
    if (!is_err(done) && js_truthy(js, done)) {
      js_set_slot(self, SLOT_ENTRIES, Ant_Value_Undefined);
      continue;
    }

    ant_value_t value = is_err(done) ? done : js_getprop_fallback(js, step, "value");
    if (is_err(value)) {
      js_set_slot(self, SLOT_ENTRIES, Ant_Value_Undefined);
      return wrap_iter_close_after(js, inner, value);
    }

    *state = iter_state_pack(WRAP_CONCAT, index);
    return Ant_Iterator_CreateResult(js, value, false);
  }
}

static ant_value_t wrap_iter_step(ant_t *js, ant_value_t self, uint32_t kind, uint32_t count, uint32_t *state) {
  if (kind == WRAP_CONCAT) return concat_iter_step(js, self, count, state);

  ant_value_t source = js_get_slot(self, SLOT_DATA);
  ant_value_t cb = js_get_slot(self, SLOT_CTOR);
  ant_value_t next_fn = js_get_slot(self, SLOT_AUX);

  for (;;) {
    if (kind == WRAP_TAKE && count >= (vtype(cb) == kTypeNumber ? (uint32_t)Ant_Value_AsNumberUnchecked(cb) : 0)) {
      *state = WRAP_STATE_CLOSED;
      ant_value_t closed = wrap_iter_close(js, source);
      return is_err(closed) ? closed : Ant_Iterator_CreateResult(js, Ant_Value_Undefined, true);
    }

    if (kind == WRAP_FLATMAP) {
    ant_value_t inner = js_get_slot(self, SLOT_ENTRIES);
    
    if (vtype(inner) != kTypeUndefined) {
      ant_value_t inner_next = iterator_get_interned(js, inner, js->intern.next, "next", 4);
      if (is_err(inner_next)) return wrap_iter_close_after(js, source, inner_next);

      ant_value_t inner_step = sv_vm_call(js->vm, js, inner_next, inner, NULL, 0, NULL, Ant_Value_Undefined);
      if (is_err(inner_step)) return wrap_iter_close_after(js, source, inner_step);

      ant_value_t inner_done = iterator_get_interned(js, inner_step, js->intern.done, "done", 4);
      if (is_err(inner_done)) return wrap_iter_close_after(js, source, inner_done);

      if (!js_truthy(js, inner_done)) {
        ant_value_t inner_value = iterator_get_interned(js, inner_step, js->intern.value, "value", 5);
        if (is_err(inner_value)) return wrap_iter_close_after(js, source, inner_value);
        return Ant_Iterator_CreateResult(js, inner_value, false);
      }
      
      js_set_slot(self, SLOT_ENTRIES, Ant_Value_Undefined);
    }}

    ant_value_t step = sv_call_value(js, next_fn, source, NULL, 0);

    if (is_err(step)) return step;
    ant_value_t done = iterator_get_interned(js, step, js->intern.done, "done", 4);
    if (is_err(done)) return done;
    
    if (js_truthy(js, done)) {
      *state = WRAP_STATE_CLOSED;
      return Ant_Iterator_CreateResult(js, Ant_Value_Undefined, true);
    }

    ant_value_t value = iterator_get_interned(js, step, js->intern.value, "value", 5);
    if (is_err(value)) return value;

    switch (kind) {
    case WRAP_MAP: {
      ant_value_t out_val = call_indexed_callback(js, cb, value, (double)count);
      if (is_err(out_val)) return wrap_iter_close_after(js, source, out_val);
      *state = iter_state_pack(kind, count + 1);
      return Ant_Iterator_CreateResult(js, out_val, false);
    }

    case WRAP_FILTER: {
      ant_value_t test = call_indexed_callback(js, cb, value, (double)count);
      if (is_err(test)) return wrap_iter_close_after(js, source, test);
      count++;
      *state = iter_state_pack(kind, count);
      if (js_truthy(js, test)) {
        return Ant_Iterator_CreateResult(js, value, false);
      }
      continue;
    }

    case WRAP_TAKE: {
      *state = iter_state_pack(kind, count + 1);
      return Ant_Iterator_CreateResult(js, value, false);
    }

    case WRAP_DROP: {
      uint32_t limit = (vtype(cb) == kTypeNumber) ? (uint32_t)Ant_Value_AsNumberUnchecked(cb) : 0;
      count++;
      *state = iter_state_pack(kind, count);
      if (count <= limit) continue;
      return Ant_Iterator_CreateResult(js, value, false);
    }

    case WRAP_FLATMAP: {
      ant_value_t mapped = call_indexed_callback(js, cb, value, (double)count);
      if (is_err(mapped)) return wrap_iter_close_after(js, source, mapped);
      count++;
      *state = iter_state_pack(kind, count);

      ant_value_t iter_fn = js_get_sym(js, mapped, js->sym.iterator_sym);
      if (!is_callable(iter_fn)) {
        return Ant_Iterator_CreateResult(js, mapped, false);
      }

      ant_value_t inner = sv_vm_call(js->vm, js, iter_fn, mapped, NULL, 0, NULL, Ant_Value_Undefined);
      if (is_err(inner)) return wrap_iter_close_after(js, source, inner);

      ant_value_t inner_next = iterator_get_interned(js, inner, js->intern.next, "next", 4);
      if (is_err(inner_next)) return wrap_iter_close_after(js, source, inner_next);

      ant_value_t inner_step = sv_vm_call(js->vm, js, inner_next, inner, NULL, 0, NULL, Ant_Value_Undefined);
      if (is_err(inner_step)) return wrap_iter_close_after(js, source, inner_step);

      ant_value_t inner_done = iterator_get_interned(js, inner_step, js->intern.done, "done", 4);
      if (is_err(inner_done)) return wrap_iter_close_after(js, source, inner_done);

      if (!js_truthy(js, inner_done)) {
        ant_value_t inner_value = iterator_get_interned(js, inner_step, js->intern.value, "value", 5);
        if (is_err(inner_value)) return wrap_iter_close_after(js, source, inner_value);
        js_set_slot_wb(js, self, SLOT_ENTRIES, inner);
        return Ant_Iterator_CreateResult(js, inner_value, false);
      }
      continue;
    }

    default: return Ant_Iterator_CreateResult(js, value, false);
    }
  }
}

static ant_value_t wrap_iter_next(ant_params_t) {
  uint32_t state;
  if (!wrap_iter_state(call_this, js->builtins.wrap_iter_proto, &state))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Iterator Helper.prototype.next called on an incompatible receiver");

  uint32_t kind = iter_state_kind(state);
  if (kind == WRAP_CLOSED) return Ant_Iterator_CreateResult(js, Ant_Value_Undefined, true);
  if (kind > WRAP_CLOSED) return js_mkerr_typed(js, JS_ERR_TYPE, "Iterator helper is already running");

  js_set_slot(call_this, SLOT_ITER_STATE, Ant_Value_FromNumber((double)WRAP_STATE_RUNNING));
  ant_value_t result = wrap_iter_step(js, call_this, kind, iter_state_index(state), &state);
  if (is_err(result)) state = WRAP_STATE_CLOSED;
  js_set_slot(call_this, SLOT_ITER_STATE, Ant_Value_FromNumber((double)state));

  return result;
}

static ant_value_t wrap_iter_return(ant_params_t) {
  uint32_t state;
  if (!wrap_iter_state(call_this, js->builtins.wrap_iter_proto, &state))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Iterator Helper.prototype.return called on an incompatible receiver");

  uint32_t kind = iter_state_kind(state);
  if (kind == WRAP_CLOSED) return Ant_Iterator_CreateResult(js, Ant_Value_Undefined, true);
  if (kind > WRAP_CLOSED) return js_mkerr_typed(js, JS_ERR_TYPE, "Iterator helper is already running");

  bool concat = kind == WRAP_CONCAT;
  ant_value_t source = concat ? Ant_Value_Undefined : js_get_slot(call_this, SLOT_DATA);
  ant_value_t inner = kind == WRAP_FLATMAP || concat ? js_get_slot(call_this, SLOT_ENTRIES) : Ant_Value_Undefined;

  js_set_slot(call_this, SLOT_ITER_STATE, Ant_Value_FromNumber((double)WRAP_STATE_CLOSED));
  if (vtype(inner) != kTypeUndefined) js_set_slot(call_this, SLOT_ENTRIES, Ant_Value_Undefined);

  ant_value_t status = wrap_iter_close(js, inner);
  status = wrap_iter_close_after(js, source, status);
  if (is_err(status)) return status;

  return Ant_Iterator_CreateResult(js, Ant_Value_Undefined, true);
}

static ant_value_t wrap_valid_next(ant_params_t) {
  uint32_t state;
  if (!wrap_iter_state(call_this, js->builtins.wrap_valid_iter_proto, &state) || state != WRAP_STATE_VALID)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Iterator wrapper next called on an incompatible receiver");

  return sv_call_value(js, js_get_slot(call_this, SLOT_AUX), js_get_slot(call_this, SLOT_DATA), NULL, 0);
}

static ant_value_t wrap_valid_return(ant_params_t) {
  uint32_t state;
  if (!wrap_iter_state(call_this, js->builtins.wrap_valid_iter_proto, &state) || state != WRAP_STATE_VALID)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Iterator wrapper return called on an incompatible receiver");

  ant_value_t source = js_get_slot(call_this, SLOT_DATA);
  ant_value_t return_fn = iterator_get_interned(js, source, js->intern.ret, "return", 6);
  
  if (is_err(return_fn)) return return_fn;
  if (vtype(return_fn) == kTypeUndefined) return Ant_Iterator_CreateResult(js, Ant_Value_Undefined, true);
  if (!is_callable(return_fn)) return js_mkerr_typed(js, JS_ERR_TYPE, "iterator.return is not a function");

  return sv_vm_call(js->vm, js, return_fn, source, NULL, 0, NULL, Ant_Value_Undefined);
}

static ant_value_t make_wrap_iter(
  ant_t *js, ant_value_t proto,
  ant_value_t source, ant_value_t next_fn,
  uint32_t state, ant_value_t cb
) {
  ant_value_t iter = Ant_Object_CreateBare(js);
  obj_extra_reserve(js_obj_ptr(iter), 3);
  
  js_set_proto_init(iter, proto);
  js_set_slot_wb(js, iter, SLOT_DATA, source);
  js_set_slot(iter, SLOT_ITER_STATE, Ant_Value_FromNumber((double)state));
  js_set_slot_wb(js, iter, SLOT_CTOR, cb);
  js_set_slot_wb(js, iter, SLOT_AUX, next_fn);
  
  return iter;
}

static ant_value_t iter_make_helper(ant_t *js, ant_value_t call_this, int kind, ant_value_t cb) {
  ant_value_t source = call_this;
  ant_value_t next_fn = iterator_get_interned(js, source, js->intern.next, "next", 4);
  if (is_err(next_fn)) return next_fn;

  if (!is_callable(next_fn)) {
    ant_value_t iter_fn = js_get_sym(js, call_this, js->sym.iterator_sym);
    if (is_err(iter_fn)) return iter_fn;
    if (!is_callable(iter_fn)) return js_mkerr_typed(js, JS_ERR_TYPE, "object is not iterable");

    source = sv_vm_call(js->vm, js, iter_fn, call_this, NULL, 0, NULL, Ant_Value_Undefined);
    if (is_err(source)) return source;

    next_fn = iterator_get_interned(js, source, js->intern.next, "next", 4);
    if (is_err(next_fn)) return next_fn;
  }

  return make_wrap_iter(js, js->builtins.wrap_iter_proto, source, next_fn, iter_state_pack((uint32_t)kind, 0), cb);
}

static ant_value_t iter_make_callable_helper(
  ant_native_params_t, ant_value_t call_this,
  int kind,
  const char *method
) {
  if (nargs < 1 || !is_callable(args[0]))
    return js_mkerr_typed(js, JS_ERR_TYPE, "%s requires a callable", method);
  return iter_make_helper(js, call_this, kind, args[0]);
}

static ant_value_t iter_make_count_helper(
  ant_native_params_t, ant_value_t call_this, int kind,
  const char *method
) {
  double limit = (nargs >= 1 && vtype(args[0]) == kTypeNumber) ? Ant_Value_AsNumberUnchecked(args[0]) : 0;
  if (limit < 0) return js_mkerr(js, "%s requires a non-negative number", method);
  return iter_make_helper(js, call_this, kind, Ant_Value_FromNumber(limit));
}

static ant_value_t iter_map(ant_params_t) {
  return iter_make_callable_helper(js, args, nargs, call_this, WRAP_MAP, "Iterator.prototype.map");
}

static ant_value_t iter_filter(ant_params_t) {
  return iter_make_callable_helper(js, args, nargs, call_this, WRAP_FILTER, "Iterator.prototype.filter");
}

static ant_value_t iter_take(ant_params_t) {
  return iter_make_count_helper(js, args, nargs, call_this, WRAP_TAKE, "Iterator.prototype.take");
}

static ant_value_t iter_drop(ant_params_t) {
  return iter_make_count_helper(js, args, nargs, call_this, WRAP_DROP, "Iterator.prototype.drop");
}

static ant_value_t iter_flatMap(ant_params_t) {
  return iter_make_callable_helper(js, args, nargs, call_this, WRAP_FLATMAP, "Iterator.prototype.flatMap");
}

static ant_value_t iter_every(ant_params_t) {
  if (nargs < 1 || !is_callable(args[0]))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Iterator.prototype.every requires a callable");
  ant_value_t fn = args[0];

  iterator_t it;
  if (!js_iter_open(js, call_this, &it))
    return Ant_Exception_Pending(js) ? Ant_Exception_Current(js)
      : js_mkerr_typed(js, JS_ERR_TYPE, "object is not iterable");

  ant_value_t value;
  uint32_t counter = 0;
  while (js_iter_next(js, &it, &value)) {
    ant_value_t test = call_indexed_callback(js, fn, value, (double)counter++);
    if (is_err(test)) { js_iter_close(js, &it); return test; }
    if (!js_truthy(js, test)) {
      js_iter_close(js, &it);
      return Ant_Exception_Pending(js) ? Ant_Exception_Current(js) : Ant_Value_False;
    }
  }
  return Ant_Exception_Pending(js) ? Ant_Exception_Current(js) : Ant_Value_True;
}

static ant_value_t iter_some(ant_params_t) {
  if (nargs < 1 || !is_callable(args[0]))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Iterator.prototype.some requires a callable");
  ant_value_t fn = args[0];

  iterator_t it;
  if (!js_iter_open(js, call_this, &it))
    return Ant_Exception_Pending(js) ? Ant_Exception_Current(js)
      : js_mkerr_typed(js, JS_ERR_TYPE, "object is not iterable");

  ant_value_t value;
  uint32_t counter = 0;
  while (js_iter_next(js, &it, &value)) {
    ant_value_t test = call_indexed_callback(js, fn, value, (double)counter++);
    if (is_err(test)) { js_iter_close(js, &it); return test; }
    if (js_truthy(js, test)) {
      js_iter_close(js, &it);
      return Ant_Exception_Pending(js) ? Ant_Exception_Current(js) : Ant_Value_True;
    }
  }
  return Ant_Exception_Pending(js) ? Ant_Exception_Current(js) : Ant_Value_False;
}

static ant_value_t iter_find(ant_params_t) {
  if (nargs < 1 || !is_callable(args[0]))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Iterator.prototype.find requires a callable");
  ant_value_t fn = args[0];

  iterator_t it;
  if (!js_iter_open(js, call_this, &it))
    return Ant_Exception_Pending(js) ? Ant_Exception_Current(js)
      : js_mkerr_typed(js, JS_ERR_TYPE, "object is not iterable");

  ant_value_t value;
  uint32_t counter = 0;
  while (js_iter_next(js, &it, &value)) {
    ant_value_t test = call_indexed_callback(js, fn, value, (double)counter++);
    if (is_err(test)) { js_iter_close(js, &it); return test; }
    if (js_truthy(js, test)) {
      js_iter_close(js, &it);
      return Ant_Exception_Pending(js) ? Ant_Exception_Current(js) : value;
    }
  }
  return Ant_Exception_Pending(js) ? Ant_Exception_Current(js) : Ant_Value_Undefined;
}

static ant_value_t iter_forEach(ant_params_t) {
  if (nargs < 1 || !is_callable(args[0]))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Iterator.prototype.forEach requires a callable");
  ant_value_t fn = args[0];

  iterator_t it;
  if (!js_iter_open(js, call_this, &it))
    return Ant_Exception_Pending(js) ? Ant_Exception_Current(js)
      : js_mkerr_typed(js, JS_ERR_TYPE, "object is not iterable");

  ant_value_t value;
  uint32_t counter = 0;
  while (js_iter_next(js, &it, &value)) {
    ant_value_t r = call_indexed_callback(js, fn, value, (double)counter++);
    if (is_err(r)) { js_iter_close(js, &it); return r; }
  }
  return Ant_Exception_Pending(js) ? Ant_Exception_Current(js) : Ant_Value_Undefined;
}

static ant_value_t iter_reduce(ant_params_t) {
  if (nargs < 1 || !is_callable(args[0]))
    return js_mkerr_typed(js, JS_ERR_TYPE, "Iterator.prototype.reduce requires a callable");
  ant_value_t fn = args[0];
  bool has_init = (nargs >= 2);

  iterator_t it;
  if (!js_iter_open(js, call_this, &it))
    return Ant_Exception_Pending(js) ? Ant_Exception_Current(js)
      : js_mkerr_typed(js, JS_ERR_TYPE, "object is not iterable");

  ant_value_t acc = has_init ? args[1] : Ant_Value_Undefined;
  bool first = !has_init;
  ant_value_t value;
  uint32_t counter = 0;

  while (js_iter_next(js, &it, &value)) {
    if (first) { acc = value; first = false; counter++; continue; }
    ant_value_t call_args[3] = { acc, value, Ant_Value_FromNumber((double)counter++) };
    acc = sv_vm_call(js->vm, js, fn, Ant_Value_Undefined, call_args, 3, NULL, Ant_Value_Undefined);
    if (is_err(acc)) { js_iter_close(js, &it); return acc; }
  }

  if (Ant_Exception_Pending(js)) return Ant_Exception_Current(js);
  if (first)
    return js_mkerr_typed(js, JS_ERR_TYPE, "reduce of empty iterator with no initial value");
  return acc;
}

static ant_value_t iter_toArray(ant_params_t) {
  iterator_t it;
  if (!js_iter_open(js, call_this, &it))
    return Ant_Exception_Pending(js) ? Ant_Exception_Current(js)
      : js_mkerr_typed(js, JS_ERR_TYPE, "object is not iterable");

  ant_value_t arr = Ant_Array_Create(js);
  ant_value_t value;
  while (js_iter_next(js, &it, &value))
    js_arr_push(js, arr, value);

  return Ant_Exception_Pending(js) ? Ant_Exception_Current(js) : arr;
}

static bool iter_inherits(ant_t *js, ant_value_t value, ant_value_t proto) {
  for (int depth = 0; depth < MAX_PROTO_CHAIN_DEPTH; depth++) {
    value = vtype(value) == kTypeObject ? ant_object_proto(js_obj_ptr(value)) : js_get_proto(js, value);
    if (value == proto) return true;
    if (!is_object_type(value)) return false;
  }
  return false;
}

static ant_value_t iter_from(ant_params_t) {
  ant_value_t iterator = nargs > 0 ? args[0] : Ant_Value_Undefined;
  if (!is_object_type(iterator) && vtype(iterator) != kTypeString)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Iterator.from requires an object or a string");

  ant_value_t iter_fn = js_get_sym(js, iterator, js->sym.iterator_sym);
  if (is_err(iter_fn)) return iter_fn;

  if (vtype(iter_fn) != kTypeUndefined && vtype(iter_fn) != kTypeNull) {
    if (!is_callable(iter_fn)) return js_mkerr_typed(js, JS_ERR_TYPE, "object is not iterable");
    iterator = sv_vm_call(js->vm, js, iter_fn, iterator, NULL, 0, NULL, Ant_Value_Undefined);
    if (is_err(iterator)) return iterator;
  }

  if (!is_object_type(iterator))
    return js_mkerr_typed(js, JS_ERR_TYPE, "iterator is not an object");

  ant_value_t next = iterator_get_interned(js, iterator, js->intern.next, "next", 4);
  if (is_err(next)) return next;

  if (iter_inherits(js, iterator, js->sym.iterator_proto)) return iterator;
  return make_wrap_iter(js, js->builtins.wrap_valid_iter_proto, iterator, next, WRAP_STATE_VALID, Ant_Value_Undefined);
}

static ant_value_t iter_concat(ant_params_t) {
  GC_ROOT_SCOPE(mark, js);
  ant_value_t items = Ant_Array_Create(js);
  GC_ROOT_PIN(js, items);

  for (int i = 0; i < nargs; i++) {
    ant_value_t method = is_object_type(args[i])
      ? js_get_sym(js, args[i], js->sym.iterator_sym)
      : js_mkerr_typed(js, JS_ERR_TYPE, "Iterator.concat requires iterable objects");

    if (!is_err(method) && !is_callable(method))
      method = js_mkerr_typed(js, JS_ERR_TYPE, "Iterator.concat: object is not iterable");

    if (is_err(method)) return method;

    js_arr_push(js, items, args[i]);
    js_arr_push(js, items, method);
  }

  ant_value_t iterator = make_wrap_iter(
    js, js->builtins.wrap_iter_proto, items, Ant_Value_Undefined,
    iter_state_pack(WRAP_CONCAT, 0), Ant_Value_Undefined
  );

  return iterator;
}

static ant_value_t iter_ctor(ant_params_t) {
  if (vtype(call_new_target) == kTypeUndefined)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Iterator is not directly constructable");
    
  ant_value_t obj = Ant_Object_CreateBare(js);
  ant_value_t proto = js_instance_proto_from_new_target(js, js->sym.iterator_proto, call_new_target);
  if (is_object_type(proto)) js_set_proto_init(obj, proto);
  
  return obj;
}

static ant_value_t async_iter_ctor(ant_params_t) {
  if (vtype(call_new_target) == kTypeUndefined)
    return js_mkerr_typed(js, JS_ERR_TYPE, "AsyncIterator constructor requires 'new'");

  ant_value_t obj = Ant_Object_CreateBare(js);
  ant_value_t proto = js_instance_proto_from_new_target(js, js->sym.async_iterator_proto, call_new_target);
  if (is_object_type(proto)) js_set_proto_init(obj, proto);
  
  return obj;
}


static inline ant_value_t fulfilled_promise(ant_t *js, ant_value_t value) {
  ant_value_t promise = js_mkpromise(js);
  js_resolve_promise(js, promise, value);
  return promise;
}

static void async_iter_reject(ant_t *js, ant_value_t promise, ant_value_t reason) {
  if (is_err(reason)) reason = js_take_thrown(js, reason);
  js_reject_promise(js, promise, reason);
}

static inline ant_value_t rejected_promise(ant_t *js, ant_value_t reason) {
  ant_value_t promise = js_mkpromise(js);
  async_iter_reject(js, promise, reason);
  return promise;
}

static inline ant_value_t promise_from_call_result(ant_t *js, ant_value_t result) {
  if (vtype(result) == kTypePromise) return result;
  if (is_err(result)) return rejected_promise(js, result);
  return fulfilled_promise(js, result);
}

static ant_value_t async_iter_call_method(
  ant_t *js, ant_value_t receiver,
  const char *name, ant_args_t, bool *missing
) {
  ant_value_t fn = iterator_get_method(js, receiver, name, strlen(name));
  if (is_err(fn)) {
    if (missing) *missing = false;
    return fn;
  }

  if (missing) *missing = !is_callable(fn);
  if (!is_callable(fn)) return Ant_Value_Undefined;

  return sv_vm_call(js->vm, js, fn, receiver, args, nargs, NULL, Ant_Value_Undefined);
}

static ant_value_t make_async_wrap_iter(ant_t *js, ant_value_t source, int kind, ant_value_t cb) {
  ant_value_t next_fn = iterator_get_interned(js, source, js->intern.next, "next", 4);
  if (is_err(next_fn)) return next_fn;

  ant_value_t iter = Ant_Object_CreateBare(js);
  obj_extra_reserve(js_obj_ptr(iter), 4);

  js_set_proto_init(iter, kind <= WRAP_FLATMAP ? js->builtins.async_wrap_iter_proto : js->builtins.async_wrap_valid_iter_proto);
  js_set_slot_wb(js, iter, SLOT_DATA, source);
  js_set_slot(iter, SLOT_ITER_STATE, Ant_Value_FromNumber((double)iter_state_pack(kind, 0)));
  js_set_slot_wb(js, iter, SLOT_CTOR, cb);
  js_set_slot(iter, SLOT_ENTRIES, Ant_Value_Undefined);
  js_set_slot_wb(js, iter, SLOT_AUX, next_fn);
  return iter;
}

static ant_value_t async_wrap_advance(
  ant_t *js,
  ant_value_t iter,
  ant_value_t promise
);

static ant_value_t async_wrap_handle_step(
  ant_t *js,
  ant_value_t iter,
  ant_value_t promise,
  ant_value_t step
);

static ant_value_t async_wrap_handle_callback_result(
  ant_t *js,
  ant_value_t iter,
  ant_value_t promise,
  uint32_t kind,
  ant_value_t value,
  ant_value_t result
);

static inline uint32_t async_wrap_kind(ant_value_t iter) {
  ant_value_t state_v = js_get_slot(iter, SLOT_ITER_STATE);
  return vtype(state_v) == kTypeNumber ? iter_state_kind((uint32_t)Ant_Value_AsNumberUnchecked(state_v)) : WRAP_PASS;
}

static bool async_wrap_mark_closed(ant_value_t iter) {
  if (async_wrap_kind(iter) > WRAP_FLATMAP) return false;
  js_set_slot(iter, SLOT_ITER_STATE, Ant_Value_FromNumber((double)WRAP_STATE_CLOSED));
  js_set_slot(iter, SLOT_ENTRIES, Ant_Value_Undefined);
  return true;
}

static void async_wrap_fail(ant_t *js, ant_value_t iter, ant_value_t promise, ant_value_t reason) {
  async_wrap_mark_closed(iter);
  async_iter_reject(js, promise, reason);
}

static ant_value_t async_wrap_on_close(ant_params_t) {
  ant_value_t state = js_func_data(call_func);
  ant_value_t promise = js_get_slot(state, SLOT_CTOR);
  
  if (js_get_slot(state, SLOT_DATA) == Ant_Value_True) js_reject_promise(js, promise, js_get_slot(state, SLOT_AUX));
  else js_resolve_promise(js, promise, Ant_Iterator_CreateResult(js, Ant_Value_Undefined, true));
  
  return Ant_Value_Undefined;
}

static ant_value_t async_wrap_on_close_reject(ant_params_t) {
  ant_value_t state = js_func_data(call_func);
  ant_value_t promise = js_get_slot(state, SLOT_CTOR);
  
  if (js_get_slot(state, SLOT_DATA) == Ant_Value_True) js_reject_promise(js, promise, js_get_slot(state, SLOT_AUX));
  else js_reject_promise(js, promise, nargs > 0 ? args[0] : Ant_Value_Undefined);
  
  return Ant_Value_Undefined;
}

static void async_wrap_close(ant_t *js, ant_value_t source, ant_value_t promise, ant_value_t reason, bool failed) {
  if (failed && is_err(reason)) reason = js_take_thrown(js, reason);

  bool missing = false;
  ant_value_t result = async_iter_call_method(js, source, "return", NULL, 0, &missing);
  result = js_promise_adopt_thenable(js, result);

  if (!missing && is_err(result)) {
    if (!failed) {
      async_iter_reject(js, promise, result);
      return;
    }
    js_take_thrown(js, result);
  } else if (!missing && vtype(result) == kTypePromise) {
    ant_value_t state = Ant_Object_CreateBare(js);
    js_set_slot_wb(js, state, SLOT_CTOR, promise);
    js_set_slot_wb(js, state, SLOT_AUX, reason);
    js_set_slot(state, SLOT_DATA, failed ? Ant_Value_True : Ant_Value_False);
    
    ant_value_t on_resolve = js_heavy_mkfun(js, async_wrap_on_close, state);
    ant_value_t on_reject = js_heavy_mkfun(js, async_wrap_on_close_reject, state);
    ant_value_t then_result = js_promise_then(js, result, on_resolve, on_reject);
    
    if (is_err(then_result)) async_iter_reject(js, promise, then_result);
    else promise_mark_handled(then_result);
    return;
  }

  if (failed) js_reject_promise(js, promise, reason);
  else js_resolve_promise(js, promise, Ant_Iterator_CreateResult(js, Ant_Value_Undefined, true));
}

static void async_wrap_abort(ant_t *js, ant_value_t iter, ant_value_t promise, ant_value_t reason) {
  if (!async_wrap_mark_closed(iter)) {
    async_iter_reject(js, promise, reason);
    return;
  }
  async_wrap_close(js, js_get_slot(iter, SLOT_DATA), promise, reason, true);
}

static ant_value_t async_wrap_on_abort(ant_params_t) {
  ant_value_t state = js_func_data(call_func);
  async_wrap_abort(js, js_get_slot(state, SLOT_DATA), js_get_slot(state, SLOT_CTOR), nargs > 0 ? args[0] : Ant_Value_Undefined);
  return Ant_Value_Undefined;
}

static ant_value_t async_wrap_on_step(ant_params_t) {
  ant_value_t state = js_func_data(call_func);
  ant_value_t iter = js_get_slot(state, SLOT_DATA);
  ant_value_t promise = js_get_slot(state, SLOT_CTOR);
  ant_value_t step = nargs > 0 ? args[0] : Ant_Value_Undefined;
  return async_wrap_handle_step(js, iter, promise, step);
}

static ant_value_t async_wrap_on_reject(ant_params_t) {
  ant_value_t state = js_func_data(call_func);
  ant_value_t promise = js_get_slot(state, SLOT_CTOR);
  ant_value_t iter = js_get_slot(state, SLOT_DATA);
  if (is_object_type(iter)) async_wrap_mark_closed(iter);
  async_iter_reject(js, promise, nargs > 0 ? args[0] : Ant_Value_Undefined);
  return Ant_Value_Undefined;
}

static ant_value_t async_wrap_on_callback(ant_params_t) {
  ant_value_t state = js_func_data(call_func);
  ant_value_t iter = js_get_slot(state, SLOT_DATA);
  ant_value_t promise = js_get_slot(state, SLOT_CTOR);
  uint32_t kind = (uint32_t)Ant_Value_AsNumberUnchecked(js_get_slot(state, SLOT_ITER_STATE));
  ant_value_t value = js_get_slot(state, SLOT_AUX);
  ant_value_t result = nargs > 0 ? args[0] : Ant_Value_Undefined;
  return async_wrap_handle_callback_result(js, iter, promise, kind, value, result);
}

static ant_value_t async_wrap_on_sync_value(ant_params_t) {
  ant_value_t state = js_func_data(call_func);
  ant_value_t promise = js_get_slot(state, SLOT_CTOR);
  bool done = js_truthy(js, js_get_slot(state, SLOT_AUX));
  ant_value_t value = nargs > 0 ? args[0] : Ant_Value_Undefined;
  js_resolve_promise(js, promise, Ant_Iterator_CreateResult(js, value, done));
  return Ant_Value_Undefined;
}

static bool async_wrap_chain_step(ant_t *js, ant_value_t iter, ant_value_t promise, ant_value_t next_result) {
  if (is_err(next_result)) {
    async_wrap_fail(js, iter, promise, next_result);
    return true;
  }

  next_result = js_promise_adopt_thenable(js, next_result);
  if (vtype(next_result) != kTypePromise) {
    async_wrap_handle_step(js, iter, promise, next_result);
    return true;
  }

  ant_value_t state = Ant_Object_CreateBare(js);
  obj_extra_reserve(js_obj_ptr(state), 1);
  js_set_slot_wb(js, state, SLOT_DATA, iter);
  js_set_slot_wb(js, state, SLOT_CTOR, promise);
  
  ant_value_t on_resolve = js_heavy_mkfun(js, async_wrap_on_step, state);
  ant_value_t on_reject = js_heavy_mkfun(js, async_wrap_on_reject, state);
  ant_value_t then_result = js_promise_then(js, next_result, on_resolve, on_reject);
  
  if (is_err(then_result)) async_iter_reject(js, promise, then_result);
  else promise_mark_handled(then_result);
  
  return true;
}

static ant_value_t async_wrap_handle_inner_step(
  ant_t *js,
  ant_value_t iter,
  ant_value_t promise,
  ant_value_t step
) {
  if (!is_object_type(step)) {
    async_wrap_abort(js, iter, promise, js_mkerr_typed(js, JS_ERR_TYPE, "iterator result is not an object"));
    return Ant_Value_Undefined;
  }

  ant_value_t done = iterator_get_interned(js, step, js->intern.done, "done", 4);
  if (is_err(done)) {
    async_wrap_abort(js, iter, promise, done);
    return Ant_Value_Undefined;
  }

  if (!js_truthy(js, done)) {
    ant_value_t value = iterator_get_interned(js, step, js->intern.value, "value", 5);
    if (is_err(value)) async_wrap_abort(js, iter, promise, value);
    else js_resolve_promise(js, promise, Ant_Iterator_CreateResult(js, value, false));
    return Ant_Value_Undefined;
  }

  js_set_slot(iter, SLOT_ENTRIES, Ant_Value_Undefined);
  async_wrap_advance(js, iter, promise);
  return Ant_Value_Undefined;
}

static ant_value_t async_wrap_on_inner_step(ant_params_t) {
  ant_value_t state = js_func_data(call_func);
  ant_value_t iter = js_get_slot(state, SLOT_DATA);
  ant_value_t promise = js_get_slot(state, SLOT_CTOR);
  ant_value_t step = nargs > 0 ? args[0] : Ant_Value_Undefined;
  return async_wrap_handle_inner_step(js, iter, promise, step);
}

static ant_value_t async_wrap_advance_inner(ant_t *js, ant_value_t iter, ant_value_t promise) {
  ant_value_t inner = js_get_slot(iter, SLOT_ENTRIES);
  if (vtype(inner) == kTypeUndefined || vtype(inner) == kTypeNull) return async_wrap_advance(js, iter, promise);

  bool missing = false;
  ant_value_t next_result = async_iter_call_method(js, inner, "next", NULL, 0, &missing);
  if (missing) {
    js_set_slot(iter, SLOT_ENTRIES, Ant_Value_Undefined);
    return async_wrap_advance(js, iter, promise);
  }

  if (is_err(next_result)) {
    async_wrap_abort(js, iter, promise, next_result);
    return Ant_Value_Undefined;
  }

  next_result = js_promise_adopt_thenable(js, next_result);
  if (vtype(next_result) == kTypePromise) {
    ant_value_t state = Ant_Object_CreateBare(js);
    obj_extra_reserve(js_obj_ptr(state), 1);
    js_set_slot_wb(js, state, SLOT_DATA, iter);
    js_set_slot_wb(js, state, SLOT_CTOR, promise);
    
    ant_value_t on_resolve = js_heavy_mkfun(js, async_wrap_on_inner_step, state);
    ant_value_t on_reject = js_heavy_mkfun(js, async_wrap_on_abort, state);
    ant_value_t then_result = js_promise_then(js, next_result, on_resolve, on_reject);
    
    if (is_err(then_result)) async_iter_reject(js, promise, then_result);
    else promise_mark_handled(then_result);
    
    return Ant_Value_Undefined;
  }

  return async_wrap_handle_inner_step(js, iter, promise, next_result);
}

static ant_value_t async_wrap_handle_step(
  ant_t *js,
  ant_value_t iter,
  ant_value_t promise,
  ant_value_t step
) {
  if (!is_object_type(step)) {
    async_wrap_fail(js, iter, promise, js_mkerr_typed(js, JS_ERR_TYPE, "iterator result is not an object"));
    return Ant_Value_Undefined;
  }

  ant_value_t done_value = iterator_get_interned(js, step, js->intern.done, "done", 4);
  if (is_err(done_value)) {
    async_wrap_fail(js, iter, promise, done_value);
    return Ant_Value_Undefined;
  }

  bool done = js_truthy(js, done_value);
  ant_value_t state_v = js_get_slot(iter, SLOT_ITER_STATE);
  
  uint32_t state = (vtype(state_v) == kTypeNumber) ? (uint32_t)Ant_Value_AsNumberUnchecked(state_v) : 0;
  uint32_t kind = iter_state_kind(state);
  uint32_t count = iter_state_index(state);

  if (kind == WRAP_CLOSED || (done && kind != WRAP_FROM_SYNC)) {
    async_wrap_mark_closed(iter);
    js_resolve_promise(js, promise, Ant_Iterator_CreateResult(js, Ant_Value_Undefined, true));
    return Ant_Value_Undefined;
  }

  ant_value_t value = iterator_get_interned(js, step, js->intern.value, "value", 5);

  if (is_err(value)) {
    async_wrap_fail(js, iter, promise, value);
    return Ant_Value_Undefined;
  }

  if (kind == WRAP_FROM_SYNC) value = js_promise_adopt_thenable(js, value);
  
  if (kind == WRAP_FROM_SYNC && vtype(value) == kTypePromise) {
    ant_value_t state_obj = Ant_Object_CreateBare(js);
    obj_extra_reserve(js_obj_ptr(state_obj), 2);
    js_set_slot_wb(js, state_obj, SLOT_CTOR, promise);
    js_set_slot_wb(js, state_obj, SLOT_AUX, done ? Ant_Value_True : Ant_Value_False);
    
    ant_value_t on_resolve = js_heavy_mkfun(js, async_wrap_on_sync_value, state_obj);
    ant_value_t on_reject = js_heavy_mkfun(js, async_wrap_on_reject, state_obj);
    ant_value_t then_result = js_promise_then(js, value, on_resolve, on_reject);
    
    if (is_err(then_result)) async_iter_reject(js, promise, then_result);
    else promise_mark_handled(then_result);
    
    return Ant_Value_Undefined;
  }

  if (done) {
    js_resolve_promise(js, promise, Ant_Iterator_CreateResult(js, value, true));
    return Ant_Value_Undefined;
  }

  ant_value_t cb = js_get_slot(iter, SLOT_CTOR);

  switch (kind) {
  case WRAP_MAP: {
    ant_value_t mapped = call_indexed_callback(js, cb, value, (double)count);
    if (is_err(mapped)) {
      async_wrap_abort(js, iter, promise, mapped);
      return Ant_Value_Undefined;
    }
    js_set_slot(iter, SLOT_ITER_STATE, Ant_Value_FromNumber((double)iter_state_pack(kind, count + 1)));
    return async_wrap_handle_callback_result(js, iter, promise, kind, value, mapped);
  }

  case WRAP_FILTER: {
    ant_value_t test = call_indexed_callback(js, cb, value, (double)count);
    if (is_err(test)) {
      async_wrap_abort(js, iter, promise, test);
      return Ant_Value_Undefined;
    }
    js_set_slot(iter, SLOT_ITER_STATE, Ant_Value_FromNumber((double)iter_state_pack(kind, count + 1)));
    return async_wrap_handle_callback_result(js, iter, promise, kind, value, test);
  }

  case WRAP_TAKE:
    js_set_slot(iter, SLOT_ITER_STATE, Ant_Value_FromNumber((double)iter_state_pack(kind, count + 1)));
    js_resolve_promise(js, promise, Ant_Iterator_CreateResult(js, value, false));
    return Ant_Value_Undefined;

  case WRAP_DROP: {
    double limit = (vtype(cb) == kTypeNumber) ? Ant_Value_AsNumberUnchecked(cb) : 0;
    js_set_slot(iter, SLOT_ITER_STATE, Ant_Value_FromNumber((double)iter_state_pack(kind, count + 1)));
    if ((double)(count + 1) <= limit) async_wrap_advance(js, iter, promise);
    else js_resolve_promise(js, promise, Ant_Iterator_CreateResult(js, value, false));
    return Ant_Value_Undefined;
  }

  case WRAP_FLATMAP: {
    ant_value_t mapped = call_indexed_callback(js, cb, value, (double)count);
    if (is_err(mapped)) {
      async_wrap_abort(js, iter, promise, mapped);
      return Ant_Value_Undefined;
    }
    js_set_slot(iter, SLOT_ITER_STATE, Ant_Value_FromNumber((double)iter_state_pack(kind, count + 1)));
    return async_wrap_handle_callback_result(js, iter, promise, kind, value, mapped);
  }

  default:
    js_resolve_promise(js, promise, Ant_Iterator_CreateResult(js, value, false));
    return Ant_Value_Undefined;
  }
}

static ant_value_t async_wrap_handle_callback_result(
  ant_t *js,
  ant_value_t iter,
  ant_value_t promise,
  uint32_t kind,
  ant_value_t value,
  ant_value_t result
) {
  result = js_promise_adopt_thenable(js, result);
  if (vtype(result) == kTypePromise) {
    ant_value_t state = Ant_Object_CreateBare(js);
    obj_extra_reserve(js_obj_ptr(state), 3);
    
    js_set_slot_wb(js, state, SLOT_DATA, iter);
    js_set_slot_wb(js, state, SLOT_CTOR, promise);
    js_set_slot_wb(js, state, SLOT_ITER_STATE, Ant_Value_FromNumber((double)kind));
    js_set_slot_wb(js, state, SLOT_AUX, value);
    
    ant_value_t on_resolve = js_heavy_mkfun(js, async_wrap_on_callback, state);
    ant_value_t on_reject = js_heavy_mkfun(js, async_wrap_on_abort, state);
    ant_value_t then_result = js_promise_then(js, result, on_resolve, on_reject);
    
    if (is_err(then_result)) async_iter_reject(js, promise, then_result);
    else promise_mark_handled(then_result);
    
    return Ant_Value_Undefined;
  }

  if (kind == WRAP_MAP) {
    js_resolve_promise(js, promise, Ant_Iterator_CreateResult(js, result, false));
    return Ant_Value_Undefined;
  }

  if (kind == WRAP_FILTER) {
    if (js_truthy(js, result)) js_resolve_promise(js, promise, Ant_Iterator_CreateResult(js, value, false));
    else async_wrap_advance(js, iter, promise);
    return Ant_Value_Undefined;
  }

  if (kind == WRAP_FLATMAP) {
    ant_value_t iter_fn = js_get_sym(js, result, js->sym.asyncIterator_sym);
    if (!is_callable(iter_fn)) iter_fn = js_get_sym(js, result, js->sym.iterator_sym);
    if (!is_callable(iter_fn)) {
      js_resolve_promise(js, promise, Ant_Iterator_CreateResult(js, result, false));
      return Ant_Value_Undefined;
    }

    ant_value_t inner = sv_vm_call(js->vm, js, iter_fn, result, NULL, 0, NULL, Ant_Value_Undefined);
    if (is_err(inner)) {
      async_wrap_abort(js, iter, promise, inner);
      return Ant_Value_Undefined;
    }
    js_set_slot_wb(js, iter, SLOT_ENTRIES, inner);
    return async_wrap_advance_inner(js, iter, promise);
  }

  js_resolve_promise(js, promise, Ant_Iterator_CreateResult(js, result, false));
  return Ant_Value_Undefined;
}

static ant_value_t async_wrap_advance(ant_t *js, ant_value_t iter, ant_value_t promise) {
  ant_value_t state_v = js_get_slot(iter, SLOT_ITER_STATE);
  uint32_t state = (vtype(state_v) == kTypeNumber) ? (uint32_t)Ant_Value_AsNumberUnchecked(state_v) : 0;
  uint32_t kind = iter_state_kind(state);
  ant_value_t cb = js_get_slot(iter, SLOT_CTOR);

  if (kind == WRAP_TAKE) {
    double limit = (vtype(cb) == kTypeNumber) ? Ant_Value_AsNumberUnchecked(cb) : 0;
    if ((double)iter_state_index(state) >= limit) {
      async_wrap_mark_closed(iter);
      async_wrap_close(js, js_get_slot(iter, SLOT_DATA), promise, Ant_Value_Undefined, false);
      return Ant_Value_Undefined;
    }
  }

  if (kind == WRAP_FLATMAP && vtype(js_get_slot(iter, SLOT_ENTRIES)) != kTypeUndefined)
    return async_wrap_advance_inner(js, iter, promise);

  ant_value_t source = js_get_slot(iter, SLOT_DATA);
  ant_value_t next_fn = js_get_slot(iter, SLOT_AUX);
  
  if (!is_callable(next_fn)) async_wrap_fail(js, iter, promise, js_mkerr_typed(js, JS_ERR_TYPE, "object is not async iterable"));
  else async_wrap_chain_step(js, iter, promise, sv_vm_call(js->vm, js, next_fn, source, NULL, 0, NULL, Ant_Value_Undefined));
  return Ant_Value_Undefined;
}

static ant_value_t async_wrap_next(ant_params_t) {
  (void)args; (void)nargs;
  if (async_wrap_kind(call_this) == WRAP_CLOSED)
    return fulfilled_promise(js, Ant_Iterator_CreateResult(js, Ant_Value_Undefined, true));

  ant_value_t promise = js_mkpromise(js);
  async_wrap_advance(js, call_this, promise);
  return promise;
}

static ant_value_t async_wrap_on_inner_close(ant_params_t) {
  ant_value_t state = js_func_data(call_func);
  async_wrap_close(js, js_get_slot(state, SLOT_DATA), js_get_slot(state, SLOT_CTOR), Ant_Value_Undefined, false);
  return Ant_Value_Undefined;
}

static ant_value_t async_wrap_on_inner_close_reject(ant_params_t) {
  ant_value_t state = js_func_data(call_func);
  ant_value_t reason = nargs > 0 ? args[0] : Ant_Value_Undefined;
  async_wrap_close(js, js_get_slot(state, SLOT_DATA), js_get_slot(state, SLOT_CTOR), reason, true);
  return Ant_Value_Undefined;
}

static ant_value_t async_wrap_helper_return(ant_t *js, ant_value_t iter) {
  ant_value_t source = js_get_slot(iter, SLOT_DATA);
  ant_value_t inner = js_get_slot(iter, SLOT_ENTRIES);
  ant_value_t promise = js_mkpromise(js);
  async_wrap_mark_closed(iter);

  bool missing = true;
  ant_value_t result = Ant_Value_Undefined;
  if (is_object_type(inner)) result = async_iter_call_method(js, inner, "return", NULL, 0, &missing);

  if (!missing && is_err(result)) {
    async_wrap_close(js, source, promise, result, true);
    return promise;
  }

  result = js_promise_adopt_thenable(js, result);
  if (!missing && vtype(result) == kTypePromise) {
    ant_value_t state = Ant_Object_CreateBare(js);
    js_set_slot_wb(js, state, SLOT_CTOR, promise);
    js_set_slot_wb(js, state, SLOT_DATA, source);
    
    ant_value_t on_resolve = js_heavy_mkfun(js, async_wrap_on_inner_close, state);
    ant_value_t on_reject = js_heavy_mkfun(js, async_wrap_on_inner_close_reject, state);
    ant_value_t then_result = js_promise_then(js, result, on_resolve, on_reject);
    
    if (is_err(then_result)) async_iter_reject(js, promise, then_result);
    else promise_mark_handled(then_result);
    
    return promise;
  }

  async_wrap_close(js, source, promise, Ant_Value_Undefined, false);
  return promise;
}

static ant_value_t async_wrap_return(ant_params_t) {
  uint32_t kind = async_wrap_kind(call_this);
  if (kind == WRAP_CLOSED) return fulfilled_promise(js, Ant_Iterator_CreateResult(js, Ant_Value_Undefined, true));
  if (kind <= WRAP_FLATMAP) return async_wrap_helper_return(js, call_this);

  ant_value_t source = js_get_slot(call_this, SLOT_DATA);
  bool missing = false;
  ant_value_t result = async_iter_call_method(js, source, "return", args, nargs, &missing);
  if (missing) return fulfilled_promise(js, Ant_Iterator_CreateResult(js, nargs > 0 ? args[0] : Ant_Value_Undefined, true));
  ant_value_t state_v = js_get_slot(call_this, SLOT_ITER_STATE);
  uint32_t state = (vtype(state_v) == kTypeNumber) ? (uint32_t)Ant_Value_AsNumberUnchecked(state_v) : 0;
  if (iter_state_kind(state) == WRAP_FROM_SYNC) {
    ant_value_t promise = js_mkpromise(js);
    async_wrap_chain_step(js, call_this, promise, result);
    return promise;
  }
  return promise_from_call_result(js, result);
}

static ant_value_t async_wrap_throw(ant_params_t) {
  ant_value_t source = js_get_slot(call_this, SLOT_DATA);
  bool missing = false;
  ant_value_t result = async_iter_call_method(js, source, "throw", args, nargs, &missing);
  if (missing) return rejected_promise(js, nargs > 0 ? args[0] : Ant_Value_Undefined);
  ant_value_t state_v = js_get_slot(call_this, SLOT_ITER_STATE);
  uint32_t state = (vtype(state_v) == kTypeNumber) ? (uint32_t)Ant_Value_AsNumberUnchecked(state_v) : 0;
  if (iter_state_kind(state) == WRAP_FROM_SYNC) {
    ant_value_t promise = js_mkpromise(js);
    async_wrap_chain_step(js, call_this, promise, result);
    return promise;
  }
  return promise_from_call_result(js, result);
}

static ant_value_t async_iter_from(ant_params_t) {
  if (nargs < 1 || vtype(args[0]) == kTypeUndefined || vtype(args[0]) == kTypeNull)
    return js_mkerr_typed(js, JS_ERR_TYPE, "AsyncIterator.from requires an object");

  ant_value_t obj = args[0];
  ant_value_t iter_fn = js_get_sym(js, obj, js->sym.asyncIterator_sym);
  if (is_err(iter_fn)) return iter_fn;
  if (is_callable(iter_fn)) {
    ant_value_t iterator = sv_vm_call(js->vm, js, iter_fn, obj, NULL, 0, NULL, Ant_Value_Undefined);
    if (is_err(iterator)) return iterator;
    if (is_object_type(iterator) && iter_inherits(js, iterator, js->sym.async_iterator_proto)) return iterator;
    return make_async_wrap_iter(js, iterator, WRAP_PASS, Ant_Value_Undefined);
  }

  iter_fn = js_get_sym(js, obj, js->sym.iterator_sym);
  if (is_err(iter_fn)) return iter_fn;
  if (is_callable(iter_fn)) {
    ant_value_t iterator = sv_vm_call(js->vm, js, iter_fn, obj, NULL, 0, NULL, Ant_Value_Undefined);
    if (is_err(iterator)) return iterator;
    return make_async_wrap_iter(js, iterator, WRAP_FROM_SYNC, Ant_Value_Undefined);
  }

  ant_value_t next = iterator_get_interned(js, obj, js->intern.next, "next", 4);
  if (is_err(next)) return next;
  if (is_callable(next)) return make_async_wrap_iter(js, obj, WRAP_FROM_SYNC, Ant_Value_Undefined);

  return js_mkerr_typed(js, JS_ERR_TYPE, "object is not async iterable");
}

ant_value_t js_get_async_iterator(ant_t *js, ant_value_t iterable) {
  ant_value_t iter_fn = js_get_sym(js, iterable, js->sym.asyncIterator_sym);
  if (is_err(iter_fn)) return iter_fn;

  bool sync = vtype(iter_fn) == kTypeUndefined || vtype(iter_fn) == kTypeNull;
  if (sync) {
    iter_fn = js_get_sym(js, iterable, js->sym.iterator_sym);
    if (is_err(iter_fn)) return iter_fn;
  }

  if (!is_callable(iter_fn)) return js_mkerr_typed(js, JS_ERR_TYPE, "object is not async iterable");

  ant_value_t iterator = sv_vm_call(js->vm, js, iter_fn, iterable, NULL, 0, NULL, Ant_Value_Undefined);
  if (is_err(iterator)) return iterator;
  
  if (!is_object_type(iterator) && vtype(iterator) != kTypeBuiltin)
    return js_mkerr_typed(js, JS_ERR_TYPE, "Result of the iterator method is not an object");

  return sync ? make_async_wrap_iter(js, iterator, WRAP_FROM_SYNC, Ant_Value_Undefined) : iterator;
}

static ant_value_t get_async_source_iter(ant_t *js, ant_value_t call_this) {
  ant_value_t next = iterator_get_interned(js, call_this, js->intern.next, "next", 4);
  if (is_err(next)) return next;
  if (is_callable(next)) return call_this;

  ant_value_t iter_fn = js_get_sym(js, call_this, js->sym.asyncIterator_sym);
  if (is_err(iter_fn)) return iter_fn;
  if (!is_callable(iter_fn)) return js_mkerr_typed(js, JS_ERR_TYPE, "object is not async iterable");

  return sv_vm_call(js->vm, js, iter_fn, call_this, NULL, 0, NULL, Ant_Value_Undefined);
}

static ant_value_t async_iter_make_helper(ant_t *js, ant_value_t call_this, int kind, ant_value_t cb) {
  ant_value_t source = get_async_source_iter(js, call_this);
  if (is_err(source)) return source;
  return make_async_wrap_iter(js, source, kind, cb);
}

static ant_value_t async_iter_make_callable_helper(
  ant_native_params_t, ant_value_t call_this,
  int kind,
  const char *method
) {
  if (nargs < 1 || !is_callable(args[0]))
    return js_mkerr_typed(js, JS_ERR_TYPE, "%s requires a callable", method);
  return async_iter_make_helper(js, call_this, kind, args[0]);
}

static ant_value_t async_iter_make_count_helper(
  ant_native_params_t, ant_value_t call_this,
  int kind,
  const char *method
) {
  double limit = (nargs >= 1 && vtype(args[0]) == kTypeNumber) ? Ant_Value_AsNumberUnchecked(args[0]) : 0;
  if (limit < 0) return js_mkerr_typed(js, JS_ERR_TYPE, "%s requires a non-negative number", method);
  return async_iter_make_helper(js, call_this, kind, Ant_Value_FromNumber(limit));
}

static ant_value_t async_iter_map(ant_params_t) {
  return async_iter_make_callable_helper(js, args, nargs, call_this, WRAP_MAP, "AsyncIterator.prototype.map");
}

static ant_value_t async_iter_filter(ant_params_t) {
  return async_iter_make_callable_helper(js, args, nargs, call_this, WRAP_FILTER, "AsyncIterator.prototype.filter");
}

static ant_value_t async_iter_take(ant_params_t) {
  return async_iter_make_count_helper(js, args, nargs, call_this, WRAP_TAKE, "AsyncIterator.prototype.take");
}

static ant_value_t async_iter_drop(ant_params_t) {
  return async_iter_make_count_helper(js, args, nargs, call_this, WRAP_DROP, "AsyncIterator.prototype.drop");
}

static ant_value_t async_iter_flatMap(ant_params_t) {
  return async_iter_make_callable_helper(js, args, nargs, call_this, WRAP_FLATMAP, "AsyncIterator.prototype.flatMap");
}

static ant_value_t async_terminal_advance(ant_t *js, ant_value_t state);
static ant_value_t async_terminal_finish_callback(ant_t *js, ant_value_t state, ant_value_t result);
static void async_terminal_close_and_reject(ant_t *js, ant_value_t state, ant_value_t reason);

static void async_terminal_state_finalize(ant_t *js, ant_object_t *obj) {
  ant_value_t value = js_obj_from_ptr(obj);
  free(js_get_native(value, ASYNC_TERMINAL_STATE_TAG));
  js_clear_native(value, ASYNC_TERMINAL_STATE_TAG);
}

static inline async_terminal_state_t *async_terminal_state(ant_value_t state) {
  return (async_terminal_state_t *)js_get_native(state, ASYNC_TERMINAL_STATE_TAG);
}

static inline int async_terminal_mode(ant_value_t state) {
  async_terminal_state_t *st = async_terminal_state(state);
  return st ? st->mode : ASYNC_TERM_TOARRAY;
}

static inline double async_terminal_index(ant_value_t state) {
  async_terminal_state_t *st = async_terminal_state(state);
  return st ? st->index : 0;
}

static inline bool async_terminal_has_acc(ant_value_t state) {
  async_terminal_state_t *st = async_terminal_state(state);
  return st && st->has_acc;
}

static ant_value_t async_terminal_on_reject(ant_params_t) {
  ant_value_t state = js_func_data(call_func);
  ant_value_t promise = js_get_slot(state, SLOT_CTOR);
  async_iter_reject(js, promise, nargs > 0 ? args[0] : Ant_Value_Undefined);
  return Ant_Value_Undefined;
}

static ant_value_t async_terminal_on_callback_reject(ant_params_t) {
  ant_value_t state = js_func_data(call_func);
  async_terminal_close_and_reject(js, state, nargs > 0 ? args[0] : Ant_Value_Undefined);
  return Ant_Value_Undefined;
}

static ant_value_t async_terminal_on_callback(ant_params_t) {
  ant_value_t state = js_func_data(call_func);
  ant_value_t result = nargs > 0 ? args[0] : Ant_Value_Undefined;
  return async_terminal_finish_callback(js, state, result);
}

static ant_value_t async_terminal_on_close(ant_params_t) {
  ant_value_t state = js_func_data(call_func);
  ant_value_t promise = js_get_slot(state, SLOT_CTOR);
  js_resolve_promise(js, promise, js_get_slot(state, SLOT_AUX));
  return Ant_Value_Undefined;
}

static ant_value_t async_terminal_on_close_reject(ant_params_t) {
  ant_value_t state = js_func_data(call_func);
  ant_value_t promise = js_get_slot(state, SLOT_CTOR);
  async_iter_reject(js, promise, js_get_slot(state, SLOT_AUX));
  return Ant_Value_Undefined;
}

static void async_terminal_close_and_resolve(ant_t *js, ant_value_t state, ant_value_t value) {
  ant_value_t promise = js_get_slot(state, SLOT_CTOR);
  ant_value_t iter = js_get_slot(state, SLOT_DATA);
  js_set_slot_wb(js, state, SLOT_AUX, value);

  bool missing = false;
  ant_value_t result = async_iter_call_method(js, iter, "return", NULL, 0, &missing);
  if (missing) {
    js_resolve_promise(js, promise, value);
    return;
  }
  
  if (is_err(result)) {
    async_iter_reject(js, promise, result);
    return;
  }
  
  result = js_promise_adopt_thenable(js, result);
  if (vtype(result) == kTypePromise) {
    ant_value_t on_resolve = js_heavy_mkfun(js, async_terminal_on_close, state);
    ant_value_t on_reject = js_heavy_mkfun(js, async_terminal_on_reject, state);
    ant_value_t then_result = js_promise_then(js, result, on_resolve, on_reject);
    
    if (is_err(then_result)) async_iter_reject(js, promise, then_result);
    else promise_mark_handled(then_result);
    
    return;
  }

  js_resolve_promise(js, promise, value);
}

static void async_terminal_close_and_reject(ant_t *js, ant_value_t state, ant_value_t reason) {
  if (is_err(reason)) reason = js_take_thrown(js, reason);
  ant_value_t promise = js_get_slot(state, SLOT_CTOR);
  ant_value_t iter = js_get_slot(state, SLOT_DATA);
  js_set_slot_wb(js, state, SLOT_AUX, reason);

  bool missing = false;
  ant_value_t result = async_iter_call_method(js, iter, "return", NULL, 0, &missing);
  if (missing) {
    async_iter_reject(js, promise, reason);
    return;
  }
  
  if (is_err(result)) {
    async_iter_reject(js, promise, result);
    return;
  }
  
  result = js_promise_adopt_thenable(js, result);
  if (vtype(result) == kTypePromise) {
    ant_value_t on_resolve = js_heavy_mkfun(js, async_terminal_on_close_reject, state);
    ant_value_t on_reject = js_heavy_mkfun(js, async_terminal_on_reject, state);
    ant_value_t then_result = js_promise_then(js, result, on_resolve, on_reject);
    
    if (is_err(then_result)) async_iter_reject(js, promise, then_result);
    else promise_mark_handled(then_result);
    
    return;
  }

  async_iter_reject(js, promise, reason);
}

static bool async_terminal_apply_callback_result(ant_t *js, ant_value_t state, ant_value_t result) {
  int mode = async_terminal_mode(state);

  if (mode == ASYNC_TERM_REDUCE) {
    js_set_slot_wb(js, state, SLOT_SET, result);
    async_terminal_state_t *st = async_terminal_state(state);
    if (st) st->has_acc = true;
    return true;
  }

  switch (mode) {
  case ASYNC_TERM_EVERY:
    if (!js_truthy(js, result)) {
      async_terminal_close_and_resolve(js, state, Ant_Value_False);
      return false;
    }
    return true;
  case ASYNC_TERM_SOME:
    if (js_truthy(js, result)) {
      async_terminal_close_and_resolve(js, state, Ant_Value_True);
      return false;
    }
    return true;
  case ASYNC_TERM_FIND:
    if (js_truthy(js, result)) {
      async_terminal_close_and_resolve(js, state, js_get_slot(state, SLOT_AUX));
      return false;
    }
    return true;
  default:
    return true;
  }
}

static bool async_terminal_handle_step(ant_t *js, ant_value_t state, ant_value_t step) {
  ant_value_t promise = js_get_slot(state, SLOT_CTOR);

  if (!is_object_type(step)) {
    async_iter_reject(js, promise, js_mkerr_typed(js, JS_ERR_TYPE, "iterator result is not an object"));
    return false;
  }

  int mode = async_terminal_mode(state);
  ant_value_t done = js_getprop_fallback(js, step, "done");
  if (is_err(done)) {
    async_iter_reject(js, promise, done);
    return false;
  }

  if (js_truthy(js, done)) {
    switch (mode) {
    case ASYNC_TERM_EVERY: js_resolve_promise(js, promise, Ant_Value_True); break;
    case ASYNC_TERM_SOME: js_resolve_promise(js, promise, Ant_Value_False); break;
    
    case ASYNC_TERM_FIND: js_resolve_promise(js, promise, Ant_Value_Undefined);    break;
    case ASYNC_TERM_FOREACH: js_resolve_promise(js, promise, Ant_Value_Undefined); break;
    
    case ASYNC_TERM_REDUCE:
      if (!async_terminal_has_acc(state)) {
        async_iter_reject(js, promise, js_mkerr_typed(js, JS_ERR_TYPE, "reduce of empty iterator with no initial value"));
      } else js_resolve_promise(js, promise, js_get_slot(state, SLOT_SET));
      break;
    
    default:
      js_resolve_promise(js, promise, js_get_slot(state, SLOT_ENTRIES));
      break;
    }
    
    return false;
  }

  ant_value_t value = js_getprop_fallback(js, step, "value");
  if (is_err(value)) {
    async_iter_reject(js, promise, value);
    return false;
  }

  double index = async_terminal_index(state);
  async_terminal_state_t *st = async_terminal_state(state);
  if (st) st->index = index + 1;

  if (mode == ASYNC_TERM_TOARRAY) {
    js_arr_push(js, js_get_slot(state, SLOT_ENTRIES), value);
    return true;
  }

  ant_value_t fn = js_get_slot(state, SLOT_MAP);
  if (!is_callable(fn)) {
    async_iter_reject(js, promise, js_mkerr_typed(js, JS_ERR_TYPE, "callback is not callable"));
    return false;
  }

  if (mode == ASYNC_TERM_REDUCE) {
    if (!async_terminal_has_acc(state)) {
      js_set_slot_wb(js, state, SLOT_SET, value);
      if (st) st->has_acc = true;
      return true;
    }
    
    ant_value_t call_args[3] = { js_get_slot(state, SLOT_SET), value, Ant_Value_FromNumber(index) };
    ant_value_t next_acc = sv_vm_call(js->vm, js, fn, Ant_Value_Undefined, call_args, 3, NULL, Ant_Value_Undefined);
    if (is_err(next_acc)) {
      async_terminal_close_and_reject(js, state, next_acc);
      return false;
    }
    
    next_acc = js_promise_adopt_thenable(js, next_acc);
    if (vtype(next_acc) == kTypePromise) {
      ant_value_t on_resolve = js_heavy_mkfun(js, async_terminal_on_callback, state);
      ant_value_t on_reject = js_heavy_mkfun(js, async_terminal_on_callback_reject, state);
      ant_value_t then_result = js_promise_then(js, next_acc, on_resolve, on_reject);
      
      if (is_err(then_result)) async_terminal_close_and_reject(js, state, then_result);
      else promise_mark_handled(then_result);
      
      return false;
    }
    
    return async_terminal_apply_callback_result(js, state, next_acc);
  }

  ant_value_t result = call_indexed_callback(js, fn, value, (double)index);
  if (is_err(result)) {
    async_terminal_close_and_reject(js, state, result);
    return false;
  }
  
  js_set_slot_wb(js, state, SLOT_AUX, value);
  result = js_promise_adopt_thenable(js, result);
  if (vtype(result) == kTypePromise) {
    ant_value_t on_resolve = js_heavy_mkfun(js, async_terminal_on_callback, state);
    ant_value_t on_reject = js_heavy_mkfun(js, async_terminal_on_callback_reject, state);
    ant_value_t then_result = js_promise_then(js, result, on_resolve, on_reject);
    if (is_err(then_result)) async_terminal_close_and_reject(js, state, then_result);
    else promise_mark_handled(then_result);
    return false;
  }
  
  return async_terminal_apply_callback_result(js, state, result);
}

static ant_value_t async_terminal_on_step(ant_params_t) {
  ant_value_t state = js_func_data(call_func);
  ant_value_t step = nargs > 0 ? args[0] : Ant_Value_Undefined;
  if (async_terminal_handle_step(js, state, step)) return async_terminal_advance(js, state);
  return Ant_Value_Undefined;
}

static ant_value_t async_terminal_finish_callback(ant_t *js, ant_value_t state, ant_value_t result) {
  result = js_promise_adopt_thenable(js, result);
  if (vtype(result) == kTypePromise) {
    ant_value_t on_resolve = js_heavy_mkfun(js, async_terminal_on_callback, state);
    ant_value_t on_reject = js_heavy_mkfun(js, async_terminal_on_callback_reject, state);
    ant_value_t then_result = js_promise_then(js, result, on_resolve, on_reject);
    
    if (is_err(then_result)) async_terminal_close_and_reject(js, state, then_result);
    else promise_mark_handled(then_result);
    
    return Ant_Value_Undefined;
  }

  if (async_terminal_apply_callback_result(js, state, result)) return async_terminal_advance(js, state);
  return Ant_Value_Undefined;
}

static ant_value_t async_terminal_advance(ant_t *js, ant_value_t state) {
for (;;) {
  ant_value_t iter = js_get_slot(state, SLOT_DATA);
  ant_value_t promise = js_get_slot(state, SLOT_CTOR);
  bool missing = false;
  ant_value_t next_result = async_iter_call_method(js, iter, "next", NULL, 0, &missing);
  
  if (missing) {
    async_iter_reject(js, promise, js_mkerr_typed(js, JS_ERR_TYPE, "object is not async iterable"));
    return Ant_Value_Undefined;
  }
  
  if (is_err(next_result)) {
    async_iter_reject(js, promise, next_result);
    return Ant_Value_Undefined;
  }
  
  next_result = js_promise_adopt_thenable(js, next_result);
  if (vtype(next_result) == kTypePromise) {
    ant_value_t on_resolve = js_heavy_mkfun(js, async_terminal_on_step, state);
    ant_value_t on_reject = js_heavy_mkfun(js, async_terminal_on_reject, state);
    ant_value_t then_result = js_promise_then(js, next_result, on_resolve, on_reject);
    
    if (is_err(then_result)) async_iter_reject(js, promise, then_result);
    else promise_mark_handled(then_result);
    
    return Ant_Value_Undefined;
  }
  
  if (!async_terminal_handle_step(js, state, next_result)) return Ant_Value_Undefined;
}}

static ant_value_t async_iter_terminal(ant_native_params_t, ant_value_t call_this, int mode) {
  if (mode != ASYNC_TERM_TOARRAY && (nargs < 1 || !is_callable(args[0])))
    return js_mkerr_typed(js, JS_ERR_TYPE, "AsyncIterator helper requires a callable");

  ant_value_t iter = get_async_source_iter(js, call_this);
  if (is_err(iter)) return rejected_promise(js, iter);

  ant_value_t promise = js_mkpromise(js);
  ant_value_t state = Ant_Object_CreateBare(js);
  async_terminal_state_t *st = calloc(1, sizeof(*st));
  
  if (!st) {
    async_iter_reject(js, promise, Ant_Error_CreateOutOfMemory(js));
    return promise;
  }
  
  st->mode = mode;
  st->index = 0;
  st->has_acc = (mode == ASYNC_TERM_REDUCE && nargs > 1);
  
  js_set_native(state, st, ASYNC_TERMINAL_STATE_TAG);
  js_set_finalizer(state, async_terminal_state_finalize);

  js_set_slot_wb(js, state, SLOT_DATA, iter);
  js_set_slot_wb(js, state, SLOT_CTOR, promise);
  js_set_slot_wb(js, state, SLOT_MAP, mode == ASYNC_TERM_TOARRAY ? Ant_Value_Undefined : args[0]);
  js_set_slot_wb(js, state, SLOT_ENTRIES, Ant_Array_Create(js));
  js_set_slot_wb(js, state, SLOT_SET, (mode == ASYNC_TERM_REDUCE && nargs > 1) ? args[1] : Ant_Value_Undefined);
  js_set_slot(state, SLOT_AUX, Ant_Value_Undefined);

  async_terminal_advance(js, state);
  return promise;
}

static ant_value_t async_iter_every(ant_params_t) {
  return async_iter_terminal(js, args, nargs, call_this, ASYNC_TERM_EVERY);
}

static ant_value_t async_iter_some(ant_params_t) {
  return async_iter_terminal(js, args, nargs, call_this, ASYNC_TERM_SOME);
}

static ant_value_t async_iter_find(ant_params_t) {
  return async_iter_terminal(js, args, nargs, call_this, ASYNC_TERM_FIND);
}

static ant_value_t async_iter_forEach(ant_params_t) {
  return async_iter_terminal(js, args, nargs, call_this, ASYNC_TERM_FOREACH);
}

static ant_value_t async_iter_reduce(ant_params_t) {
  return async_iter_terminal(js, args, nargs, call_this, ASYNC_TERM_REDUCE);
}

static ant_value_t async_iter_toArray(ant_params_t) {
  return async_iter_terminal(js, args, nargs, call_this, ASYNC_TERM_TOARRAY);
}

static ant_value_t iterator_tag_get(ant_params_t) {
  return Ant_String_FromLiteral(js, "Iterator");
}

static ant_value_t iter_dispose(ant_params_t) {
  ant_value_t return_fn = iterator_get_method(js, call_this, "return", 6);
  
  if (is_err(return_fn)) return return_fn;
  if (is_undefined(return_fn) || is_null(return_fn)) return Ant_Value_Undefined;
  if (!is_callable(return_fn)) return js_mkerr_typed(js, JS_ERR_TYPE, "iterator return is not callable");
  
  ant_value_t result = sv_vm_call(js->vm, js, return_fn, call_this, NULL, 0, NULL, Ant_Value_Undefined);
  return is_err(result) ? result : Ant_Value_Undefined;
}

static ant_value_t async_iter_dispose_done(ant_params_t) {
  return Ant_Value_Undefined;
}

static ant_value_t async_iter_async_dispose(ant_params_t) {
  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, call_this);
  
  ant_value_t out;
  ant_value_t return_fn = iterator_get_method(js, call_this, "return", 6);
  GC_ROOT_PIN(js, return_fn);
  
  if (is_err(return_fn)) out = rejected_promise(js, return_fn);
  else if (is_undefined(return_fn) || is_null(return_fn)) out = fulfilled_promise(js, Ant_Value_Undefined);
  else if (!is_callable(return_fn)) out = rejected_promise(js, js_mkerr_typed(js, JS_ERR_TYPE, "iterator return is not callable"));
  else {
    ant_value_t arg = Ant_Value_Undefined;
    ant_value_t result = sv_vm_call(js->vm, js, return_fn, call_this, &arg, 1, NULL, Ant_Value_Undefined);
    if (!is_err(result)) result = js_promise_assimilate_awaitable(js, result);
    out = is_err(result) ? rejected_promise(js, result) : js_promise_then(js, result, Ant_Function_Create(async_iter_dispose_done), Ant_Value_Undefined);
  }
  
  return out;
}

static ant_value_t async_iterator_tag_get(ant_params_t) {
  return Ant_String_FromLiteral(js, "AsyncIterator");
}

static ant_value_t iterator_tag_set(ant_params_t) {
  
  if (
    (!is_object_type(call_this) && vtype(call_this) != kTypeBuiltin) ||
    call_this == js->sym.iterator_proto || call_this == js->sym.async_iterator_proto
  ) return js_mkerr_typed(js, JS_ERR_TYPE, "cannot set iterator prototype tag");

  GC_ROOT_SCOPE(mark, js);
  GC_ROOT_PIN(js, call_this);
  ant_value_t value = nargs ? args[0] : Ant_Value_Undefined;
  
  GC_ROOT_PIN(js, value);
  ant_value_t descriptor = Ant_Object_CreateBare(js);
  
  GC_ROOT_PIN(js, descriptor);
  js_set(js, descriptor, "value", value);
  js_set(js, descriptor, "writable", Ant_Value_True);
  js_set(js, descriptor, "enumerable", Ant_Value_True);
  js_set(js, descriptor, "configurable", Ant_Value_True);
  
  ant_value_t result = js_define_property(js, call_this, js->sym.toStringTag_sym, descriptor, false);
  
  return is_err(result) ? result : Ant_Value_Undefined;
}

void init_iterator_module(ant_t *js) {
  ant_value_t iter_proto = get_iterator_prototype(js);
  
  js_iter_register_advance(js, get_array_iterator_prototype(js), advance_array);
  js_iter_register_advance(js, get_string_iterator_prototype(js), advance_string);
  
  bool string_iteration_intact = ant_protector_intact(js, ANT_PROTECTOR_STRING_ITERATION);
  defmethod_sym(js, js->sym.string_proto, js->sym.iterator_sym, Ant_Function_Create(string_iterator));
  if (string_iteration_intact) ant_protector_rearm(js, ANT_PROTECTOR_STRING_ITERATION);
  
  js->builtins.wrap_iter_proto = Ant_Object_CreateBare(js);
  js_set_proto_init(js->builtins.wrap_iter_proto, iter_proto);
  defmethod(js, js->builtins.wrap_iter_proto, "next", 4, Ant_Function_Create(wrap_iter_next));
  defmethod(js, js->builtins.wrap_iter_proto, "return", 6, Ant_Function_Create(wrap_iter_return));
  js_set_tostringtag(js, js->builtins.wrap_iter_proto, js_mkstr(js, "Iterator Helper", 15));

  js->builtins.wrap_valid_iter_proto = Ant_Object_CreateBare(js);
  js_set_proto_init(js->builtins.wrap_valid_iter_proto, iter_proto);
  defmethod(js, js->builtins.wrap_valid_iter_proto, "next", 4, Ant_Function_Create(wrap_valid_next));
  defmethod(js, js->builtins.wrap_valid_iter_proto, "return", 6, Ant_Function_Create(wrap_valid_return));

  defmethod(js, iter_proto, "map", 3,     Ant_Function_CreateWithArity(iter_map, 1));
  defmethod(js, iter_proto, "filter", 6,  Ant_Function_CreateWithArity(iter_filter, 1));
  defmethod(js, iter_proto, "take", 4,    Ant_Function_CreateWithArity(iter_take, 1));
  defmethod(js, iter_proto, "drop", 4,    Ant_Function_CreateWithArity(iter_drop, 1));
  defmethod(js, iter_proto, "flatMap", 7, Ant_Function_CreateWithArity(iter_flatMap, 1));
  defmethod(js, iter_proto, "every", 5,   Ant_Function_CreateWithArity(iter_every, 1));
  defmethod(js, iter_proto, "some", 4,    Ant_Function_CreateWithArity(iter_some, 1));
  defmethod(js, iter_proto, "find", 4,    Ant_Function_CreateWithArity(iter_find, 1));
  defmethod(js, iter_proto, "forEach", 7, Ant_Function_CreateWithArity(iter_forEach, 1));
  defmethod(js, iter_proto, "reduce", 6,  Ant_Function_CreateWithArity(iter_reduce, 1));
  defmethod(js, iter_proto, "toArray", 7, Ant_Function_Create(iter_toArray));
  
  js_set_sym_getter_desc(js, iter_proto, js->sym.toStringTag_sym, Ant_Function_Create(iterator_tag_get), JS_DESC_C);
  static const ant_cfunc_meta_t dispose_meta = { iter_dispose, "[Symbol.dispose]", 0, 0 };
  
  defmethod_sym(js, iter_proto, js->sym.dispose_sym, js_mkfun_meta(&dispose_meta));
  js_set_sym_setter_desc(js, iter_proto, js->sym.toStringTag_sym, Ant_Function_Create(iterator_tag_set), JS_DESC_C);

  ant_value_t ctor_obj = Ant_Object_CreateBare(js);
  js_set_slot(ctor_obj, SLOT_CFUNC, Ant_Function_Create(iter_ctor));
  js_setprop_readonly_nonconfigurable(js, ctor_obj, "prototype", 9, iter_proto);
  js_set_function_name(js, ctor_obj, "Iterator", sizeof("Iterator") - 1);
  
  ant_value_t ctor = js_obj_to_func(js, ctor_obj);
  defmethod(js, ctor, "from", 4, Ant_Function_CreateWithArity(iter_from, 1));
  defmethod(js, ctor, "concat", 6, Ant_Function_Create(iter_concat));
  defhidden(js, iter_proto, "constructor", 11, ctor);
  js_set_global_builtin(js, "Iterator", ctor);

  ant_value_t async_iter_proto = Ant_Object_CreateBare(js);
  js->sym.async_iterator_proto = async_iter_proto;
  js_set_proto_init(async_iter_proto, js->sym.object_proto);
  
  mkprop(
    js, async_iter_proto, js->sym.asyncIterator_sym, 
    Ant_Function_Create(js_return_this), ANT_PROP_ATTR_WRITABLE | ANT_PROP_ATTR_CONFIGURABLE);
  
  js_set_sym_getter_desc(js, async_iter_proto, js->sym.toStringTag_sym, Ant_Function_Create(async_iterator_tag_get), JS_DESC_C);
  static const ant_cfunc_meta_t async_dispose_meta = { async_iter_async_dispose, "[Symbol.asyncDispose]", 0, 0 };
  
  defmethod_sym(js, async_iter_proto, js->sym.asyncDispose_sym, js_mkfun_meta(&async_dispose_meta));
  js_set_sym_setter_desc(js, async_iter_proto, js->sym.toStringTag_sym, Ant_Function_Create(iterator_tag_set), JS_DESC_C);

  ant_value_t async_ctor_obj = Ant_Object_CreateBare(js);
  js_set_slot(async_ctor_obj, SLOT_CFUNC, Ant_Function_Create(async_iter_ctor));
  js_setprop_readonly_nonconfigurable(js, async_ctor_obj, "prototype", 9, async_iter_proto);
  js_set_function_name(js, async_ctor_obj, "AsyncIterator", sizeof("AsyncIterator") - 1);
  
  ant_value_t async_ctor = js_obj_to_func(js, async_ctor_obj);
  defhidden(js, async_iter_proto, "constructor", 11, async_ctor);
  js_set_global_builtin(js, "AsyncIterator", async_ctor);

  js->builtins.async_wrap_iter_proto = Ant_Object_CreateBare(js);
  js_set_proto_init(js->builtins.async_wrap_iter_proto, async_iter_proto);
  defmethod(js, js->builtins.async_wrap_iter_proto, "next", 4, Ant_Function_Create(async_wrap_next));
  defmethod(js, js->builtins.async_wrap_iter_proto, "return", 6, Ant_Function_Create(async_wrap_return));
  defmethod(js, js->builtins.async_wrap_iter_proto, "throw", 5, Ant_Function_Create(async_wrap_throw));
  js_set_tostringtag(js, js->builtins.async_wrap_iter_proto, js_mkstr(js, "Async Iterator Helper", 21));

  js->builtins.async_wrap_valid_iter_proto = Ant_Object_CreateBare(js);
  js_set_proto_init(js->builtins.async_wrap_valid_iter_proto, async_iter_proto);
  defmethod(js, js->builtins.async_wrap_valid_iter_proto, "next", 4, Ant_Function_Create(async_wrap_next));
  defmethod(js, js->builtins.async_wrap_valid_iter_proto, "return", 6, Ant_Function_Create(async_wrap_return));
  defmethod(js, js->builtins.async_wrap_valid_iter_proto, "throw", 5, Ant_Function_Create(async_wrap_throw));

  defmethod(js, async_ctor, "from", 4, Ant_Function_Create(async_iter_from));
  defmethod(js, async_iter_proto, "map", 3, Ant_Function_Create(async_iter_map));
  defmethod(js, async_iter_proto, "filter", 6, Ant_Function_Create(async_iter_filter));
  defmethod(js, async_iter_proto, "take", 4, Ant_Function_Create(async_iter_take));
  defmethod(js, async_iter_proto, "drop", 4, Ant_Function_Create(async_iter_drop));
  defmethod(js, async_iter_proto, "flatMap", 7, Ant_Function_Create(async_iter_flatMap));
  defmethod(js, async_iter_proto, "every", 5, Ant_Function_Create(async_iter_every));
  defmethod(js, async_iter_proto, "some", 4, Ant_Function_Create(async_iter_some));
  defmethod(js, async_iter_proto, "find", 4, Ant_Function_Create(async_iter_find));
  defmethod(js, async_iter_proto, "forEach", 7, Ant_Function_Create(async_iter_forEach));
  defmethod(js, async_iter_proto, "reduce", 6, Ant_Function_Create(async_iter_reduce));
  defmethod(js, async_iter_proto, "toArray", 7, Ant_Function_Create(async_iter_toArray));
}

ant_value_t iter_foreach_method(ant_t *js, ant_value_t iterable, ant_value_t iter_method, iter_callback_t cb, void *ctx) {
  if (!is_callable(iter_method)) return js_mkerr_typed(js, JS_ERR_TYPE, "not iterable");
  
  GC_ROOT_SCOPE(root_mark, js);
  iterator_t it;
  
  if (!js_iter_open_method(js, iterable, iter_method, &it)) return Ant_Exception_Current(js);
  
  GC_ROOT_PIN(js, it.iterator);
  GC_ROOT_PIN(js, it.next_fn);
  
  ant_value_t out = Ant_Value_Undefined;
  GC_ROOT_PIN(js, out);
  
  for (;;) {
    ant_value_t value = Ant_Value_Undefined;
    if (!js_iter_next(js, &it, &value)) {
      if (Ant_Exception_Pending(js)) out = Ant_Exception_Current(js);
      break;
    }
    
    iter_action_t action = cb(js, value, ctx, &out);
    if (action == ITER_CONTINUE) continue;
    if (action == ITER_ERROR && is_err(out) && !Ant_Exception_Pending(js)) Ant_Exception_Set(js, out);
    
    js_iter_close(js, &it);
    if (Ant_Exception_Pending(js)) out = Ant_Exception_Current(js);
    break;
  }
  
  return out;
}

ant_value_t iter_read_entry_slow(ant_t *js, ant_value_t entry, const char *name, ant_value_t pair[2]) {
  if (!is_object_type(entry) && vtype(entry) != kTypeBuiltin)
    return js_mkerr_typed(js, JS_ERR_TYPE, "%s iterable values must be entry objects", name);

  bool is_array = vtype(entry) == kTypeArray;
  pair[0] = is_array ? js_arr_get(js, entry, 0) : js_get(js, entry, "0");
  if (is_err(pair[0])) return pair[0];
  if (Ant_Exception_Pending(js)) return Ant_Exception_Current(js);

  pair[1] = is_array ? js_arr_get(js, entry, 1) : js_get(js, entry, "1");
  if (is_err(pair[1])) return pair[1];
  if (Ant_Exception_Pending(js)) return Ant_Exception_Current(js);

  return Ant_Value_Undefined;
}

static ant_value_t iter_read_pair(ant_t *js, ant_value_t pair, ant_value_t items[2]) {
  const ant_object_t *ptr = vtype(pair) == kTypeArray ? js_obj_ptr(pair) : NULL;
  if (
    ptr && ant_object_proto(ptr) == js->sym.array_proto && ptr->u.array.len == 2 &&
    ant_protector_intact(js, ANT_PROTECTOR_ARRAY_ITERATION) &&
    array_dense_read(ptr, 0, &items[0]) && array_dense_read(ptr, 1, &items[1])
  ) return Ant_Value_True;

  if (ptr && js_array_iteration_default(js, pair)) {
    if (js_arr_len(js, pair) != 2) return Ant_Value_False;
    items[0] = js_arr_get(js, pair, 0);
    if (is_err(items[0])) return items[0];
    items[1] = js_arr_get(js, pair, 1);
    return is_err(items[1]) ? items[1] : Ant_Value_True;
  }

  iterator_t it;
  if (!is_object_type(pair) && !is_callable(pair)) return Ant_Value_False;
  if (!js_iter_open(js, pair, &it)) return Ant_Exception_Pending(js) ? Ant_Exception_Current(js) : Ant_Value_False;

  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, it.iterator);
  GC_ROOT_PIN(js, it.next_fn);

  size_t count = 0;
  ant_value_t value = Ant_Value_Undefined;
  for (; js_iter_next(js, &it, &value); count++) if (count < 2) {
    items[count] = value;
    GC_ROOT_PIN(js, items[count]);
  }

  if (Ant_Exception_Pending(js)) return Ant_Exception_Current(js);
  return Ant_Value_FromBool(count == 2);
}

static ant_value_t iter_visit_pair(ant_t *js, ant_value_t pair, iter_pair_fn visit, void *ctx) {
  ant_value_t items[2] = { Ant_Value_Undefined, Ant_Value_Undefined };
  ant_value_t status = iter_read_pair(js, pair, items);
  return status == Ant_Value_True ? visit(js, ctx, items[0], items[1]) : status;
}

ant_value_t Ant_Iterator_ForEachPair(ant_t *js, ant_value_t iterable, ant_value_t iter_fn, iter_pair_fn visit, void *ctx) {
  ant_value_t status = Ant_Value_Undefined;
  if (vtype(iterable) == kTypeArray && js_array_iteration_default(js, iterable)) {
    for (ant_offset_t i = 0; i < js_arr_len(js, iterable) && is_undefined(status); i++)
      status = iter_visit_pair(js, js_arr_get(js, iterable, i), visit, ctx);
    return status;
  }

  iterator_t it;
  if (!js_iter_open_method(js, iterable, iter_fn, &it)) return Ant_Exception_Pending(js)
    ? Ant_Exception_Current(js)
    : js_mkerr_typed(js, JS_ERR_TYPE, "iterator method did not return an object");

  GC_ROOT_SCOPE(root_mark, js);
  GC_ROOT_PIN(js, it.iterator);
  GC_ROOT_PIN(js, it.next_fn);

  ant_value_t pair = Ant_Value_Undefined;
  while (is_undefined(status) && js_iter_next(js, &it, &pair)) status = iter_visit_pair(js, pair, visit, ctx);
  if (is_undefined(status)) return Ant_Exception_Pending(js) ? Ant_Exception_Current(js) : status;

  js_iter_close(js, &it);
  return status;
}

ant_value_t iter_foreach(ant_t *js, ant_value_t iterable, iter_callback_t cb, void *ctx) {
  if (vtype(js->sym.iterator_sym) != kTypeSymbol) return js_mkerr_typed(js, JS_ERR_TYPE, "not iterable");
  ant_value_t iter_method = vtype(iterable) == kTypeArray && js_array_iteration_default(js, iterable)
    ? js->sym.array_values_fn
    : js_get_sym(js, iterable, js->sym.iterator_sym);
  if (is_err(iter_method)) return iter_method;
  return iter_foreach_method(js, iterable, iter_method, cb, ctx);
}

ant_value_t js_iter_foreach(ant_t *js, ant_value_t iterable, iter_callback_t cb, void *ctx) {
  return iter_foreach(js, iterable, cb, ctx);
}

typedef struct {
  js_iter_fn callback;
  void *udata;
} js_iter_ctx_t;

static iter_action_t js_iter_cb(ant_t *js, ant_value_t value, void *ctx, ant_value_t *out) {
  js_iter_ctx_t *ictx = (js_iter_ctx_t *)ctx;
  return ictx->callback(js, value, ictx->udata) ? ITER_CONTINUE : ITER_BREAK;
}

bool js_iter(ant_t *js, ant_value_t iterable, js_iter_fn callback, void *udata) {
  js_iter_ctx_t ctx = { .callback = callback, .udata = udata };
  ant_value_t result = iter_foreach(js, iterable, js_iter_cb, &ctx);
  return !is_err(result);
}
