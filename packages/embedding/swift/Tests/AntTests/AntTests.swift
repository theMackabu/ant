import Ant
import Foundation
import XCTest

final class Counter {
  var count = 0
}

final class Tracker {
  let label: String
  private let counter: Counter

  init(_ counter: Counter, label: String = "") {
    self.counter = counter
    self.label = label
  }

  deinit {
    counter.count += 1
  }
}

final class Transfer<Payload>: @unchecked Sendable {
  var payload: Payload?

  init(_ payload: Payload) {
    self.payload = payload
  }
}

func churn(_ js: Isolate) throws {
  for _ in 0..<3 {
    try js.eval("for (let i = 0; i < 20000; i++) ({ junk: [i, 'x' + i] })")
    js.collectGarbage()
  }
}

func thrown<Result>(_ body: () throws -> Result, file: StaticString = #filePath, line: UInt = #line) -> AntError {
  do {
    _ = try body()
    XCTFail("expected an AntError", file: file, line: line)
  } catch let error as AntError {
    return error
  } catch {
    XCTFail("expected an AntError, got \(error)", file: file, line: line)
  }
  return AntError("no error was thrown")
}

func runOnThread(_ body: @escaping @Sendable () -> Void) {
  let done = DispatchSemaphore(value: 0)
  let thread = Thread {
    body()
    done.signal()
  }
  thread.start()
  done.wait()
}

func interrupted(_ body: () throws -> Value, file: StaticString = #filePath, line: UInt = #line) {
  let error = thrown(body, file: file, line: line)
  XCTAssertTrue(error.isInterrupt, "expected an interrupt, got \(error)", file: file, line: line)
}

func interruptLater(_ handle: InterruptHandle, after delay: TimeInterval = 0.03) -> DispatchSemaphore {
  let done = DispatchSemaphore(value: 0)
  let thread = Thread {
    Thread.sleep(forTimeInterval: delay)
    handle.interrupt()
    done.signal()
  }
  thread.start()
  return done
}

final class AntTests: XCTestCase {
  func testValuesRoundTrip() throws {
    let js = try Isolate()

    XCTAssertEqual(try js.eval("1 + 2 * 3").asNumber, 7)
    XCTAssertEqual(try js.eval("'a' + 'b'").asString, "ab")
    XCTAssertEqual(try js.eval("true").asBool, true)
    XCTAssertNil(try js.eval("'x'").asNumber)
    XCTAssertNil(try js.eval("1").asString)
    XCTAssertNil(try js.eval("1").asBool)

    XCTAssertEqual(js.undefined.type, .undefined)
    XCTAssertEqual(js.null.type, .null)
    XCTAssertEqual(js.bool(false).type, .boolean)
    XCTAssertEqual(js.number(1).type, .number)
    XCTAssertEqual(try js.eval("10n").type, .bigInt)
    XCTAssertEqual(js.string("s").type, .string)
    XCTAssertEqual(try js.eval("Symbol()").type, .symbol)
    XCTAssertEqual(try js.eval("new Map()").type, .object)
    XCTAssertEqual(try js.eval("Math.max").type, .function)
    XCTAssertTrue(try js.eval("[1]").isArray)
    XCTAssertFalse(js.object().isArray)
    XCTAssertTrue(try js.eval("Promise.resolve()").isPromise)
    XCTAssertTrue(try js.eval("new TypeError('x')").isError)
    XCTAssertTrue(js.null.isNullish)
    XCTAssertFalse(js.number(0).isNullish)

    let text = js.string("h\u{e9}llo \u{1f41c}")
    XCTAssertEqual(text.asString, "h\u{e9}llo \u{1f41c}")
    XCTAssertEqual(try text["length"].asNumber, 8)
    XCTAssertEqual(js.string("").asString, "")
    XCTAssertEqual(js.string("a\0b").asString, "a\0b")

    XCTAssertEqual(try js.eval("'42'").toNumber(), 42)
    XCTAssertThrowsError(try js.eval("Symbol()").toNumber())
    XCTAssertEqual(try js.eval("[1, [2, 3]]").toString(), "1,2,3")
    XCTAssertEqual("\(try js.eval("({ toString() { return 'custom' } })"))", "custom")

    XCTAssertTrue(js.number(0).isTruthy == false)
    XCTAssertTrue(js.string("x").isTruthy)
    XCTAssertTrue(js.string("same").strictEquals(try js.eval("'sa' + 'me'")))
    XCTAssertFalse(js.number(1).strictEquals(js.string("1")))
    XCTAssertTrue(js.value(3).strictEquals(js.number(3)))
    XCTAssertTrue(js.value(Double?.none).isNull)
    XCTAssertTrue(js.value(String?.some("x")).isString)
    XCTAssertFalse(Isolate.version.isEmpty)
  }

