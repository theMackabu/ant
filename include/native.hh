#pragma once

// IWYU pragma: begin_keep
#include <ctype.h>
#include <errno.h>
#include <float.h>
#include <inttypes.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
// IWYU pragma: end_keep

#include <algorithm>
#include <optional>
#include <string_view>
#include <type_traits>
#include <utility>

extern "C" {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmissing-designated-field-initializers"

// IWYU pragma: begin_exports
#include "ptr.h"
#include "internal.h"
#include "cfunc.h"
#include "errors.h"
#include "foreign_call.h"
#include "gc/roots.h"
#include "esm/library.h"
#include "silver/vm.h"
// IWYU pragma: end_exports

#pragma clang diagnostic pop
}

#define Ant_Try(...)                                    \
  ({                                                    \
    ::ant::native::Value ant_try_value = (__VA_ARGS__); \
    if (ant_try_value.is_error()) return ant_try_value; \
    ant_try_value;                                      \
  })

namespace ant::native {

struct Value {
  ant_value_t raw = Ant_Value_Undefined;

  constexpr Value() = default;
  constexpr Value(ant_value_t value) : raw(value) {}
  constexpr operator ant_value_t() const { return raw; }

  static constexpr Value undefined() { return Ant_Value_Undefined; }
  static constexpr Value null() { return Ant_Value_Null; }
  static constexpr Value boolean(bool value) { return value ? Ant_Value_True : Ant_Value_False; }
  static Value number(double value) { return Ant_Value_FromNumber(value); }

  ant_value_type_t type() const { return vtype(raw); }

  bool is_error() const { return type() == kTypeError; }
  bool is_undefined() const { return type() == kTypeUndefined; }
  bool is_null() const { return type() == kTypeNull; }
  bool is_nullish() const { return is_undefined() || is_null(); }
  bool is_boolean() const { return type() == kTypeBool; }
  bool is_number() const { return type() == kTypeNumber; }
  bool is_string() const { return type() == kTypeString; }
  bool is_array() const { return type() == kTypeArray; }
  bool is_promise() const { return type() == kTypePromise; }
  bool is_object() const { return is_object_type(raw); }
  bool is_callable() const { return ::is_callable(raw); }

  std::optional<double> as_number() const {
    if (!is_number()) return std::nullopt;
    return Ant_Value_AsNumberUnchecked(raw);
  }

  std::optional<bool> as_boolean() const {
    if (!is_boolean()) return std::nullopt;
    return raw == Ant_Value_True;
  }

  std::optional<std::string_view> as_text(ant_t *js) const {
    if (!is_string()) return std::nullopt;
    size_t length = 0;
    const char *data = js_getstr(js, raw, &length);
    return std::string_view(data, length);
  }

  bool truthy(ant_t *js) const { return js_truthy(js, raw); }

  Value get(ant_t *js, const char *key) const { return js_get(js, raw, key); }
  void set(ant_t *js, const char *key, Value value) const { js_set(js, raw, key, value); }

  template <class... Args>
  Value call(ant_t *js, Value self, Args... args) const {
    ant_value_t list[] = {Ant_Value_Undefined, Value(args).raw...};
    return sv_vm_call(js->vm, js, raw, self, list + 1, sizeof...(Args), nullptr, Ant_Value_Undefined);
  }
};

static_assert(sizeof(Value) == sizeof(ant_value_t));
static_assert(std::is_trivially_copyable_v<Value>);

inline Value string(ant_t *js, std::string_view text) {
  return js_mkstr(js, text.data(), text.size());
}

inline Value object(ant_t *js) {
  return Ant_Object_Create(js);
}

inline Value array(ant_t *js) {
  return Ant_Array_Create(js);
}

inline Value fail(ant_t *js, js_err_type_t kind, std::string_view message) {
  return js_create_error(js, kind, Ant_Value_Undefined, "%.*s", static_cast<int>(message.size()), message.data());
}

inline Value type_error(ant_t *js, std::string_view message) {
  return fail(js, JS_ERR_TYPE, message);
}

inline Value range_error(ant_t *js, std::string_view message) {
  return fail(js, JS_ERR_RANGE, message);
}

class Roots {
public:
  template <class... Slots>
  explicit Roots(ant_t *js, Slots &...slots) : js_(js), mark_(gc_root_scope(js)) {
    (pin(slots), ...);
  }

  Roots(const Roots &) = delete;
  Roots &operator=(const Roots &) = delete;

  ~Roots() { gc_pop_roots(js_, mark_); }

  void pin(Value &slot) { gc_root_pin(js_, &slot.raw); }
  void pin(ant_value_t &slot) { gc_root_pin(js_, &slot); }

private:
  ant_t *js_;
  size_t mark_;
};

struct Call {
  ant_t *js;
  ant_value_t *args;
  int nargs;
  Value new_target;
  Value self;
  Value callee;

