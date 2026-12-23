internal import CAnt
import Foundation
import Synchronization

public final class InterruptHandle: Sendable {
  private let target = Mutex<UInt>(0)

  init() {}

  func open(_ raw: OpaquePointer) {
    let address = UInt(bitPattern: raw)
    target.withLock { $0 = address }
  }

  func close() {
    target.withLock { $0 = 0 }
  }

  public func interrupt() {
    target.withLock { address in
      if let raw = OpaquePointer(bitPattern: address) {
        Ant_Embed_Interrupt(raw)
      }
    }
  }
}

final class Watchdog: Sendable {
  private let handle: InterruptHandle
  private let state = Mutex<(armed: Bool, fired: Bool)>((true, false))

  init(_ handle: InterruptHandle) {
    self.handle = handle
  }

  func fire() {
    state.withLock { state in
      if state.armed {
        handle.interrupt()
        state.fired = true
      }
    }
  }

  func disarm() -> Bool {
    state.withLock { state in
      state.armed = false
      return state.fired
    }
  }
}

final class Core {
  private(set) var raw: OpaquePointer?
  var loader: (any ModuleLoader)?
  var uncaught: ((Value?, Value) -> Void)?
  let interruptible: Bool
  let interrupts = InterruptHandle()

  private let thread: pthread_t
  private var view: Isolate?
  private var argv: UnsafeMutablePointer<UnsafeMutablePointer<CChar>?>?
  private var argc = 0
  private let hasPending = Atomic<Bool>(false)
  private let pending = Mutex<[ant_embed_handle_t]>([])

  init(bare: Bool, web: Bool, interruptible: Bool, arguments: [String], heapLimit: Int) throws {
    thread = pthread_self()
    self.interruptible = interruptible

    if !arguments.isEmpty {
      let storage = UnsafeMutablePointer<UnsafeMutablePointer<CChar>?>.allocate(capacity: arguments.count + 1)
      for (index, argument) in arguments.enumerated() {
        storage[index] = strdup(argument)
      }
      storage[arguments.count] = nil
      argv = storage
      argc = arguments.count
    }

    var options = ant_embed_options_t()
    options.flags =
      (bare ? UInt32(ANT_EMBED_BARE) : 0) | (web ? UInt32(ANT_EMBED_WEB) : 0)
      | (interruptible ? UInt32(ANT_EMBED_INTERRUPTIBLE) : 0)
    options.argc = Int32(argc)
    options.argv = argv
    options.heap_limit = heapLimit

    guard let created = Ant_Embed_Create(&options) else {
      freeArguments()
      throw AntError("failed to create an isolate")
    }
    raw = created
    interrupts.open(created)
  }

  deinit {
    freeArguments()
  }

  private func freeArguments() {
    guard let argv else { return }
    for index in 0..<argc {
      free(argv[index])
    }
    argv.deallocate()
    self.argv = nil
  }

  var isOnOwnThread: Bool {
    pthread_equal(pthread_self(), thread) != 0
  }

  var isAlive: Bool {
    precondition(isOnOwnThread, "Ant isolate used from a thread other than the one that created it")
    return raw != nil
  }

  @inline(__always)
  func enter() -> OpaquePointer {
    precondition(isOnOwnThread, "Ant isolate used from a thread other than the one that created it")
    guard let raw else {
      preconditionFailure("Ant isolate used after it was closed")
    }
    if hasPending.load(ordering: .acquiring) {
      drain(raw)
    }
    return raw
  }

  private func drain(_ raw: OpaquePointer) {
    let handles = pending.withLock { queue -> [ant_embed_handle_t] in
      hasPending.store(false, ordering: .releasing)
      let taken = queue
      queue.removeAll(keepingCapacity: true)
      return taken
    }
    for handle in handles {
      Ant_Embed_Release(raw, handle)
    }
  }

  func release(_ handle: ant_embed_handle_t) {
    if isOnOwnThread {
      if let raw {
        Ant_Embed_Release(raw, handle)
      }
      return
    }
    pending.withLock { queue in
      queue.append(handle)
      hasPending.store(true, ordering: .releasing)
    }
  }