  func testObjectsAndArrays() throws {
    let js = try Isolate()
    let object = js.object()

    try object.set("name", "ant")
    try object.set("count", 3)
    try object.set("nested", js.eval("({ deep: [1, 2, 3] })"))

    XCTAssertEqual(try object.get("name").asString, "ant")
    XCTAssertTrue(try object["missing"].isUndefined)
    XCTAssertTrue(try object.has("count"))
    XCTAssertTrue(try object.delete("count"))
    XCTAssertFalse(try object.has("count"))
    XCTAssertEqual(try object.keys(), ["name", "nested"])
    XCTAssertEqual(try object["nested"]["deep"].count, 3)

    let symbol = try js.eval("Symbol.for('key')")
    XCTAssertFalse(try object.has(symbol))
    try object.set(symbol, 9)
    XCTAssertEqual(try object[symbol].asNumber, 9)
    XCTAssertTrue(try object.has(symbol))
    XCTAssertTrue(try object.delete(symbol))
    XCTAssertFalse(try object.has(symbol))
    XCTAssertThrowsError(try js.number(1).has(symbol))

    XCTAssertEqual(try js.string("quoted").inspect(), "'quoted'")
    XCTAssertEqual(String(reflecting: try js.eval("[1, 'two']")), "[ 1, 'two' ]")
    XCTAssertEqual(String(describing: try js.eval("[1, 'two']")), "1,two")

    let array = js.array()
    for n in 0..<4 {
      try array.append(n * 10)
    }
    try array.set(at: 5, "tail")
    XCTAssertEqual(array.count, 6)
    XCTAssertEqual(try array[2].asNumber, 20)
    XCTAssertTrue(try array[4].isUndefined)

    let items = try array.toArray()
    XCTAssertEqual(items.count, 6)
    XCTAssertEqual(items[5].asString, "tail")

    try js.global.set("hostArray", array)
    XCTAssertEqual(try js.eval("hostArray.filter(x => typeof x === 'number').length").asNumber, 4)

    let literal = try js.array([1, "two", true, js.null, Double?.none])
    try js.global.set("literal", literal)
    XCTAssertEqual(try js.eval("JSON.stringify(literal)").asString, "[1,\"two\",true,null,null]")

    XCTAssertTrue(object.isEmpty)
    XCTAssertEqual(thrown { try object.append(1) }.message, "append() requires an array")
    XCTAssertEqual(object.count, 0)
  }

  func testErrorsCarryTheThrownValue() throws {
    let js = try Isolate()

    let syntax = thrown { try js.eval("let x = {") }
    XCTAssertTrue(syntax.isThrown)
    XCTAssertTrue(syntax.message.hasPrefix("SyntaxError"), syntax.message)
    XCTAssertEqual(try syntax.value?["name"].asString, "SyntaxError")

    let primitive = thrown { try js.eval("throw 42") }
    XCTAssertEqual(primitive.message, "42")
    XCTAssertEqual(primitive.value?.asNumber, 42)

    let marker = try js.eval("globalThis.marker = { tag: 'original' }; marker")
    let identity = thrown { try js.eval("throw marker") }
    XCTAssertTrue(try XCTUnwrap(identity.value).strictEquals(marker))

    let getter = try js.eval("({ get boom() { throw new RangeError('getter failed') } })")
    XCTAssertEqual(thrown { try getter["boom"] }.description, "RangeError: getter failed")

    let setter = try js.eval("({ set boom(v) { throw new Error('setter failed') } })")
    XCTAssertEqual(thrown { try setter.set("boom", 1) }.description, "Error: setter failed")
    XCTAssertEqual(thrown { try setter.set("boom", 1) }.localizedDescription, "Error: setter failed")

    XCTAssertEqual(thrown { try js.null.get("x") }.description, "TypeError: Cannot read properties of null")
    XCTAssertThrowsError(try js.undefined.set("x", 1))
    XCTAssertThrowsError(try js.number(1).call())
    XCTAssertThrowsError(try js.eval("(() => 1)").construct())
    XCTAssertEqual(try js.eval("2 + 2").asNumber, 4)

    let host = js.error("out of range", kind: .range)
    XCTAssertTrue(host.isError)
    XCTAssertEqual(try host.toString(), "RangeError: out of range")
    XCTAssertEqual(try js.error("t", kind: .type)["name"].asString, "TypeError")
    XCTAssertEqual(try js.error("s", kind: .syntax)["name"].asString, "SyntaxError")
    XCTAssertEqual(try js.error("r", kind: .reference)["name"].asString, "ReferenceError")
    XCTAssertEqual(try js.error("plain")["name"].asString, "Error")

    let plain = AntError("host side", kind: .type)
    XCTAssertFalse(plain.isThrown)
    XCTAssertNil(plain.value)
    XCTAssertEqual(plain.kind, .type)
  }

