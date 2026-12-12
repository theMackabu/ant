internal import CAnt

public final class Call {
  let core: Core
  private var raw: UnsafePointer<ant_embed_call_t>?

  init(core: Core, raw: UnsafePointer<ant_embed_call_t>) {
    self.core = core
    self.raw = raw
  }

  func invalidate() {
    raw = nil
  }

  private var info: ant_embed_call_t {
    guard let raw else {
      preconditionFailure("Call used after its host function returned")
    }
    return raw.pointee
  }

  public var isolate: Isolate {
    core.isolate
  }

  public var this: Value {
    core.wrap(info.this_value)
  }

  public var newTarget: Value {
    core.wrap(info.new_target)
  }

  public var isConstruct: Bool {
    Ant_Embed_TypeOf(info.new_target) != ANT_EMBED_TYPE_UNDEFINED
  }

  public var count: Int {
    info.nargs
  }

  public var isEmpty: Bool {
    info.nargs == 0
  }

  public func argument(_ index: Int) -> Value {
    let info = info
    guard index >= 0, index < info.nargs, let args = info.args else {
      return core.wrap(Ant_Embed_Undefined())
    }
    return core.wrap(args[index])
  }

  public subscript(index: Int) -> Value {
    argument(index)
  }

  public var arguments: [Value] {
    (0..<count).map { argument($0) }
  }
}

@available(*, unavailable)
extension Call: Sendable {}

final class FunctionBox {
  let core: Core
  let body: (Call) throws -> Value

  init(core: Core, body: @escaping (Call) throws -> Value) {
    self.core = core
    self.body = body
  }
}

func functionTrampoline(
  _ js: OpaquePointer?, _ call: UnsafePointer<ant_embed_call_t>?, _ result: UnsafeMutablePointer<ant_value_t>?
) -> Bool {
  guard let js, let call, let data = call.pointee.data else {
    result?.pointee = Ant_Embed_Undefined()
    return true
  }

  let box = Unmanaged<FunctionBox>.fromOpaque(data).takeUnretainedValue()
  let core = box.core
  let info = Call(core: core, raw: call)
  defer { info.invalidate() }

  return core.settle(js, result) {
    core.check(try box.body(info))
  }
}

func uncaughtTrampoline(
  _ js: OpaquePointer?, _ promise: ant_value_t, _ reason: ant_value_t, _ data: UnsafeMutableRawPointer?
) {
  guard let js, let data else { return }

  let core = Unmanaged<Core>.fromOpaque(data).takeUnretainedValue()
  guard let handler = core.uncaught else { return }

  let rejected = Ant_Embed_TypeOf(promise) == ANT_EMBED_TYPE_UNDEFINED ? nil : Value(core: core, js: js, raw: promise)
  handler(rejected, Value(core: core, js: js, raw: reason))
}
