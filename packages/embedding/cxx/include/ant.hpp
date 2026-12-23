#pragma once

#include <ant/embed.h>

#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace ant {

class Isolate;
class Value;
class CallInfo;
class Exception;

enum class Type {
  Undefined,
  Null,
  Boolean,
  Number,
  BigInt,
  String,
  Symbol,
  Object,
  Function,
};

enum class ErrorKind {
  Generic,
  Type,
  Syntax,
  Reference,
  Range,
};

enum class PromiseState {
  Invalid,
  Pending,
  Fulfilled,
  Rejected,
};

struct Options {
  bool bare = false;
  bool web = false;
  bool interruptible = false;
  std::size_t heap_limit = 0;
  std::vector<std::string> argv;
};

namespace detail {

struct InterruptTarget {
  std::mutex lock;
  ant_t *js = nullptr;
};

struct Context {
  ant_t *js = nullptr;
  Isolate *isolate = nullptr;
  std::size_t refs = 1;

  void ref() noexcept { ++refs; }

  void unref() noexcept {
    if (--refs == 0) delete this;
  }

  ant_embed_handle_t retain(ant_value_t raw) noexcept {
    return js ? Ant_Embed_Retain(js, raw) : 0;
  }

  void release(ant_embed_handle_t handle) noexcept {
    if (js && handle) Ant_Embed_Release(js, handle);
  }

  ant_t *live() const {
    if (!js) throw std::logic_error("ant: the isolate has been destroyed");
    return js;
  }
};

}

class InterruptHandle {
public:
  InterruptHandle() noexcept = default;

  bool interrupt() const noexcept {
    if (!target_) return false;
    std::lock_guard<std::mutex> guard(target_->lock);
    if (!target_->js) return false;

    Ant_Embed_Interrupt(target_->js);
    return true;
  }

  bool alive() const noexcept {
    if (!target_) return false;
    std::lock_guard<std::mutex> guard(target_->lock);
    return target_->js != nullptr;
  }

private:
  friend class Isolate;

  explicit InterruptHandle(std::shared_ptr<detail::InterruptTarget> target) noexcept : target_(std::move(target)) {}

  std::shared_ptr<detail::InterruptTarget> target_;
};

namespace detail {

template <class T>
concept Character =
  std::same_as<T, char> || std::same_as<T, wchar_t> || std::same_as<T, char8_t> ||
  std::same_as<T, char16_t> || std::same_as<T, char32_t>;

template <class T>
concept Numeric = std::is_arithmetic_v<T> && !std::same_as<T, bool> && !Character<T>;

template <class T>
concept ValueLike =
  std::same_as<std::remove_cvref_t<T>, Value> ||
  std::same_as<std::remove_cvref_t<T>, bool> ||
  std::same_as<std::remove_cvref_t<T>, std::nullptr_t> ||
  Numeric<std::remove_cvref_t<T>> ||
  std::convertible_to<T, std::string_view>;

template <class T>
inline const char external_tag = 0;

inline const char external_abi_tag = 0;

struct ExternalBase {
  Context *ctx = nullptr;
  const void *tag = nullptr;
  void *object = nullptr;
  virtual ~ExternalBase() = default;
};

template <class T>
struct ExternalHolder final : ExternalBase {
  std::shared_ptr<T> owner;
};

template <class T>
void finalize(void *data) noexcept {
  T *self = static_cast<T *>(data);
  Context *ctx = self->ctx;

  delete self;
  ctx->unref();
}

}

class Value {
public:
  Value() noexcept : raw_(Ant_Embed_Undefined()) {}

  Value(detail::Context *ctx, ant_value_t raw) noexcept : ctx_(ctx), raw_(raw) {
    if (!ctx_) return;
    ctx_->ref();
    handle_ = ctx_->retain(raw_);
  }

  Value(Isolate &isolate, ant_value_t raw) noexcept;

  Value(const Value &other) noexcept : ctx_(other.ctx_), raw_(other.raw_) {
    if (!ctx_) return;
    ctx_->ref();
    if (other.handle_) handle_ = ctx_->retain(raw_);
  }

