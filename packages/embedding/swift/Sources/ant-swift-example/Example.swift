import Ant
import Foundation

struct Unexpected: Error, CustomStringConvertible {
  let description: String
}

func expect(_ condition: @autoclosure () throws -> Bool, _ message: String) throws {
  if try !condition() {
    throw Unexpected(description: "expectation failed: \(message)")
  }
}

func header(_ number: Int, _ title: String) {
  print("\n════════════════════════════════════════════════════════════")
  print("  Example \(number): \(title)")
  print("────────────────────────────────────────────────────────────\n")
}

func basicEval() throws {
  header(1, "Basic Evaluation")
  let js = try Isolate()

  let result = try js.eval("1 + 2 * 3")
  print("  Result: \(result)")
  print("  Engine: \(Isolate.version)")

  try expect(result.asNumber == 7, "1 + 2 * 3 is 7")
  try expect(!Isolate.version.isEmpty, "the engine reports a version")
}

func hostFunctions() throws {
  header(2, "Swift Functions")
  let js = try Isolate()
  let global = js.global

  try global.set("add", js.function("add", arity: 2) { call in
    guard let a = call[0].asNumber, let b = call[1].asNumber else {
      throw AntError.typeError("add() expects two numbers")
    }
    return call.isolate.number(a + b)
  })

  try global.set("greet", js.function("greet", arity: 1) { call in
    guard let name = call[0].asString else {
      throw AntError.typeError("greet() expects a string")
    }
    return call.isolate.string("Hello, \(name)!")
  })

  var calls = 0
  try global.set("createPoint", js.function("createPoint", arity: 2) { call in
    calls += 1
    let point = call.isolate.object()
    try point.set("x", call[0])
    try point.set("y", call[1])
    return point
  })

  let sum = try js.eval("add(10, 32)")
  let greeting = try js.eval("greet('World')")
  let distance = try js.eval("let p = createPoint(3, 4); p.x * p.x + p.y * p.y")
  let rejected = try js.eval("try { add('one', 2) } catch (e) { e.constructor.name + ': ' + e.message }")

  print("  add(10, 32) = \(sum)")
  print("  greet('World') = \(greeting)")
  print("  distance² = \(distance)")
  print("  add('one', 2) -> \(rejected)")
  print("  createPoint was called \(calls) time(s)")

  try expect(sum.asNumber == 42, "add(10, 32) is 42")
  try expect(greeting.asString == "Hello, World!", "greet returns a greeting")
  try expect(distance.asNumber == 25, "distance² is 25")
  try expect(rejected.asString == "TypeError: add() expects two numbers", "a Swift error becomes a JS exception")
  try expect(calls == 1, "createPoint ran once")
}

func objectsAndArrays() throws {
  header(3, "Objects and Arrays")
  let js = try Isolate()
  let global = js.global

  let config = js.object()
  try config.set("debug", true)
  try config.set("version", 1.0)
  try config.set("name", "MyApp")
  try global.set("config", config)

  let numbers = try js.array([10, 20, 30])
  try global.set("numbers", numbers)

  let summary = try js.eval("config.name + ' v' + config.version + ' - sum: ' + numbers.reduce((a, b) => a + b, 0)")
  print("  Result: \(summary)")
  print("  config keys: \(try config.keys())")
  print("  numbers[1]: \(try numbers[1])")
  print("  inspect: \(try config.inspect())")

  try expect(summary.asString == "MyApp v1 - sum: 60", "the script sees host objects")
  try expect(try config.keys() == ["debug", "version", "name"], "keys keep insertion order")
  try expect(try numbers[1].asNumber == 20, "numbers[1] is 20")
}

func errorHandling() throws {
  header(4, "Error Handling")
  let js = try Isolate()

  for source in ["let x = {", "undefinedVariable + 1", "throw { code: 42 }", "null.property"] {
    do {
      let value = try js.eval(source)
      throw Unexpected(description: "'\(source)' unexpectedly produced \(value)")
    } catch let error as AntError {
      print("  \(source.padding(toLength: 24, withPad: " ", startingAt: 0)) -> \(error)")
    }
  }

  do {
    _ = try js.eval("throw new RangeError('too far')")
    throw Unexpected(description: "a throwing script returned normally")
  } catch let error as AntError {
    guard let thrown = error.value else {
      throw Unexpected(description: "the error lost its thrown value")
    }
    print("  thrown name: \(try thrown["name"]), message: \(try thrown["message"])")
    try expect(try thrown["name"].asString == "RangeError", "the thrown value is the RangeError")
  }
}