  func testHostFunctions() throws {
    struct Refusal: Error, CustomStringConvertible {
      var description: String { "refused by the host" }
    }

    let js = try Isolate()
    let global = js.global
    var calls = 0

    let add = js.function("add", arity: 2) { call in
      calls += 1
      guard let a = call[0].asNumber, let b = call[1].asNumber else {
        throw AntError.typeError("add() expects two numbers, got \(call.count)")
      }
      return call.isolate.number(a + b)
    }

    try global.set("add", add)
    XCTAssertEqual(try js.eval("add(10, 32)").asNumber, 42)
    XCTAssertEqual(try js.eval("add.name + ':' + add.length").asString, "add:2")
    XCTAssertEqual(try add.call(arguments: [1, 2]).asNumber, 3)
    XCTAssertEqual(calls, 2)

    let caught = try js.eval("try { add(1) } catch (e) { e.constructor.name + ': ' + e.message }")
    XCTAssertEqual(caught.asString, "TypeError: add() expects two numbers, got 1")
    XCTAssertEqual(thrown { try add.call() }.description, "TypeError: add() expects two numbers, got 0")

    var escaped: Call?
    try global.set("readThis", js.function("readThis") { call in
      XCTAssertFalse(call.isConstruct)
      XCTAssertTrue(call.newTarget.isUndefined)
      XCTAssertTrue(call[7].isUndefined)
      XCTAssertTrue(call.isEmpty)
      escaped = call
      return try call.this["name"]
    })
    XCTAssertEqual(try js.eval("readThis.call({ name: 'receiver' })").asString, "receiver")
    XCTAssertNotNil(escaped)

    try global.set("Point", js.function("Point", arity: 1) { call in
      XCTAssertTrue(call.isConstruct)
      XCTAssertEqual(call.arguments.count, 1)
      try call.this.set("x", call[0])
      return call.isolate.undefined
    })
    XCTAssertEqual(try js.eval("const p = new Point(5); p instanceof Point ? p.x : -1").asNumber, 5)

    try global.set("relay", js.function("relay", arity: 1) { call in try call[0].call() })
    let identity = try js.eval(
      """
      const marker = { tag: 'original' };
      try { relay(() => { throw marker }) } catch (e) { e === marker }
      """
    )
    XCTAssertEqual(identity.asBool, true)

    try global.set("rethrow", js.function("rethrow", arity: 1) { call in throw AntError(throwing: call[0]) })
    XCTAssertEqual(try js.eval("const sent = {}; try { rethrow(sent) } catch (e) { e === sent }").asBool, true)
    XCTAssertEqual(try js.eval("try { rethrow(7) } catch (e) { e }").asNumber, 7)

    try global.set("refuse", js.function("refuse") { _ in throw Refusal() })
    let refused = try js.eval("try { refuse() } catch (e) { e.constructor.name + ': ' + e.message }")
    XCTAssertEqual(refused.asString, "Error: refused by the host")
    XCTAssertEqual(thrown { try js.eval("refuse()") }.description, "Error: refused by the host")

    try global.set("range", js.function("range") { _ in throw AntError.rangeError("too big") })
    XCTAssertEqual(try js.eval("try { range() } catch (e) { e instanceof RangeError }").asBool, true)

    let other = try Isolate()
    let foreign = thrown { try other.eval("throw new TypeError('from elsewhere')") }
    try global.set("foreign", js.function("foreign") { _ in throw foreign })
    XCTAssertEqual(try js.eval("try { foreign() } catch (e) { e.message }").asString, "TypeError: from elsewhere")

    XCTAssertEqual(try js.eval("add(1, 1)").asNumber, 2)
  }

