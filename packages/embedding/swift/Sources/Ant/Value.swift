internal import CAnt

@frozen
public enum ValueType: Sendable, Equatable {
  case undefined
  case null
  case boolean
  case number
  case bigInt
  case string
  case symbol
  case object
  case function
}

@frozen
public enum PromiseState {
  case pending
  case fulfilled(Value)
  case rejected(Value)
}

public final class Value {
  let core: Core
  let raw: ant_value_t
  private let handle: ant_embed_handle_t

  init(core: Core, js: OpaquePointer, raw: ant_value_t) {
    self.core = core
    self.raw = raw
    handle = Ant_Embed_Retain(js, raw)
  }

  deinit {
    if handle != 0 {
      core.release(handle)
    }
  }

  public var isolate: Isolate {
    _ = core.enter()
    return core.isolate
  }

  public var type: ValueType {
    _ = core.enter()
    switch Ant_Embed_TypeOf(raw) {
    case ANT_EMBED_TYPE_NULL: return .null
    case ANT_EMBED_TYPE_BOOLEAN: return .boolean
    case ANT_EMBED_TYPE_NUMBER: return .number
    case ANT_EMBED_TYPE_BIGINT: return .bigInt
    case ANT_EMBED_TYPE_STRING: return .string
    case ANT_EMBED_TYPE_SYMBOL: return .symbol
    case ANT_EMBED_TYPE_OBJECT: return .object
    case ANT_EMBED_TYPE_FUNCTION: return .function
    default: return .undefined
    }
  }

  public var isUndefined: Bool { type == .undefined }
  public var isNull: Bool { type == .null }
  public var isBoolean: Bool { type == .boolean }
  public var isNumber: Bool { type == .number }
  public var isBigInt: Bool { type == .bigInt }
  public var isString: Bool { type == .string }
  public var isSymbol: Bool { type == .symbol }
  public var isObject: Bool { type == .object }
  public var isFunction: Bool { type == .function }

  public var isNullish: Bool {
    let type = type
    return type == .undefined || type == .null
  }

  public var isArray: Bool {
    _ = core.enter()
    return Ant_Embed_IsArray(raw)
  }

  public var isPromise: Bool {
    _ = core.enter()
    return Ant_Embed_IsPromise(raw)
  }

  public var isError: Bool {
    _ = core.enter()
    return Ant_Embed_IsError(raw)
  }

  public var isProxy: Bool {
    _ = core.enter()
    return Ant_Embed_IsProxy(raw)
  }

  public var isTruthy: Bool {
    Ant_Embed_ToBoolean(core.enter(), raw)
  }

  public var asBool: Bool? {
    isBoolean ? isTruthy : nil
  }

  public var asNumber: Double? {
    isNumber ? Ant_Embed_AsNumber(raw) : nil
  }

  public var asString: String? {
    core.string(core.enter(), raw)
  }

  public func toNumber() throws -> Double {
    let js = core.enter()
    var number = 0.0
    var out: ant_value_t = 0
    if Ant_Embed_ToNumber(js, raw, &number, &out) {
      return number
    }
    throw AntError(thrown: Value(core: core, js: js, raw: out))
  }

  public func toString() throws -> String {
    let js = core.enter()
    var out: ant_value_t = 0
    let ok = Ant_Embed_ToString(js, raw, &out)
    return try core.finish(js, ok, out).asString ?? ""
  }

  public func inspect() throws -> String {
    let js = core.enter()
    var out: ant_value_t = 0
    let ok = Ant_Embed_Inspect(js, raw, &out)
    return try core.finish(js, ok, out).asString ?? ""
  }

  public func strictEquals(_ other: Value) -> Bool {
    Ant_Embed_StrictEquals(core.enter(), raw, core.check(other))
  }

  public func get(_ key: String) throws -> Value {
    let js = core.enter()
    var out: ant_value_t = 0
    let ok = key.withAntUTF8 { Ant_Embed_Get(js, raw, $0, $1, &out) }
    return try core.finish(js, ok, out)
  }

  public func set(_ key: String, _ value: any ValueConvertible) throws {
    let value = converted(value)
    let js = core.enter()
    var out: ant_value_t = 0
    let ok = withExtendedLifetime(value) {
      key.withAntUTF8 { Ant_Embed_Set(js, raw, $0, $1, value.raw, &out) }
    }
    _ = try core.finish(js, ok, out)
  }