func callJavaScriptFromSwift() throws {
  header(5, "Calling JS from Swift")
  let js = try Isolate()

  let module = try js.evalModule(
    name: "embed/call.mjs",
    source: """
      export function multiply(a, b) { return a * b }
      export function formatName(first, last) { return last + ', ' + first }
      export class Counter { count = 0; increment() { return ++this.count } }
      """
  )

  let product = try module["multiply"].call(arguments: [6, 7])
  print("  multiply(6, 7) = \(product)")

  let name = try module.callMethod("formatName", arguments: ["John", "Doe"])
  print("  formatName('John', 'Doe') = \(name)")

  let counter = try module["Counter"].construct()
  for _ in 0..<3 {
    try counter.callMethod("increment")
  }
  print("  counter.count = \(try counter["count"])")

  try expect(product.asNumber == 42, "multiply(6, 7) is 42")
  try expect(name.asString == "Doe, John", "formatName formats")
  try expect(try counter["count"].asNumber == 3, "the counter reached 3")
}

func rootedValues() throws {
  header(6, "Values Survive Garbage Collection")
  let js = try Isolate()

  var kept: [Value] = []
  for index in 0..<1000 {
    kept.append(try js.eval("({ index: \(index), label: 'item-' + \(index) })"))
  }

  try js.eval("for (let i = 0; i < 200000; i++) ({ junk: [i, 'x' + i] })")
  js.collectGarbage()

  print("  kept \(kept.count) objects, last label: \(try kept[999]["label"])")
  for (index, value) in kept.enumerated() {
    try expect(try value["label"].asString == "item-\(index)", "object \(index) survived collection")
  }
}

func asyncAndEventLoop() throws {
  header(7, "Async & Event Loop")
  let js = try Isolate()

  let module = try js.evalModule(
    name: "embed/async.mjs",
    source: """
      export const results = [];
      setTimeout(() => results.push('timer 1 (50ms)'), 50);
      setTimeout(() => results.push('timer 2 (10ms)'), 10);
      Promise.resolve('promise 1').then(v => results.push(v));
      queueMicrotask(() => results.push('microtask'));
      results.push('sync');
      export const later = () => new Promise(resolve => setTimeout(() => resolve('awaited'), 5));
      """
  )

  let awaited = try js.wait(module.callMethod("later"))
  print("  wait(): \(awaited)")
  try expect(awaited.asString == "awaited", "wait() returns the fulfilled value")

  js.runLoop()
  print("  Execution order:")
  let results = try module["results"].toArray().map(\.description)
  for (index, item) in results.enumerated() {
    print("    \(index + 1). \(item)")
  }
  try expect(
    results == ["sync", "promise 1", "microtask", "timer 2 (10ms)", "timer 1 (50ms)"],
    "tasks ran in event loop order"
  )

  let promise = js.promise()
  try js.global.set("hostPromise", promise)
  try js.eval("hostPromise.then(v => { globalThis.delivered = v; console.log('  host promise resolved with', v) })")
  try promise.resolve("a value from Swift")
  js.runMicrotasks()
  try expect(try js.global["delivered"].asString == "a value from Swift", "the host promise was delivered")
}

struct Sandbox: ModuleLoader {
  func resolve(_ specifier: String, from referrer: String, in isolate: Isolate) throws -> Value? {
    print("  resolve: '\(specifier)' from \(referrer)")
    switch specifier {
    case "./math": return isolate.string("app:math")
    case "node:fs": return isolate.string("app:fs")
    case "host:config": return isolate.string("app:config")
    default: return nil
    }
  }

  func load(_ key: String, in isolate: Isolate) throws -> Value {
    print("  load:    \(key)")
    switch key {
    case "app:math":
      return isolate.string("export const square = x => x * x;")
    case "app:fs":
      return isolate.string("export function readFileSync() { throw new Error('no filesystem in the sandbox') }")
    case "app:config":
      let config = isolate.object()
      try config.set("tenant", "acme")
      try config.set("limit", 3)
      return config
    default:
      throw AntError("Cannot load '\(key)'")
    }
  }
}