  func testClosuresAreReleasedWithTheirFunction() throws {
    let released = Counter()

    do {
      let js = try Isolate()
      for _ in 0..<8 {
        let captured = Tracker(released)
        _ = js.function("temporary") { call in
          withExtendedLifetime(captured) { call.isolate.undefined }
        }
      }
      XCTAssertEqual(released.count, 0)

      try churn(js)
      let afterCollection = released.count
      XCTAssertGreaterThan(afterCollection, 0, "collected functions release their closures")

      let captured = Tracker(released)
      try js.global.set("kept", js.function("kept") { call in
        withExtendedLifetime(captured) { call.isolate.undefined }
      })
      try churn(js)
      XCTAssertLessThan(released.count, 9, "a reachable function keeps its closure")
      XCTAssertTrue(try js.eval("kept()").isUndefined)
    }

    XCTAssertEqual(released.count, 9)
  }

  @inline(never)
  func buildGraph(_ js: Isolate, into kept: inout [Value]) throws {
    for index in 0..<256 {
      kept.append(try js.eval("({ index: \(index), label: 'item-' + \(index), items: [\(index)] })"))
    }
  }

  func testHeapStoredValuesSurviveCollection() throws {
    let js = try Isolate()
    var kept: [Value] = []
    try buildGraph(js, into: &kept)

    for _ in 0..<200_000 {
      _ = js.object()
    }
    try churn(js)

    for (index, value) in kept.enumerated() {
      XCTAssertEqual(try value["label"].asString, "item-\(index)")
      XCTAssertEqual(try value["items"][0].asNumber, Double(index))
    }

    let copies = Array(kept)
    kept.removeAll()
    try churn(js)
    XCTAssertEqual(try copies[255]["index"].asNumber, 255)
  }

  func testClosuresMayOwnValues() throws {
    let js = try Isolate()

    for round in 0..<16 {
      let held = try js.eval("({ round: \(round) })")
      let reader = js.function("reader") { _ in try held["round"] }
      XCTAssertEqual(try reader.call().asNumber, Double(round))
      if round == 15 {
        try js.global.set("lastReader", reader)
      }
    }

    try churn(js)
    XCTAssertEqual(try js.eval("lastReader()").asNumber, 15)
  }

  func testValuesOutliveTheirIsolate() throws {
    let js = try Isolate()
    let kept = try js.eval("({ secret: 'kept by swift' })")
    let holder = js.function("holder") { _ in kept }

    XCTAssertFalse(js.isClosed)
    js.close()
    XCTAssertTrue(js.isClosed)
    js.close()
    withExtendedLifetime((kept, holder)) {}
  }

  func testValuesReleasedOnAnotherThreadAreDrained() throws {
    let released = Counter()
    let js = try Isolate()

    let transfer = Transfer((0..<32).map { _ in js.external(Tracker(released)) })
    runOnThread {
      transfer.payload = nil
    }

    XCTAssertEqual(released.count, 0)
    try churn(js)
    XCTAssertGreaterThan(released.count, 0, "handles queued by another thread are released on the next call")
  }

