internal import CAnt
import Foundation

public final class Isolate {
  public struct Options {
    public var bare: Bool
    public var web: Bool
    public var interruptible: Bool
    public var arguments: [String]
    public var heapLimit: Int

    public init(
      bare: Bool = false, web: Bool = false, interruptible: Bool = false, arguments: [String] = [], heapLimit: Int = 0
    ) {
      self.bare = bare
      self.web = web
      self.interruptible = interruptible
      self.arguments = arguments
      self.heapLimit = heapLimit
    }
  }

  let core: Core
  private let owner: Bool

  public init(options: Options = Options()) throws {
    core = try Core(
      bare: options.bare, web: options.web, interruptible: options.interruptible, arguments: options.arguments,
      heapLimit: options.heapLimit)
    owner = true
  }

  init(view core: Core) {
    self.core = core
    owner = false
  }

  deinit {
    if owner {
      core.destroy()
    }
  }

  public static func bare() throws -> Isolate {
    try Isolate(options: Options(bare: true))
  }

  public static func web() throws -> Isolate {
    try Isolate(options: Options(web: true))
  }

  public static var version: String {
    String(cString: Ant_Embed_Version())
  }

  public var isClosed: Bool {
    !core.isAlive
  }

  public func close() {
    core.destroy()
  }

  public var isInterruptible: Bool {
    core.interruptible
  }

  public var interruptHandle: InterruptHandle {
    core.interrupts
  }

  public func clearInterrupt() {
    Ant_Embed_ClearInterrupt(core.enter())
  }

  public var global: Value {
    let js = core.enter()
    return Value(core: core, js: js, raw: Ant_Embed_Global(js))
  }

  public var undefined: Value {
    core.wrap(Ant_Embed_Undefined())
  }

  public var null: Value {
    core.wrap(Ant_Embed_Null())
  }

  public func bool(_ value: Bool) -> Value {
    core.wrap(Ant_Embed_FromBoolean(value))
  }

  public func number(_ value: Double) -> Value {
    core.wrap(Ant_Embed_FromNumber(value))
  }

  public func string(_ text: String) -> Value {
    let js = core.enter()
    let raw = text.withAntUTF8 { Ant_Embed_CreateString(js, $0, $1) }
    return Value(core: core, js: js, raw: raw)
  }

  public func object() -> Value {
    let js = core.enter()
    return Value(core: core, js: js, raw: Ant_Embed_CreateObject(js))
  }

  public func array() -> Value {
    let js = core.enter()
    return Value(core: core, js: js, raw: Ant_Embed_CreateArray(js))
  }

  public func array(_ elements: [any ValueConvertible]) throws -> Value {
    let array = array()
    for element in elements {
      try array.append(element)
    }
    return array
  }

  public func promise() -> Value {
    let js = core.enter()
    return Value(core: core, js: js, raw: Ant_Embed_CreatePromise(js))
  }

  public func error(_ message: String, kind: AntError.Kind = .error) -> Value {
    let js = core.enter()
    return Value(core: core, js: js, raw: core.makeError(js, kind, message))
  }

  public func value(_ value: any ValueConvertible) -> Value {
    let converted = value.value(in: self)
    _ = core.check(converted)
    return converted
  }

  public func function(_ name: String = "", arity: Int = 0, _ body: @escaping (Call) throws -> Value) -> Value {
    let js = core.enter()
    let box = FunctionBox(core: core, body: body)
    let data = Unmanaged.passRetained(box).toOpaque()

    let raw = name.withAntUTF8 { text, length in
      Ant_Embed_CreateFunction(js, text, length, UInt32(clamping: arity), functionTrampoline, data, releaseBox)
    }
    return Value(core: core, js: js, raw: raw)
  }

  public func external(_ payload: Any) -> Value {
    let js = core.enter()
    let data = Unmanaged.passRetained(Box<Any>(payload)).toOpaque()
    let raw = Ant_Embed_CreateExternal(js, externalTag, data, releaseBox)
    return Value(core: core, js: js, raw: raw)
  }