  public func has(_ key: String) throws -> Bool {
    let js = core.enter()
    var out: ant_value_t = 0
    let ok = key.withAntUTF8 { Ant_Embed_Has(js, raw, $0, $1, &out) }
    return try core.finish(js, ok, out).isTruthy
  }

  @discardableResult
  public func delete(_ key: String) throws -> Bool {
    let js = core.enter()
    var out: ant_value_t = 0
    let ok = key.withAntUTF8 { Ant_Embed_Delete(js, raw, $0, $1, &out) }
    return try core.finish(js, ok, out).isTruthy
  }

  public func get(_ key: Value) throws -> Value {
    let js = core.enter()
    var out: ant_value_t = 0
    let ok = Ant_Embed_GetValue(js, raw, core.check(key), &out)
    return try core.finish(js, ok, out)
  }

  public func set(_ key: Value, _ value: any ValueConvertible) throws {
    let value = converted(value)
    let js = core.enter()
    var out: ant_value_t = 0
    let ok = withExtendedLifetime(value) {
      Ant_Embed_SetValue(js, raw, core.check(key), value.raw, &out)
    }
    _ = try core.finish(js, ok, out)
  }

  public func has(_ key: Value) throws -> Bool {
    let js = core.enter()
    var out: ant_value_t = 0
    let ok = Ant_Embed_HasValue(js, raw, core.check(key), &out)
    return try core.finish(js, ok, out).isTruthy
  }

  @discardableResult
  public func delete(_ key: Value) throws -> Bool {
    let js = core.enter()
    var out: ant_value_t = 0
    let ok = Ant_Embed_DeleteValue(js, raw, core.check(key), &out)
    return try core.finish(js, ok, out).isTruthy
  }

  public func get(at index: Int) throws -> Value {
    let js = core.enter()
    var out: ant_value_t = 0
    let ok = Ant_Embed_GetIndex(js, raw, elementIndex(index), &out)
    return try core.finish(js, ok, out)
  }

  public func set(at index: Int, _ value: any ValueConvertible) throws {
    let value = converted(value)
    let js = core.enter()
    var out: ant_value_t = 0
    let ok = withExtendedLifetime(value) {
      Ant_Embed_SetIndex(js, raw, elementIndex(index), value.raw, &out)
    }
    _ = try core.finish(js, ok, out)
  }

  public subscript(key: String) -> Value {
    get throws { try get(key) }
  }

  public subscript(key: Value) -> Value {
    get throws { try get(key) }
  }

  public subscript(index: Int) -> Value {
    get throws { try get(at: index) }
  }

  public func keys() throws -> [String] {
    let js = core.enter()
    var out: ant_value_t = 0
    let ok = Ant_Embed_Keys(js, raw, &out)
    let keys = try core.finish(js, ok, out)
    return try (0..<keys.count).map { try keys.get(at: $0).toString() }
  }

  public var count: Int {
    Ant_Embed_ArrayLength(core.enter(), raw)
  }

  public var isEmpty: Bool {
    count == 0
  }

  public func append(_ value: any ValueConvertible) throws {
    let value = converted(value)
    let js = core.enter()
    guard Ant_Embed_IsArray(raw) else {
      throw AntError.typeError("append() requires an array")
    }
    withExtendedLifetime(value) {
      Ant_Embed_ArrayPush(js, raw, value.raw)
    }
  }

  public func toArray() throws -> [Value] {
    try (0..<count).map { try get(at: $0) }
  }

  @discardableResult
  public func call(this: Value? = nil, arguments: [any ValueConvertible] = []) throws -> Value {
    let values = arguments.map { converted($0) }
    let js = core.enter()
    let receiver = this.map { core.check($0) } ?? Ant_Embed_Undefined()
    var out: ant_value_t = 0

    let ok = withExtendedLifetime(values) {
      values.map(\.raw).withUnsafeBufferPointer { raws in
        Ant_Embed_Call(js, raw, receiver, raws.baseAddress, raws.count, &out)
      }
    }
    return try core.finish(js, ok, out)
  }

  @discardableResult
  public func callMethod(_ name: String, arguments: [any ValueConvertible] = []) throws -> Value {
    try get(name).call(this: self, arguments: arguments)
  }