func sandboxedModules() throws {
  header(8, "Sandboxed Modules")
  let js = try Isolate.bare()

  do {
    _ = try js.evalModule(
      name: "sandbox/untrusted.mjs",
      source: "import fs from 'node:fs'; export const leaked = fs.readFileSync('/etc/passwd', 'utf8');"
    )
    throw Unexpected(description: "a bare isolate resolved node:fs without a loader")
  } catch let error as AntError {
    print("  No loader:   \(error)\n")
  }

  js.setModuleLoader(Sandbox())

  let module = try js.evalModule(
    name: "sandbox/main.mjs",
    source: """
      import { square } from './math';
      import config from 'host:config';
      import { readFileSync } from 'node:fs';
      export const area = square(config.limit);
      export const tenant = config.tenant;
      export let fsError;
      try { readFileSync('/etc/passwd') } catch (e) { fsError = e.message }
      """
  )

  print("\n  area:        \(try module["area"])")
  print("  tenant:      \(try module["tenant"])")
  print("  node:fs:     \(try module["fsError"])")

  try expect(try module["area"].asNumber == 9, "area is 9")
  try expect(try module["tenant"].asString == "acme", "tenant comes from the host object")
  try expect(try module["fsError"].asString == "no filesystem in the sandbox", "node:fs is the host's stand-in")
}

final class Session {
  let user: String
  var requests = 0

  init(user: String) {
    self.user = user
  }
}

func externals() throws {
  header(9, "Externals")
  let js = try Isolate()

  try js.global.set("session", js.external(Session(user: "ada")))
  try js.global.set("touch", js.function("touch", arity: 1) { call in
    guard let session = call[0].external(as: Session.self) else {
      throw AntError.typeError("touch() expects a session")
    }
    session.requests += 1
    return call.isolate.string("\(session.user) #\(session.requests)")
  })

  let first = try js.eval("touch(session)")
  let second = try js.eval("touch(session)")
  let rejected = try js.eval("try { touch({}) } catch (e) { e.message }")

  print("  touch(session) = \(first)")
  print("  touch(session) = \(second)")
  print("  touch({})      -> \(rejected)")

  try expect(second.asString == "ada #2", "the external keeps its Swift object")
  try expect(rejected.asString == "touch() expects a session", "plain objects are not externals")
}

func stoppingAScript() throws {
  header(10, "Stopping a Script")
  let js = try Isolate(options: Isolate.Options(bare: true, interruptible: true))

  do {
    try js.eval("for (;;) { try { for (;;) {} } catch {} }", timeout: .milliseconds(50))
    try expect(false, "the loop must not finish")
  } catch let error as AntError {
    print("  Stopped:       \(error) (interrupt: \(error.isInterrupt))")
    try expect(error.isInterrupt, "the loop ends with an interrupt")
  }

  let handle = js.interruptHandle
  let watchdog = Thread {
    Thread.sleep(forTimeInterval: 0.05)
    handle.interrupt()
  }
  watchdog.start()

  do {
    try js.eval("while (true) {}")
    try expect(false, "the loop must not finish")
  } catch let error as AntError {
    print("  From a thread: \(error)")
    try expect(error.isInterrupt, "the loop ends with an interrupt")
  }

  let after = try js.eval("6 * 7")
  print("  Still usable:  6 * 7 = \(after)")
  try expect(after.asNumber == 42, "the isolate works after an interrupt")
}

@main
struct Example {
  static func main() {
    setvbuf(stdout, nil, _IOLBF, 0)
    do {
      try basicEval()
      try hostFunctions()
      try objectsAndArrays()
      try errorHandling()
      try callJavaScriptFromSwift()
      try rootedValues()
      try asyncAndEventLoop()
      try sandboxedModules()
      try externals()
      try stoppingAScript()
      print("\nAll examples completed.")
    } catch {
      FileHandle.standardError.write(Data("error: \(error)\n".utf8))
      exit(1)
    }
  }
}