  @discardableResult
  public func eval(_ source: String) throws -> Value {
    let js = core.enter()
    var out: ant_value_t = 0
    let ok = source.withAntUTF8 { Ant_Embed_Eval(js, $0, $1, &out) }
    return try core.finish(js, ok, out)
  }

  @discardableResult
  public func eval(_ source: String, timeout: Duration) throws -> Value {
    let js = core.enter()
    precondition(core.interruptible, "eval(_:timeout:) needs an isolate created with Options(interruptible: true)")

    let watchdog = Watchdog(core.interrupts)
    let timer = DispatchWorkItem { watchdog.fire() }
    let (seconds, attoseconds) = timeout.components
    let deadline = DispatchTime.now() + .seconds(Int(clamping: seconds)) + .nanoseconds(Int(attoseconds / 1_000_000_000))
    DispatchQueue.global().asyncAfter(deadline: deadline, execute: timer)
    defer { timer.cancel() }

    do {
      let value = try eval(source)
      if watchdog.disarm() {
        Ant_Embed_ClearInterrupt(js)
      }
      return value
    } catch let error as AntError {
      if watchdog.disarm(), !error.isInterrupt {
        Ant_Embed_ClearInterrupt(js)
      }
      throw error
    }
  }

  @discardableResult
  public func evalModule(name: String, source: String) throws -> Value {
    let js = core.enter()
    var out: ant_value_t = 0
    let ok = name.withAntUTF8 { nameText, nameLength in
      source.withAntUTF8 { Ant_Embed_EvalModule(js, nameText, nameLength, $0, $1, &out) }
    }
    return try core.finish(js, ok, out)
  }

  @discardableResult
  public func `import`(_ specifier: String) throws -> Value {
    let js = core.enter()
    var out: ant_value_t = 0
    let ok = specifier.withAntUTF8 { Ant_Embed_Import(js, $0, $1, &out) }
    return try core.finish(js, ok, out)
  }

  public func registerModule(_ specifier: String, source: String) throws {
    let js = core.enter()
    let ok = specifier.withAntUTF8 { specifierText, specifierLength in
      source.withAntUTF8 { Ant_Embed_RegisterModule(js, specifierText, specifierLength, $0, $1) }
    }
    if !ok {
      throw AntError("module specifier '\(specifier)' is invalid or already taken")
    }
  }

  public func setModuleLoader(_ loader: any ModuleLoader) {
    let js = core.enter()
    let previous = core.loader
    core.loader = loader
    Ant_Embed_SetModuleLoader(js, resolveTrampoline, loadTrampoline, Unmanaged.passUnretained(core).toOpaque())
    withExtendedLifetime(previous) {}
  }

  public func setUncaughtHandler(_ handler: ((_ promise: Value?, _ reason: Value) -> Void)?) {
    let js = core.enter()
    let previous = core.uncaught
    core.uncaught = handler
    if handler != nil {
      Ant_Embed_SetUncaughtHandler(js, uncaughtTrampoline, Unmanaged.passUnretained(core).toOpaque())
    } else {
      Ant_Embed_SetUncaughtHandler(js, nil, nil)
    }
    withExtendedLifetime(previous) {}
  }

  public func wait(_ value: Value) throws -> Value {
    let js = core.enter()
    var out: ant_value_t = 0
    let ok = Ant_Embed_Await(js, core.check(value), &out)
    return try core.finish(js, ok, out)
  }

  public func runMicrotasks() {
    Ant_Embed_RunMicrotasks(core.enter())
  }

  public func runLoop() {
    Ant_Embed_RunLoop(core.enter())
  }

  @discardableResult
  public func poll() -> Bool {
    Ant_Embed_Poll(core.enter())
  }

  public func collectGarbage() {
    Ant_Embed_CollectGarbage(core.enter())
  }
}

@available(*, unavailable)
extension Isolate: Sendable {}

nonisolated(unsafe) let externalTag = UnsafeRawPointer(UnsafeMutableRawPointer.allocate(byteCount: 1, alignment: 1))