  func testPromisesAndEventLoop() throws {
    let js = try Isolate()

    let promise = js.promise()
    guard case .pending = promise.promiseState else {
      return XCTFail("a new promise is pending")
    }
    XCTAssertNil(js.number(1).promiseState)
    XCTAssertThrowsError(try js.number(1).resolve(1))
    XCTAssertThrowsError(try js.object().reject(1))

    try js.global.set("hostPromise", promise)
    try js.eval("globalThis.seen = []; hostPromise.then(v => seen.push(v))")
    try promise.resolve("resolved")
    js.runMicrotasks()
    XCTAssertEqual(try js.eval("seen.join()").asString, "resolved")
    guard case .fulfilled(let value) = promise.promiseState else {
      return XCTFail("the promise is fulfilled")
    }
    XCTAssertEqual(value.asString, "resolved")

    let rejected = js.promise()
    try rejected.reject(7)
    guard case .rejected(let reason) = rejected.promiseState else {
      return XCTFail("the promise is rejected")
    }
    XCTAssertEqual(reason.asNumber, 7)
    XCTAssertEqual(thrown { try js.wait(rejected) }.value?.asNumber, 7)

    XCTAssertEqual(try js.wait(js.number(5)).asNumber, 5)

    let delayed = try js.eval("new Promise(resolve => setTimeout(() => resolve('later'), 10))")
    XCTAssertEqual(try delayed.wait().asString, "later")

    let failing = try js.eval("(async () => { await null; throw new Error('async failure') })()")
    XCTAssertEqual(thrown { try js.wait(failing) }.description, "Error: async failure")

    try js.eval(
      """
      globalThis.order = [];
      setTimeout(() => order.push('b'), 20);
      setTimeout(() => order.push('a'), 5);
      queueMicrotask(() => order.push('micro'));
      order.push('sync')
      """
    )
    js.runLoop()
    XCTAssertEqual(try js.eval("order.join()").asString, "sync,micro,a,b")

    try js.eval("globalThis.polled = false; setTimeout(() => { polled = true }, 5)")
    while js.poll() {}
    XCTAssertTrue(try js.eval("polled").isTruthy)
  }

  func testModules() throws {
    let js = try Isolate()

    let counter = try js.evalModule(
      name: "embed/counter.mjs",
      source: "let count = 0; export function increment() { return ++count } export const label = 'module';"
    )
    XCTAssertEqual(try counter["label"].asString, "module")
    for _ in 0..<3 {
      try counter.callMethod("increment")
    }
    XCTAssertEqual(try counter.callMethod("increment").asNumber, 4)

    let traced = try js.evalModule(
      name: "embed/traced.mjs",
      source: "export function trace() {\n  return new Error('here').stack\n}"
    )
    let stack = try XCTUnwrap(try traced.callMethod("trace").asString)
    XCTAssertTrue(stack.contains("at trace (embed/traced.mjs:2:"), stack)

    XCTAssertThrowsError(try js.evalModule(name: "embed/broken.mjs", source: "export const = 1"))
    XCTAssertThrowsError(try js.evalModule(name: "bad\0name.mjs", source: "export {}"))

    try js.registerModule("host:library", source: "export const answer = 42; export default 'host library';")
    XCTAssertThrowsError(try js.registerModule("host:library", source: "export {}"))

    let consumer = try js.evalModule(
      name: "embed/consumer.mjs",
      source: "import text, { answer } from 'host:library'; export const seen = text + ':' + answer;"
    )
    XCTAssertEqual(try consumer["seen"].asString, "host library:42")

    XCTAssertTrue(try js.import("node:path")["join"].isFunction)
    XCTAssertEqual(try js.import("host:library")["answer"].asNumber, 42)
    XCTAssertThrowsError(try js.import("host:missing"))
  }

  final class Sandbox: ModuleLoader {
    var resolved: [String] = []
    var loaded: [String] = []

    func resolve(_ specifier: String, from referrer: String, in isolate: Isolate) throws -> Value? {
      XCTAssertTrue(referrer.hasPrefix("sandbox/"), referrer)
      resolved.append(specifier)
      switch specifier {
      case "./math": return isolate.string("app:math")
      case "host:config": return isolate.string("app:config")
      case "host:denied": throw AntError("denied by host")
      default: return nil
      }
    }

    func load(_ key: String, in isolate: Isolate) throws -> Value {
      loaded.append(key)
      switch key {
      case "app:math":
        return isolate.string("export const square = x => x * x;")
      case "app:config":
        let config = isolate.object()
        try config.set("limit", 3)
        return config
      default:
        throw AntError("unknown key \(key)")
      }
    }
  }