  Value(Value &&other) noexcept : ctx_(other.ctx_), raw_(other.raw_), handle_(other.handle_) {
    other.ctx_ = nullptr;
    other.raw_ = Ant_Embed_Undefined();
    other.handle_ = 0;
  }

  Value &operator=(Value other) noexcept {
    swap(other);
    return *this;
  }

  ~Value() {
    if (!ctx_) return;
    ctx_->release(handle_);
    ctx_->unref();
  }

  void swap(Value &other) noexcept {
    std::swap(ctx_, other.ctx_);
    std::swap(raw_, other.raw_);
    std::swap(handle_, other.handle_);
  }

  ant_value_t raw() const noexcept { return raw_; }
  ant_embed_handle_t handle() const noexcept { return handle_; }
  detail::Context *context() const noexcept { return ctx_; }

  Type type() const noexcept {
    switch (Ant_Embed_TypeOf(raw_)) {
      case ANT_EMBED_TYPE_NULL: return Type::Null;
      case ANT_EMBED_TYPE_BOOLEAN: return Type::Boolean;
      case ANT_EMBED_TYPE_NUMBER: return Type::Number;
      case ANT_EMBED_TYPE_BIGINT: return Type::BigInt;
      case ANT_EMBED_TYPE_STRING: return Type::String;
      case ANT_EMBED_TYPE_SYMBOL: return Type::Symbol;
      case ANT_EMBED_TYPE_OBJECT: return Type::Object;
      case ANT_EMBED_TYPE_FUNCTION: return Type::Function;
      default: return Type::Undefined;
    }
  }

  bool is_undefined() const noexcept { return type() == Type::Undefined; }
  bool is_null() const noexcept { return type() == Type::Null; }
  bool is_boolean() const noexcept { return type() == Type::Boolean; }
  bool is_number() const noexcept { return type() == Type::Number; }
  bool is_string() const noexcept { return type() == Type::String; }
  bool is_object() const noexcept { return type() == Type::Object; }
  bool is_function() const noexcept { return type() == Type::Function; }
  bool is_array() const noexcept { return Ant_Embed_IsArray(raw_); }
  bool is_promise() const noexcept { return Ant_Embed_IsPromise(raw_); }
  bool is_error() const noexcept { return Ant_Embed_IsError(raw_); }
  bool is_proxy() const noexcept { return Ant_Embed_IsProxy(raw_); }
  bool is_interrupt() const noexcept { return Ant_Embed_IsInterrupt(raw_); }
  bool is_heap_limit() const;
  bool is_external() const noexcept { return Ant_Embed_ExternalData(raw_, &detail::external_abi_tag) != nullptr; }

  bool to_boolean() const {
    if (!ctx_) return false;
    return Ant_Embed_ToBoolean(js(), raw_);
  }

  double as_number() const noexcept { return Ant_Embed_AsNumber(raw_); }
  double to_number() const;
  std::string to_string() const;
  std::string inspect() const;

  std::string_view string_view() const {
    if (!ctx_ || !is_string()) return {};
    std::size_t length = 0;
    const char *data = Ant_Embed_StringData(js(), raw_, &length);
    return data ? std::string_view(data, length) : std::string_view();
  }

  std::string as_string() const { return std::string(string_view()); }

  bool strict_equals(const Value &other) const {
    return Ant_Embed_StrictEquals(js(), raw_, other.raw_);
  }

  Value get(std::string_view key) const;
  Value get(std::uint32_t index) const;
  Value get(const Value &key) const;

  Value operator[](std::string_view key) const { return get(key); }
  Value operator[](std::uint32_t index) const { return get(index); }
  Value operator[](const Value &key) const { return get(key); }

  template <detail::ValueLike V>
  void set(std::string_view key, V &&value) const;
  template <detail::ValueLike V>
  void set(std::uint32_t index, V &&value) const;
  template <detail::ValueLike V>
  void set(const Value &key, V &&value) const;

  bool has(std::string_view key) const;
  bool has(const Value &key) const;
  bool remove(std::string_view key) const;
  bool remove(const Value &key) const;
  std::vector<std::string> keys() const;