  public func construct(arguments: [any ValueConvertible] = []) throws -> Value {
    let values = arguments.map { converted($0) }
    let js = core.enter()
    var out: ant_value_t = 0

    let ok = withExtendedLifetime(values) {
      values.map(\.raw).withUnsafeBufferPointer { raws in
        Ant_Embed_Construct(js, raw, raws.baseAddress, raws.count, &out)
      }
    }
    return try core.finish(js, ok, out)
  }

  public var externalPayload: Any? {
    _ = core.enter()
    guard let data = Ant_Embed_ExternalData(raw, externalTag) else { return nil }
    return Unmanaged<Box<Any>>.fromOpaque(data).takeUnretainedValue().payload
  }

  public func external<Payload>(as type: Payload.Type = Payload.self) -> Payload? {
    externalPayload as? Payload
  }

  public func resolve(_ value: any ValueConvertible) throws {
    let value = converted(value)
    let js = core.enter()
    guard Ant_Embed_IsPromise(raw) else {
      throw AntError.typeError("resolve() requires a promise")
    }
    withExtendedLifetime(value) {
      Ant_Embed_ResolvePromise(js, raw, value.raw)
    }
  }

  public func reject(_ value: any ValueConvertible) throws {
    let value = converted(value)
    let js = core.enter()
    guard Ant_Embed_IsPromise(raw) else {
      throw AntError.typeError("reject() requires a promise")
    }
    withExtendedLifetime(value) {
      Ant_Embed_RejectPromise(js, raw, value.raw)
    }
  }

  public var promiseState: PromiseState? {
    let js = core.enter()
    var out: ant_value_t = 0
    switch Ant_Embed_PromiseState(js, raw, &out) {
    case ANT_EMBED_PROMISE_PENDING: return .pending
    case ANT_EMBED_PROMISE_FULFILLED: return .fulfilled(Value(core: core, js: js, raw: out))
    case ANT_EMBED_PROMISE_REJECTED: return .rejected(Value(core: core, js: js, raw: out))
    default: return nil
    }
  }

  public func wait() throws -> Value {
    let js = core.enter()
    var out: ant_value_t = 0
    let ok = Ant_Embed_Await(js, raw, &out)
    return try core.finish(js, ok, out)
  }

  private func converted(_ value: any ValueConvertible) -> Value {
    let converted = value.value(in: core.isolate)
    _ = core.check(converted)
    return converted
  }

  private func elementIndex(_ index: Int) -> UInt32 {
    guard let converted = UInt32(exactly: index) else {
      preconditionFailure("index \(index) is outside the range of a JavaScript array index")
    }
    return converted
  }
}

@available(*, unavailable)
extension Value: Sendable {}

extension Value: CustomStringConvertible, CustomDebugStringConvertible {
  public var description: String {
    do {
      return try toString()
    } catch {
      return "<\(error)>"
    }
  }

  public var debugDescription: String {
    do {
      return try inspect()
    } catch {
      return "<\(error)>"
    }
  }
}

public protocol ValueConvertible {
  func value(in isolate: Isolate) -> Value
}

extension Value: ValueConvertible {
  public func value(in isolate: Isolate) -> Value {
    self
  }
}

extension Bool: ValueConvertible {
  public func value(in isolate: Isolate) -> Value {
    isolate.bool(self)
  }
}

extension Double: ValueConvertible {
  public func value(in isolate: Isolate) -> Value {
    isolate.number(self)
  }
}

extension Float: ValueConvertible {
  public func value(in isolate: Isolate) -> Value {
    isolate.number(Double(self))
  }
}

extension Int: ValueConvertible {
  public func value(in isolate: Isolate) -> Value {
    isolate.number(Double(self))
  }
}

extension Int32: ValueConvertible {
  public func value(in isolate: Isolate) -> Value {
    isolate.number(Double(self))
  }
}

extension UInt32: ValueConvertible {
  public func value(in isolate: Isolate) -> Value {
    isolate.number(Double(self))
  }
}

extension String: ValueConvertible {
  public func value(in isolate: Isolate) -> Value {
    isolate.string(self)
  }
}

extension Substring: ValueConvertible {
  public func value(in isolate: Isolate) -> Value {
    isolate.string(String(self))
  }
}

extension Optional: ValueConvertible where Wrapped: ValueConvertible {
  public func value(in isolate: Isolate) -> Value {
    switch self {
    case .some(let wrapped): wrapped.value(in: isolate)
    case .none: isolate.null
    }
  }
}