  func testBareIsolateWithLoader() throws {
    weak var released: Sandbox?

    do {
      let js = try Isolate.bare()
      XCTAssertEqual(try js.eval("typeof process").asString, "undefined")
      XCTAssertThrowsError(try js.evalModule(name: "sandbox/untrusted.mjs", source: "import fs from 'node:fs';"))

      let sandbox = Sandbox()
      released = sandbox
      js.setModuleLoader(sandbox)

      let main = try js.evalModule(
        name: "sandbox/main.mjs",
        source: """
          import { square } from './math';
          import config from 'host:config';
          export const area = square(config.limit);
          """
      )
      XCTAssertEqual(try main["area"].asNumber, 9)
      XCTAssertEqual(sandbox.resolved, ["./math", "host:config"])
      XCTAssertEqual(sandbox.loaded, ["app:math", "app:config"])

      sandbox.resolved.removeAll()
      sandbox.loaded.removeAll()

      let dynamic = try js.evalModule(
        name: "sandbox/dynamic.mjs",
        source: """
          export let seen = [];
          import('./math').then(m => seen.push(m.square(4)));
          import('host:unknown').catch(e => seen.push(e.constructor.name));
          """
      )
      for _ in 0..<8 {
        js.runMicrotasks()
      }
      XCTAssertEqual(try dynamic["seen"].count, 2)
      XCTAssertEqual(try dynamic["seen"].toArray().compactMap(\.asNumber), [16])
      XCTAssertEqual(sandbox.resolved.sorted(), ["./math", "host:unknown"], "one resolve per dynamic import")
      XCTAssertEqual(sandbox.loaded, [])

      let denied = thrown { try js.evalModule(name: "sandbox/denied.mjs", source: "import 'host:denied';") }
      XCTAssertEqual(denied.description, "Error: denied by host")

      let missing = thrown { try js.evalModule(name: "sandbox/missing.mjs", source: "import 'node:fs';") }
      XCTAssertEqual(missing.value?.isError, true)
    }

    XCTAssertNil(released, "the loader is released with its isolate")
  }

  func testUncaughtHandler() throws {
    let dropped = Counter()

    do {
      let js = try Isolate()
      let tracker = Tracker(dropped)
      var promises: [Value?] = []
      var messages: [String?] = []

      js.setUncaughtHandler { promise, reason in
        _ = tracker
        promises.append(promise)
        messages.append(try? reason["message"].asString)
        XCTAssertEqual(try? reason.isolate.eval("20 + 1").asNumber, 21)
      }

      try js.eval("Promise.reject(new Error('oopsie')); 0")
      js.runLoop()
      XCTAssertEqual(messages, ["oopsie"])
      XCTAssertEqual(promises.first??.isPromise, true)

      try js.eval("Promise.reject(new Error('caught')).catch(() => {}); 0")
      js.runLoop()
      XCTAssertEqual(messages, ["oopsie"])

      try js.eval("setTimeout(() => { throw new Error('later') }, 0); 0")
      js.runLoop()
      XCTAssertEqual(messages, ["oopsie", "later"])
      XCTAssertEqual(promises.count, 2)
      XCTAssertNil(promises.last ?? nil)

      promises.removeAll()
      js.setUncaughtHandler(nil)
      try js.eval("Promise.reject(new Error('expected on stderr')); 0")
      js.runLoop()
      XCTAssertEqual(messages, ["oopsie", "later"])
      XCTAssertEqual(try js.eval("4 + 4").asNumber, 8)
    }

    XCTAssertEqual(dropped.count, 1, "the handler is released")
  }

  func testExternals() throws {
    let dropped = Counter()

    do {
      let js = try Isolate()
      let external = js.external(Tracker(dropped, label: "wrapped"))

      XCTAssertEqual(external.external(as: Tracker.self)?.label, "wrapped")
      XCTAssertNil(external.external(as: String.self))
      XCTAssertNotNil(external.externalPayload)
      XCTAssertNil(js.object().external(as: Tracker.self))
      XCTAssertNil(js.number(1).external(as: Tracker.self))
      XCTAssertNil(js.object().externalPayload)
      XCTAssertEqual(js.external(41).external(as: Int.self), 41)
      XCTAssertEqual(js.external("text").external(as: String.self), "text")

      try js.global.set("wrapped", external)
      try js.global.set("labelOf", js.function("labelOf", arity: 1) { call in
        guard let tracker = call[0].external(as: Tracker.self) else {
          throw AntError.typeError("not a Tracker")
        }
        return call.isolate.string(tracker.label)
      })

      XCTAssertEqual(try js.eval("labelOf(wrapped)").asString, "wrapped")
      XCTAssertThrowsError(try js.eval("labelOf({})"))
      XCTAssertEqual(dropped.count, 0)

      for _ in 0..<8 {
        _ = js.external(Tracker(dropped))
      }
      try churn(js)
      XCTAssertGreaterThan(dropped.count, 0, "collected externals release their payload")
      XCTAssertLessThan(dropped.count, 9, "a reachable external keeps its payload")
      XCTAssertEqual(try js.eval("labelOf(wrapped)").asString, "wrapped")
    }

    XCTAssertEqual(dropped.count, 9)
  }