  std::size_t length() const {
    if (!ctx_) return 0;
    return Ant_Embed_ArrayLength(js(), raw_);
  }

  template <detail::ValueLike V>
  void push(V &&value) const;

  template <detail::ValueLike This, detail::ValueLike... Args>
  Value call(This &&this_value, Args &&...args) const;

  template <detail::ValueLike... Args>
  Value operator()(Args &&...args) const;

  template <detail::ValueLike... Args>
  Value construct(Args &&...args) const;

  Value apply(const Value &this_value, std::span<const Value> args) const;

  template <detail::ValueLike V>
  void resolve(V &&value) const;
  template <detail::ValueLike V>
  void reject(V &&value) const;

  PromiseState promise_state() const;
  Value promise_result() const;

  template <class T>
  T *external_data() const noexcept {
    auto *base = static_cast<detail::ExternalBase *>(Ant_Embed_ExternalData(raw_, &detail::external_abi_tag));
    if (!base || base->tag != &detail::external_tag<T>) return nullptr;
    return static_cast<T *>(base->object);
  }

private:
  ant_t *js() const {
    if (!ctx_) throw std::logic_error("ant: the value is not attached to an isolate");
    return ctx_->live();
  }

  Value wrap(bool ok, ant_value_t out) const;

  detail::Context *ctx_ = nullptr;
  ant_value_t raw_;
  ant_embed_handle_t handle_ = 0;
};

class Exception : public std::exception {
public:
  explicit Exception(Value value) noexcept : value_(std::move(value)), message_(describe(value_)) {}

  const char *what() const noexcept override {
    return message_ ? message_->c_str() : "JavaScript exception";
  }

  const Value &value() const noexcept { return value_; }
  std::string_view message() const noexcept { return what(); }
  bool is_interrupt() const noexcept { return value_.is_interrupt(); }
  bool is_heap_limit() const { return value_.is_heap_limit(); }

private:
  static std::shared_ptr<const std::string> describe(const Value &value) noexcept {
    try {
      detail::Context *ctx = value.context();
      if (!ctx || !ctx->js) return nullptr;

      ant_t *js = ctx->js;
      ant_value_t raw = value.raw();
      ant_value_t text = Ant_Embed_Undefined();

      if (Ant_Embed_IsError(raw)) {
        ant_value_t message = Ant_Embed_Undefined();
        bool found = Ant_Embed_Get(js, raw, "message", 7, &message);
        if (found && Ant_Embed_TypeOf(message) == ANT_EMBED_TYPE_STRING) text = message;
      }

      if (Ant_Embed_TypeOf(text) != ANT_EMBED_TYPE_STRING) {
        if (!Ant_Embed_ToString(js, raw, &text)) return nullptr;
        if (Ant_Embed_TypeOf(text) != ANT_EMBED_TYPE_STRING) return nullptr;
      }

      std::size_t length = 0;
      const char *data = Ant_Embed_StringData(js, text, &length);
      if (!data) return nullptr;

      return std::make_shared<const std::string>(data, length);
    } catch (...) {
      return nullptr;
    }
  }

  Value value_;
  std::shared_ptr<const std::string> message_;
};

namespace detail {

template <ValueLike T>
ant_value_t to_raw(Context *ctx, T &&value) {
  using U = std::remove_cvref_t<T>;

  if constexpr (std::same_as<U, Value>) {
    return value.raw();
  } else if constexpr (std::same_as<U, bool>) {
    return Ant_Embed_FromBoolean(value);
  } else if constexpr (std::same_as<U, std::nullptr_t>) {
    return Ant_Embed_Null();
  } else if constexpr (Numeric<U>) {
    return Ant_Embed_FromNumber(static_cast<double>(value));
  } else {
    if (!ctx) throw std::logic_error("ant: the value is not attached to an isolate");
    std::string_view text = value;
    return Ant_Embed_CreateString(ctx->live(), text.data(), text.size());
  }
}

inline ant_value_t make_error(ant_t *js, ErrorKind kind, std::string_view message) noexcept {
  ant_embed_error_t native = ANT_EMBED_ERROR_GENERIC;

  switch (kind) {
    case ErrorKind::Generic: native = ANT_EMBED_ERROR_GENERIC; break;
    case ErrorKind::Type: native = ANT_EMBED_ERROR_TYPE; break;
    case ErrorKind::Syntax: native = ANT_EMBED_ERROR_SYNTAX; break;
    case ErrorKind::Reference: native = ANT_EMBED_ERROR_REFERENCE; break;
    case ErrorKind::Range: native = ANT_EMBED_ERROR_RANGE; break;
  }

  return Ant_Embed_CreateError(js, native, message.data(), message.size());
}

template <class Body>
bool guard(ant_t *js, ant_value_t *result, Body &&body) noexcept {
  try {
    Value value = body();
    *result = value.raw();
    return true;
  } catch (const Exception &error) {
    *result = error.value().raw();
  } catch (const std::exception &error) {
    *result = make_error(js, ErrorKind::Generic, error.what());
  } catch (...) {
    *result = make_error(js, ErrorKind::Generic, "unknown C++ exception");
  }

  return false;
}

}