  int size() const { return nargs < 0 ? 0 : nargs; }
  bool constructing() const { return !new_target.is_undefined(); }

  Value arg(int index) const { return index >= 0 && index < nargs ? Value(args[index]) : Value(); }
  Value operator[](int index) const { return arg(index); }

  std::optional<double> number(int index) const { return arg(index).as_number(); }
  std::optional<bool> boolean(int index) const { return arg(index).as_boolean(); }
  std::optional<std::string_view> text(int index) const { return arg(index).as_text(js); }

  Value string(std::string_view text) const { return native::string(js, text); }
  Value object() const { return native::object(js); }
  Value array() const { return native::array(js); }

  Value fail(js_err_type_t kind, std::string_view message) const { return native::fail(js, kind, message); }
  Value type_error(std::string_view message) const { return native::type_error(js, message); }
  Value range_error(std::string_view message) const { return native::range_error(js, message); }
  Value raise(Value value) const { return js_throw(js, value); }

  template <class T>
  T *state() const {
    return static_cast<T *>(js_get_native(callee, T::native_tag));
  }

  template <class T>
  T *receiver() const {
    return self.is_object() ? static_cast<T *>(js_get_native(self, T::native_tag)) : nullptr;
  }
};

template <size_t Size>
struct Name {
  char text[Size];

  constexpr Name(const char (&literal)[Size]) { std::copy_n(literal, Size, text); }
};

class ForeignCall {
public:
  __attribute__((always_inline)) explicit ForeignCall(ant_t *js) : js_(js) {
    Ant_ForeignCall_Enter(js_, &record_, ANT_FOREIGN_NATIVE);
  }
  ForeignCall(const ForeignCall &) = delete;
  ForeignCall &operator=(const ForeignCall &) = delete;
  ~ForeignCall() { Ant_ForeignCall_Leave(js_, record_.prev); }

private:
  ant_t *js_;
  ant_foreign_call_t record_;
};

template <auto Function>
ant_value_t entry(ant_params_t) {
  ForeignCall foreign(js);
  Call call{js, args, nargs, call_new_target, call_this, call_func};
  if constexpr (std::is_void_v<std::invoke_result_t<decltype(Function), Call &>>) {
    Function(call);
    return Ant_Exception_Pending(js) ? Ant_Exception_Current(js) : Ant_Value_Undefined;
  } else {
    return Value(Function(call)).raw;
  }
}

template <auto Function, Name FunctionName, uint32_t Arity = 0, uint8_t Flags = 0>
Value function() {
  static constexpr Name name = FunctionName;
  static ant_cfunc_site_t site = {{entry<Function>, name.text, Arity, Flags}, nullptr};
  return js_mkfun_site(&site);
}

template <auto Function, Name FunctionName, uint32_t Arity = 0>
Value method(ant_t *js, Value target) {
  static constexpr Name name = FunctionName;
  return defmethod(js, target, name.text, sizeof(name.text) - 1, function<Function, FunctionName, Arity>());
}

template <auto Function, Name FunctionName, uint32_t Arity = 0>
Value expose(ant_t *js, Value target) {
  static constexpr Name name = FunctionName;
  return js_mkprop_fast(js, target, name.text, sizeof(name.text) - 1, function<Function, FunctionName, Arity>());
}

template <class T>
void finalize(ant_t *, ant_object_t *object) {
  ant_value_t value = js_obj_from_ptr(object);
  T *state = static_cast<T *>(js_get_native(value, T::native_tag));
  if (!state) return;

  js_clear_native(value, T::native_tag);
  delete state;
}

template <class T, class... Args>
T *attach(Value target, Args &&...args) {
  T *state = new T(std::forward<Args>(args)...);
  js_set_native(target, state, T::native_tag);
  js_set_finalizer(target, finalize<T>);
  return state;
}

template <class T>
T *unwrap(Value value) {
  return value.is_object() ? static_cast<T *>(js_get_native(value, T::native_tag)) : nullptr;
}

template <auto Function, Name FunctionName, class T, uint32_t Arity = 0, class... Args>
Value closure(ant_t *js, Args &&...args) {
  static constexpr Name name = FunctionName;
  Value made = js_heavy_mkfun_native(js, entry<Function>, nullptr, T::native_tag);
  if (made.is_error()) return made;

  Roots roots(js, made);
  attach<T>(made, std::forward<Args>(args)...);
  js_define_function_length(js, made, static_cast<int>(Arity));
  js_set_function_name(js, made, name.text, sizeof(name.text) - 1);

  return made;
}

template <auto Initialize>
ant_value_t library(ant_t *js) {
  return Value(Initialize(js)).raw;
}

template <auto Initialize>
bool register_module(ant_t *js, const char *specifier) {
  return Ant_Module_Register(js, specifier, library<Initialize>);
}

}