  func testIsolateArguments() throws {
    let js = try Isolate(options: Isolate.Options(arguments: ["host", "--flag", "value"]))
    XCTAssertEqual(try js.eval("process.argv.length").asNumber, 3)
    XCTAssertEqual(try js.eval("process.argv[2]").asString, "value")
  }

  func testIsolatesRunOnTheirOwnThreads() throws {
    let failures = Transfer<[String]>([])
    let lock = NSLock()
    let group = DispatchGroup()

    for worker in 0..<4 {
      group.enter()
      let thread = Thread {
        defer { group.leave() }
        do {
          let js = try Isolate()
          try js.global.set("worker", worker)
          let total = try js.eval("let t = 0; for (let i = 0; i < 100000; i++) t += i % (worker + 2); t")
          let expected = (0..<100_000).reduce(0.0) { $0 + Double($1 % (worker + 2)) }
          if total.asNumber != expected {
            lock.withLock { failures.payload?.append("worker \(worker): \(total)") }
          }
        } catch {
          lock.withLock { failures.payload?.append("worker \(worker): \(error)") }
        }
      }
      thread.start()
    }

    group.wait()
    XCTAssertEqual(failures.payload, [])
  }

  func testInterruptStopsARunningScript() throws {
    let js = try Isolate(options: Isolate.Options(interruptible: true))
    let handle = js.interruptHandle
    XCTAssertTrue(js.isInterruptible)

    let sources = [
      "while (true) {}",
      "for (;;) { try { for (;;) {} } catch {} finally { globalThis.ranFinally = true } }",
      "function step(i) { return i + 1 } let total = 0; for (;;) total = step(total);",
    ]
    for source in sources {
      let done = interruptLater(handle)
      let error = thrown { try js.eval(source) }
      done.wait()
      XCTAssertTrue(error.isInterrupt, source)
      XCTAssertTrue(error.message.contains("Script execution interrupted"), error.message)
      XCTAssertEqual(try js.eval("1 + 1").asNumber, 2)
    }

    XCTAssertFalse(thrown { try js.eval("throw new Error('plain')") }.isInterrupt)
    XCTAssertFalse(AntError.typeError("host").isInterrupt)
  }

  func testInterruptPassesThroughHostFunctions() throws {
    let js = try Isolate(options: Isolate.Options(bare: true, interruptible: true))
    let handle = js.interruptHandle
    let inner = Transfer<AntError>(AntError("not called"))

    try js.global.set("spin", js.function("spin") { call in
      do {
        try call.isolate.eval("for (;;) {}")
      } catch let error as AntError {
        inner.payload = error
      }
      return call.isolate.number(1)
    })

    var done = interruptLater(handle)
    interrupted { try js.eval("try { spin() } catch {} globalThis.afterSpin = true") }
    done.wait()
    XCTAssertEqual(inner.payload?.isInterrupt, true)
    XCTAssertTrue(try js.eval("globalThis.afterSpin").isUndefined)

    try js.eval("Promise.resolve().then(() => { for (;;) {} }); 0")
    done = interruptLater(handle)
    js.runMicrotasks()
    done.wait()
    XCTAssertEqual(try js.eval("2 + 2").asNumber, 4)
  }

  func testPendingInterrupt() throws {
    let js = try Isolate(options: Isolate.Options(interruptible: true))
    let handle = js.interruptHandle

    handle.interrupt()
    interrupted { try js.eval("for (;;) {}") }
    XCTAssertEqual(try js.eval("3 + 3").asNumber, 6)

    runOnThread { handle.interrupt() }
    js.clearInterrupt()
    XCTAssertEqual(try js.eval("let n = 0; for (let i = 0; i < 1000; i++) n += i; n").asNumber, 499500)
  }