class CallInfo {
public:
  CallInfo(detail::Context *ctx, const ant_embed_call_t *call) noexcept : ctx_(ctx), call_(call) {}

  CallInfo(const CallInfo &) = delete;
  CallInfo &operator=(const CallInfo &) = delete;

  Isolate &isolate() const noexcept { return *ctx_->isolate; }
  Value this_value() const noexcept { return Value(ctx_, call_->this_value); }
  Value new_target() const noexcept { return Value(ctx_, call_->new_target); }
  std::size_t size() const noexcept { return call_->nargs; }

  Value operator[](std::size_t index) const noexcept {
    return Value(ctx_, index < call_->nargs ? call_->args[index] : Ant_Embed_Undefined());
  }

private:
  detail::Context *ctx_;
  const ant_embed_call_t *call_;
};

namespace detail {

template <class F>
struct HostFunction {
  Context *ctx;
  F callable;

  static bool invoke(ant_t *js, const ant_embed_call_t *call, ant_value_t *result) noexcept {
    auto *self = static_cast<HostFunction *>(call->data);
    return guard(js, result, [&]() -> Value {
      CallInfo info(self->ctx, call);
      return self->callable(info);
    });
  }
};

}

class Isolate {
public:
  using ResolveFn = std::function<Value(std::string_view specifier, std::string_view referrer)>;
  using LoadFn = std::function<Value(std::string_view key)>;
  using UncaughtFn = std::function<void(std::optional<Value> promise, Value reason)>;

  explicit Isolate(const Options &options = {})
    : interrupt_(std::make_shared<detail::InterruptTarget>()), argv_(options.argv) {
    for (std::string &arg : argv_) argv_pointers_.push_back(arg.data());
    argv_pointers_.push_back(nullptr);

    ant_embed_options_t native = {};
    if (options.bare) native.flags |= ANT_EMBED_BARE;
    if (options.web) native.flags |= ANT_EMBED_WEB;
    if (options.interruptible) native.flags |= ANT_EMBED_INTERRUPTIBLE;
    native.argc = static_cast<int>(argv_.size());
    native.argv = argv_pointers_.data();
    native.heap_limit = options.heap_limit;

    ctx_ = new detail::Context();
    ctx_->isolate = this;
    ctx_->js = Ant_Embed_Create(&native);

    if (!ctx_->js) {
      ctx_->unref();
      throw std::runtime_error("ant: failed to create the isolate");
    }

    interrupt_->js = ctx_->js;
  }

  Isolate(const Isolate &) = delete;
  Isolate &operator=(const Isolate &) = delete;
  Isolate(Isolate &&) = delete;
  Isolate &operator=(Isolate &&) = delete;

  ~Isolate() {
    ant_t *js = ctx_->js;
    ctx_->js = nullptr;
    ctx_->isolate = nullptr;

    {
      std::lock_guard<std::mutex> guard(interrupt_->lock);
      interrupt_->js = nullptr;
    }

    Ant_Embed_Destroy(js);
    ctx_->unref();
  }

  static std::string_view version() noexcept { return Ant_Embed_Version(); }

  ant_t *raw() const noexcept { return ctx_->js; }