  func destroy() {
    precondition(isOnOwnThread, "Ant isolate closed from a thread other than the one that created it")
    guard let raw else { return }

    drain(raw)
    interrupts.close()
    Ant_Embed_Destroy(raw)

    self.raw = nil
    let loader = self.loader
    let uncaught = self.uncaught
    self.loader = nil
    self.uncaught = nil
    view = nil
    withExtendedLifetime(loader) {}
    withExtendedLifetime(uncaught) {}
  }

  var isolate: Isolate {
    if let view { return view }
    let created = Isolate(view: self)
    view = created
    return created
  }

  func check(_ value: Value) -> ant_value_t {
    precondition(value.core === self, "value belongs to another isolate")
    return value.raw
  }

  func wrap(_ raw: ant_value_t) -> Value {
    Value(core: self, js: enter(), raw: raw)
  }

  func finish(_ js: OpaquePointer, _ ok: Bool, _ out: ant_value_t) throws -> Value {
    let value = Value(core: self, js: js, raw: out)
    if ok { return value }
    throw AntError(thrown: value)
  }

  func describe(_ js: OpaquePointer, _ raw: ant_value_t) -> String {
    var out: ant_value_t = 0
    if Ant_Embed_ToString(js, raw, &out), let text = string(js, out) {
      return text
    }
    return "uncaught exception"
  }

  func isHeapLimit(_ js: OpaquePointer, _ raw: ant_value_t) -> Bool {
    var code: ant_value_t = 0
    guard Ant_Embed_IsInterrupt(raw), Ant_Embed_Get(js, raw, "code", 4, &code) else { return false }
    return Ant_Embed_TypeOf(code) == ANT_EMBED_TYPE_STRING && string(js, code) == "ERR_HEAP_LIMIT_EXCEEDED"
  }

  func string(_ js: OpaquePointer, _ raw: ant_value_t) -> String? {
    var length = 0
    guard let data = Ant_Embed_StringData(js, raw, &length) else { return nil }
    return data.withMemoryRebound(to: UInt8.self, capacity: length) { bytes in
      String(decoding: UnsafeBufferPointer(start: bytes, count: length), as: UTF8.self)
    }
  }

  func settle(_ js: OpaquePointer, _ result: UnsafeMutablePointer<ant_value_t>?, _ body: () throws -> ant_value_t) -> Bool {
    do {
      let value = try body()
      result?.pointee = value
      return true
    } catch let error as AntError {
      if let thrown = error.value, thrown.core === self {
        result?.pointee = thrown.raw
      } else {
        result?.pointee = makeError(js, error.kind, error.message)
      }
      return false
    } catch {
      result?.pointee = makeError(js, .error, String(describing: error))
      return false
    }
  }

  func makeError(_ js: OpaquePointer, _ kind: AntError.Kind, _ message: String) -> ant_value_t {
    message.withAntUTF8 { text, length in
      Ant_Embed_CreateError(js, kind.raw, text, length)
    }
  }
}

final class Box<Payload> {
  let payload: Payload

  init(_ payload: Payload) {
    self.payload = payload
  }
}

func releaseBox(_ data: UnsafeMutableRawPointer?) {
  guard let data else { return }
  Unmanaged<AnyObject>.fromOpaque(data).release()
}

extension String {
  func withAntUTF8<Result>(_ body: (UnsafePointer<CChar>, Int) throws -> Result) rethrows -> Result {
    var copy = self
    return try copy.withUTF8 { bytes in
      try bytes.withMemoryRebound(to: CChar.self) { chars in
        if let base = chars.baseAddress {
          return try body(base, chars.count)
        }
        var empty: CChar = 0
        return try withUnsafePointer(to: &empty) { try body($0, 0) }
      }
    }
  }
}

func text(_ pointer: UnsafePointer<CChar>?) -> String {
  guard let pointer else { return "" }
  return String(cString: pointer)
}