  func testInterruptNeedsAnInterruptibleIsolate() throws {
    let js = try Isolate()
    XCTAssertFalse(js.isInterruptible)

    js.interruptHandle.interrupt()
    XCTAssertEqual(try js.eval("let n = 0; for (let i = 0; i < 10; i++) n += i; n").asNumber, 45)
    js.clearInterrupt()
  }

  func testInterruptAfterClose() throws {
    let js = try Isolate(options: Isolate.Options(interruptible: true))
    let handle = js.interruptHandle
    let group = DispatchGroup()

    for _ in 0..<4 {
      group.enter()
      let thread = Thread {
        for _ in 0..<2000 {
          handle.interrupt()
        }
        group.leave()
      }
      thread.start()
    }

    for _ in 0..<50 {
      do {
        try js.eval("let n = 0; for (let i = 0; i < 1000; i++) n += i; n")
      } catch let error as AntError {
        XCTAssertTrue(error.isInterrupt, error.message)
      }
    }
    js.close()
    group.wait()
    handle.interrupt()

    var released: InterruptHandle?
    do {
      let scoped = try Isolate(options: Isolate.Options(interruptible: true))
      released = scoped.interruptHandle
    }
    released?.interrupt()
    runOnThread { [released] in released?.interrupt() }
  }

  func testHeapLimit() throws {
    let js = try Isolate(options: Isolate.Options(heapLimit: 64 << 20))

    let error = thrown { try js.eval("(() => { const keep = []; for (;;) keep.push(new Array(1024).fill(0)) })()") }
    XCTAssertTrue(error.isInterrupt, error.message)
    XCTAssertTrue(error.isHeapLimitExceeded, error.message)
    XCTAssertEqual(try error.value?.get("code").asString, "ERR_HEAP_LIMIT_EXCEEDED")
    XCTAssertEqual(try js.eval("1 + 1").asNumber, 2)

    let caught = thrown {
      try js.eval("(() => { const keep = []; try { for (;;) keep.push([keep.length]) } catch { globalThis.caught = true } })()")
    }
    XCTAssertTrue(caught.isHeapLimitExceeded, caught.message)
    XCTAssertTrue(try js.eval("globalThis.caught").isUndefined)
    XCTAssertEqual(try js.eval("1 + 1").asNumber, 2)

    let plain = try Isolate(options: Isolate.Options(interruptible: true))
    plain.interruptHandle.interrupt()
    let stopped = thrown { try plain.eval("for (;;) {}") }
    XCTAssertTrue(stopped.isInterrupt)
    XCTAssertFalse(stopped.isHeapLimitExceeded)
    XCTAssertFalse(AntError.typeError("host").isHeapLimitExceeded)
  }

  func testEvalWithTimeout() throws {
    let js = try Isolate(options: Isolate.Options(interruptible: true))

    XCTAssertEqual(try js.eval("20 + 22", timeout: .seconds(5)).asNumber, 42)

    let started = Date()
    interrupted { try js.eval("for (;;) { try { for (;;) {} } catch {} }", timeout: .milliseconds(30)) }
    XCTAssertLessThan(Date().timeIntervalSince(started), 5)
    XCTAssertEqual(try js.eval("1 + 1").asNumber, 2)

    let plain = thrown { try js.eval("throw new TypeError('plain')", timeout: .seconds(5)) }
    XCTAssertFalse(plain.isInterrupt)
    XCTAssertEqual(plain.message, "TypeError: plain")

    try js.global.set("nap", js.function("nap") { call in
      Thread.sleep(forTimeInterval: 0.05)
      return call.isolate.undefined
    })
    interrupted { try js.eval("nap(); globalThis.afterNap = true", timeout: .milliseconds(10)) }
    XCTAssertTrue(try js.eval("globalThis.afterNap").isUndefined)
    XCTAssertEqual(try js.eval("let k = 0; for (let i = 0; i < 100; i++) k += i; k").asNumber, 4950)

    for _ in 0..<200 {
      do {
        let value = try js.eval("let n = 0; for (let i = 0; i < 2000; i++) n += i; n", timeout: .microseconds(20))
        XCTAssertEqual(value.asNumber, 1_999_000)
      } catch let error as AntError {
        XCTAssertTrue(error.isInterrupt, error.message)
      }
      XCTAssertEqual(try js.eval("let m = 0; for (let i = 0; i < 100; i++) m += i; m").asNumber, 4950)
    }
  }
}