  Value eval(std::string_view source) {
    ant_value_t out = Ant_Embed_Undefined();
    return wrap(Ant_Embed_Eval(ctx_->js, source.data(), source.size(), &out), out);
  }

  Value eval_module(std::string_view name, std::string_view source) {
    ant_value_t out = Ant_Embed_Undefined();
    return wrap(Ant_Embed_EvalModule(ctx_->js, name.data(), name.size(), source.data(), source.size(), &out), out);
  }

  Value import(std::string_view specifier) {
    ant_value_t out = Ant_Embed_Undefined();
    return wrap(Ant_Embed_Import(ctx_->js, specifier.data(), specifier.size(), &out), out);
  }

  bool register_module(std::string_view specifier, std::string_view source) {
    return Ant_Embed_RegisterModule(ctx_->js, specifier.data(), specifier.size(), source.data(), source.size());
  }

  void set_module_loader(ResolveFn resolve, LoadFn load) {
    resolve_ = std::move(resolve);
    load_ = std::move(load);

    Ant_Embed_SetModuleLoader(
      ctx_->js, resolve_ ? &Isolate::resolve_module : nullptr,
      load_ ? &Isolate::load_module : nullptr, this
    );
  }

  void set_uncaught_handler(UncaughtFn handler) {
    uncaught_ = std::move(handler);
    Ant_Embed_SetUncaughtHandler(ctx_->js, uncaught_ ? &Isolate::report_uncaught : nullptr, this);
  }

  void clear_uncaught_handler() { set_uncaught_handler(nullptr); }

  Value global() { return Value(ctx_, Ant_Embed_Global(ctx_->js)); }
  Value undefined() { return Value(ctx_, Ant_Embed_Undefined()); }
  Value null() { return Value(ctx_, Ant_Embed_Null()); }
  Value boolean(bool value) { return Value(ctx_, Ant_Embed_FromBoolean(value)); }
  Value number(double value) { return Value(ctx_, Ant_Embed_FromNumber(value)); }

  Value string(std::string_view text) {
    return Value(ctx_, Ant_Embed_CreateString(ctx_->js, text.data(), text.size()));
  }

  Value object() { return Value(ctx_, Ant_Embed_CreateObject(ctx_->js)); }
  Value array() { return Value(ctx_, Ant_Embed_CreateArray(ctx_->js)); }
  Value promise() { return Value(ctx_, Ant_Embed_CreatePromise(ctx_->js)); }

  Value error(ErrorKind kind, std::string_view message) {
    return Value(ctx_, detail::make_error(ctx_->js, kind, message));
  }

  Value error(std::string_view message) { return error(ErrorKind::Generic, message); }

  template <detail::ValueLike T>
  Value value(T &&source) {
    return Value(ctx_, detail::to_raw(ctx_, std::forward<T>(source)));
  }

  template <class F>
    requires std::is_invocable_r_v<Value, std::decay_t<F> &, const CallInfo &>
  Value function(std::string_view name, std::uint32_t arity, F &&callable) {
    using Binding = detail::HostFunction<std::decay_t<F>>;
    auto *binding = new Binding{ctx_, std::forward<F>(callable)};

    ctx_->ref();
    ant_value_t created = Ant_Embed_CreateFunction(
      ctx_->js, name.data(), name.size(), arity,
      &Binding::invoke, binding, &detail::finalize<Binding>
    );

    if (Ant_Embed_TypeOf(created) != ANT_EMBED_TYPE_FUNCTION) {
      throw std::runtime_error("ant: failed to create a host function");
    }

    return Value(ctx_, created);
  }

  template <class F>
    requires std::is_invocable_r_v<Value, std::decay_t<F> &, const CallInfo &>
  Value function(std::string_view name, F &&callable) {
    return function(name, 0, std::forward<F>(callable));
  }

  template <class T>
  Value external(std::shared_ptr<T> object) {
    static_assert(!std::is_const_v<T> && !std::is_volatile_v<T>, "externals hold unqualified object types");

    auto *holder = new detail::ExternalHolder<T>();
    holder->ctx = ctx_;
    holder->tag = &detail::external_tag<T>;
    holder->object = object.get();
    holder->owner = std::move(object);

    using Base = detail::ExternalBase;
    ctx_->ref();
    ant_value_t created = Ant_Embed_CreateExternal(
      ctx_->js, &detail::external_abi_tag, static_cast<Base *>(holder), &detail::finalize<Base>
    );

    if (Ant_Embed_ExternalData(created, &detail::external_abi_tag) == nullptr) {
      throw std::runtime_error("ant: failed to create an external");
    }

    return Value(ctx_, created);
  }

  template <class T, class... Args>
  Value make_external(Args &&...args) {
    return external(std::make_shared<T>(std::forward<Args>(args)...));
  }

  Value await(const Value &value) {
    ant_value_t out = Ant_Embed_Undefined();
    return wrap(Ant_Embed_Await(ctx_->js, value.raw(), &out), out);
  }

  void run_loop() { Ant_Embed_RunLoop(ctx_->js); }
  bool poll() { return Ant_Embed_Poll(ctx_->js); }
  void run_microtasks() { Ant_Embed_RunMicrotasks(ctx_->js); }

  void collect_garbage() { Ant_Embed_CollectGarbage(ctx_->js); }

  InterruptHandle interrupt_handle() const noexcept { return InterruptHandle(interrupt_); }
  void clear_interrupt() { Ant_Embed_ClearInterrupt(ctx_->js); }

private:
  friend class Value;

  Value wrap(bool ok, ant_value_t out) {
    if (ok) return Value(ctx_, out);
    throw Exception(Value(ctx_, out));
  }

  static bool resolve_module(
    ant_t *js, const char *specifier, const char *referrer, void *data, ant_value_t *result
  ) noexcept {
    auto *self = static_cast<Isolate *>(data);
    return detail::guard(js, result, [&]() -> Value {
      return self->resolve_(specifier ? specifier : "", referrer ? referrer : "");
    });
  }

  static bool load_module(ant_t *js, const char *key, void *data, ant_value_t *result) noexcept {
    auto *self = static_cast<Isolate *>(data);
    return detail::guard(js, result, [&]() -> Value { return self->load_(key ? key : ""); });
  }

  static void report_uncaught(ant_t *, ant_value_t promise, ant_value_t reason, void *data) noexcept {
    auto *self = static_cast<Isolate *>(data);

    try {
      UncaughtFn handler = self->uncaught_;
      if (!handler) return;

      std::optional<Value> rejected;
      if (Ant_Embed_TypeOf(promise) != ANT_EMBED_TYPE_UNDEFINED) rejected.emplace(Value(self->ctx_, promise));
      handler(std::move(rejected), Value(self->ctx_, reason));
    } catch (...) {
    }
  }

  detail::Context *ctx_ = nullptr;
  std::shared_ptr<detail::InterruptTarget> interrupt_;
  std::vector<std::string> argv_;
  std::vector<char *> argv_pointers_;
  ResolveFn resolve_;
  LoadFn load_;
  UncaughtFn uncaught_;
};

inline Value::Value(Isolate &isolate, ant_value_t raw) noexcept : Value(isolate.ctx_, raw) {}

inline Value Value::wrap(bool ok, ant_value_t out) const {
  if (ok) return Value(ctx_, out);
  throw Exception(Value(ctx_, out));
}

inline bool Value::is_heap_limit() const {
  if (!ctx_ || !is_interrupt()) return false;
  std::string_view key = "code";
  ant_value_t out = Ant_Embed_Undefined();
  if (!Ant_Embed_Get(js(), raw_, key.data(), key.size(), &out)) return false;
  return Value(ctx_, out).string_view() == "ERR_HEAP_LIMIT_EXCEEDED";
}

inline double Value::to_number() const {
  double number = 0;
  ant_value_t out = Ant_Embed_Undefined();
  if (!Ant_Embed_ToNumber(js(), raw_, &number, &out)) throw Exception(Value(ctx_, out));
  return number;
}

inline std::string Value::to_string() const {
  ant_t *js = this->js();
  ant_value_t out = Ant_Embed_Undefined();
  if (!Ant_Embed_ToString(js, raw_, &out)) throw Exception(Value(ctx_, out));

  std::size_t length = 0;
  const char *data = Ant_Embed_StringData(js, out, &length);
  return data ? std::string(data, length) : std::string();
}

inline Value Value::get(std::string_view key) const {
  ant_value_t out = Ant_Embed_Undefined();
  return wrap(Ant_Embed_Get(js(), raw_, key.data(), key.size(), &out), out);
}

inline Value Value::get(std::uint32_t index) const {
  ant_value_t out = Ant_Embed_Undefined();
  return wrap(Ant_Embed_GetIndex(js(), raw_, index, &out), out);
}

inline Value Value::get(const Value &key) const {
  ant_value_t out = Ant_Embed_Undefined();
  return wrap(Ant_Embed_GetValue(js(), raw_, key.raw_, &out), out);
}

template <detail::ValueLike V>
void Value::set(std::string_view key, V &&value) const {
  ant_t *js = this->js();
  ant_value_t stored = detail::to_raw(ctx_, std::forward<V>(value));
  ant_value_t out = Ant_Embed_Undefined();
  if (!Ant_Embed_Set(js, raw_, key.data(), key.size(), stored, &out)) throw Exception(Value(ctx_, out));
}

template <detail::ValueLike V>
void Value::set(std::uint32_t index, V &&value) const {
  ant_t *js = this->js();
  ant_value_t stored = detail::to_raw(ctx_, std::forward<V>(value));
  ant_value_t out = Ant_Embed_Undefined();
  if (!Ant_Embed_SetIndex(js, raw_, index, stored, &out)) throw Exception(Value(ctx_, out));
}

template <detail::ValueLike V>
void Value::set(const Value &key, V &&value) const {
  ant_t *js = this->js();
  ant_value_t stored = detail::to_raw(ctx_, std::forward<V>(value));
  ant_value_t out = Ant_Embed_Undefined();
  if (!Ant_Embed_SetValue(js, raw_, key.raw_, stored, &out)) throw Exception(Value(ctx_, out));
}

inline std::string Value::inspect() const {
  ant_t *js = this->js();
  ant_value_t out = Ant_Embed_Undefined();
  if (!Ant_Embed_Inspect(js, raw_, &out)) throw Exception(Value(ctx_, out));

  std::size_t length = 0;
  const char *data = Ant_Embed_StringData(js, out, &length);
  return data ? std::string(data, length) : std::string();
}

inline bool Value::has(const Value &key) const {
  ant_t *js = this->js();
  ant_value_t out = Ant_Embed_Undefined();
  if (!Ant_Embed_HasValue(js, raw_, key.raw(), &out)) throw Exception(Value(ctx_, out));
  return Ant_Embed_ToBoolean(js, out);
}

inline bool Value::remove(const Value &key) const {
  ant_t *js = this->js();
  ant_value_t out = Ant_Embed_Undefined();
  if (!Ant_Embed_DeleteValue(js, raw_, key.raw(), &out)) throw Exception(Value(ctx_, out));
  return Ant_Embed_ToBoolean(js, out);
}

inline bool Value::has(std::string_view key) const {
  ant_t *js = this->js();
  ant_value_t out = Ant_Embed_Undefined();
  if (!Ant_Embed_Has(js, raw_, key.data(), key.size(), &out)) throw Exception(Value(ctx_, out));
  return Ant_Embed_ToBoolean(js, out);
}

inline bool Value::remove(std::string_view key) const {
  ant_t *js = this->js();
  ant_value_t out = Ant_Embed_Undefined();
  if (!Ant_Embed_Delete(js, raw_, key.data(), key.size(), &out)) throw Exception(Value(ctx_, out));
  return Ant_Embed_ToBoolean(js, out);
}

inline std::vector<std::string> Value::keys() const {
  ant_t *js = this->js();
  ant_value_t list = Ant_Embed_Undefined();
  if (!Ant_Embed_Keys(js, raw_, &list)) throw Exception(Value(ctx_, list));

  std::size_t count = Ant_Embed_ArrayLength(js, list);
  std::vector<std::string> names;
  names.reserve(count);

  for (std::size_t i = 0; i < count; i++) {
    ant_value_t key = Ant_Embed_Undefined();
    if (!Ant_Embed_GetIndex(js, list, static_cast<std::uint32_t>(i), &key)) throw Exception(Value(ctx_, key));

    std::size_t length = 0;
    const char *data = Ant_Embed_StringData(js, key, &length);
    names.emplace_back(data ? data : "", data ? length : 0);
  }

  return names;
}

template <detail::ValueLike V>
void Value::push(V &&value) const {
  ant_t *js = this->js();
  if (!is_array()) throw Exception(Value(ctx_, detail::make_error(js, ErrorKind::Type, "value is not an array")));
  Ant_Embed_ArrayPush(js, raw_, detail::to_raw(ctx_, std::forward<V>(value)));
}

template <detail::ValueLike This, detail::ValueLike... Args>
Value Value::call(This &&this_value, Args &&...args) const {
  ant_t *js = this->js();
  ant_value_t receiver = detail::to_raw(ctx_, std::forward<This>(this_value));
  std::array<ant_value_t, sizeof...(Args)> list = {detail::to_raw(ctx_, std::forward<Args>(args))...};

  ant_value_t out = Ant_Embed_Undefined();
  return wrap(Ant_Embed_Call(js, raw_, receiver, list.data(), list.size(), &out), out);
}

template <detail::ValueLike... Args>
Value Value::operator()(Args &&...args) const {
  ant_t *js = this->js();
  std::array<ant_value_t, sizeof...(Args)> list = {detail::to_raw(ctx_, std::forward<Args>(args))...};

  ant_value_t out = Ant_Embed_Undefined();
  return wrap(Ant_Embed_Call(js, raw_, Ant_Embed_Undefined(), list.data(), list.size(), &out), out);
}

template <detail::ValueLike... Args>
Value Value::construct(Args &&...args) const {
  ant_t *js = this->js();
  std::array<ant_value_t, sizeof...(Args)> list = {detail::to_raw(ctx_, std::forward<Args>(args))...};

  ant_value_t out = Ant_Embed_Undefined();
  return wrap(Ant_Embed_Construct(js, raw_, list.data(), list.size(), &out), out);
}

inline Value Value::apply(const Value &this_value, std::span<const Value> args) const {
  ant_t *js = this->js();
  std::vector<ant_value_t> list;
  list.reserve(args.size());
  for (const Value &arg : args) list.push_back(arg.raw_);

  ant_value_t out = Ant_Embed_Undefined();
  return wrap(Ant_Embed_Call(js, raw_, this_value.raw_, list.data(), list.size(), &out), out);
}

template <detail::ValueLike V>
void Value::resolve(V &&value) const {
  ant_t *js = this->js();
  if (!is_promise()) throw Exception(Value(ctx_, detail::make_error(js, ErrorKind::Type, "value is not a promise")));
  Ant_Embed_ResolvePromise(js, raw_, detail::to_raw(ctx_, std::forward<V>(value)));
}

template <detail::ValueLike V>
void Value::reject(V &&value) const {
  ant_t *js = this->js();
  if (!is_promise()) throw Exception(Value(ctx_, detail::make_error(js, ErrorKind::Type, "value is not a promise")));
  Ant_Embed_RejectPromise(js, raw_, detail::to_raw(ctx_, std::forward<V>(value)));
}

inline PromiseState Value::promise_state() const {
  if (!ctx_) return PromiseState::Invalid;

  switch (Ant_Embed_PromiseState(js(), raw_, nullptr)) {
    case ANT_EMBED_PROMISE_PENDING: return PromiseState::Pending;
    case ANT_EMBED_PROMISE_FULFILLED: return PromiseState::Fulfilled;
    case ANT_EMBED_PROMISE_REJECTED: return PromiseState::Rejected;
    default: return PromiseState::Invalid;
  }
}

inline Value Value::promise_result() const {
  ant_value_t out = Ant_Embed_Undefined();
  Ant_Embed_PromiseState(js(), raw_, &out);
  return Value(ctx_, out);
}

inline void swap(Value &left, Value &right) noexcept {
  left.swap(right);
}

}
