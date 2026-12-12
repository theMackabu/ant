# Ant for Swift

A SwiftPM package for embedding the Ant JavaScript runtime in a Swift program.

- `CAnt`: a module map over the embedding ABI in `<ant/embed.h>`.
- `Ant`: the Swift API on top of it (`Isolate`, `Value`, `AntError`, `Call`,
  `ModuleLoader`).
- `ant-swift-example`: a tour of the API, in `Sources/ant-swift-example`.

## Building

The package links a prebuilt static `libant`. Build it once from the Ant
repository:

```bash
meson setup build-embed -Db_lto=false
meson compile -C build-embed embed
```

Then point SwiftPM at the result:

```bash
export ANT_EMBED_DIR=/path/to/ant/build-embed/libant
swift build
swift test
swift run ant-swift-example
```

`Package.swift` reads `ANT_EMBED_DIR` and `lib/libant.json` inside it. The
header search path, the archive, the C++ runtime, the system libraries and the
macOS deployment target all come from that manifest, so nothing is hard-coded
per platform. The build stops with a message if `ANT_EMBED_DIR` is unset. The
deployment target is never lower than macOS 15, which the package needs for the
`Synchronization` module.

Use the system Swift toolchain (Swift 6.4 or newer).

## Adding the package to a project

Depend on it by path, with `ANT_EMBED_DIR` exported whenever SwiftPM runs:

```swift
// swift-tools-version: 6.0
import PackageDescription

let package = Package(
  name: "app",
  platforms: [.macOS(.v15)],
  dependencies: [
    .package(name: "Ant", path: "/path/to/ant/packages/embedding/swift")
  ],
  targets: [
    .executableTarget(name: "app", dependencies: [.product(name: "Ant", package: "Ant")])
  ]
)
```

The `Ant` target carries the linker settings, so the consuming target needs no
flags of its own. The package uses unsafe build flags to reach the headers and
the archive outside its own directory, which SwiftPM allows for path
dependencies and not for versioned ones.

## Usage

```swift
import Ant

let js = try Isolate()

try js.global.set("add", js.function("add", arity: 2) { call in
  guard let a = call[0].asNumber, let b = call[1].asNumber else {
    throw AntError.typeError("add() expects two numbers")
  }
  return call.isolate.number(a + b)
})

let total = try js.eval("add(10, 32)")
precondition(total.asNumber == 42)

let module = try js.evalModule(name: "app.mjs", source: "export const greet = name => `hello ${name}`;")
print(try module.callMethod("greet", arguments: ["ant"]))

do {
  try js.eval("throw new RangeError('too far')")
} catch let error as AntError {
  print(error.message, try error.value?["name"] as Any)
}
```

## Rules of the API

- **One thread per isolate.** An isolate belongs to the OS thread that created
  it, and that thread's stack is what the collector scans. Every call on an
  `Isolate`, a `Value` or a `Call` must happen on that thread; a call from any
  other thread traps. None of these types is `Sendable`. Swift concurrency
  moves tasks between threads, so do not use an isolate from `async` code
  unless an executor pins it to one thread (the main actor works for an
  isolate created on the main thread). Different isolates can run on different
  threads at the same time.
- **Values are rooted.** A `Value` holds a handle in its isolate until it is
  deinitialized, so it is safe in arrays, properties and closures across any
  number of collections. If the last reference is dropped on another thread,
  the handle is queued and released the next time the isolate is used.
- **Closing.** An `Isolate` is destroyed when it is deinitialized, or earlier
  by `close()`. Both must happen on the isolate's thread. A `Value` may outlive
  its isolate, but using it afterwards traps. Values of one isolate cannot be
  passed to another; that traps too.
- **Errors carry the thrown value.** Every fallible call throws `AntError`.
  Its `message` is the JavaScript `ToString` of what was thrown and `value` is
  the thrown value itself.
- **Host functions.** A host function is a `(Call) throws -> Value` closure.
  Throwing an `AntError` that carries a value rethrows that same value into
  JavaScript; an `AntError` built from a message becomes an error of its
  `kind`; any other Swift error becomes a JavaScript `Error` whose message is
  the error's description. The closure is released when the collector frees
  the function, or when the isolate is destroyed. Use `call.isolate` inside
  the closure instead of capturing the `Isolate`: a host function that captures
  its own isolate keeps it alive until `close()` is called. A `Call` is only
  valid until the closure returns.
- **Externals.** `isolate.external(payload)` wraps any Swift value in a
  JavaScript object; `value.external(as: T.self)` gives it back, or `nil` for
  anything else. The payload is released like a host function's closure.
- **Interrupts.** `InterruptHandle` is the one type that is `Sendable`, and
  `interrupt()` on it is the one call that may come from any thread. See
  [Stopping a script](#stopping-a-script).
- **Sandboxing.** `Isolate.bare()` creates an isolate with no built-in modules
  and no loader. Install a `ModuleLoader` to decide what every import resolves
  to: `resolve` returns a string key, an exports object, or `nil` for "not
  found", and `load` returns module source or an exports object for a key.
- **Uncaught errors.** An error nothing in JavaScript handles does not end the
  process: it is printed to stderr and the isolate carries on.
  `setUncaughtHandler { promise, reason in ... }` receives each one instead,
  on the isolate's thread while the loop or microtasks run. `promise` is the
  rejected promise for an unhandled rejection and `nil` for an exception
  thrown from a callback such as a timer; `reason` is the rejection value or
  the thrown value. JavaScript `unhandledRejection` handlers take precedence.
  The closure may call back into the isolate, and `setUncaughtHandler(nil)`
  removes it.

## Stopping a script

An isolate created with `Options(interruptible: true)` can have its running
JavaScript stopped from another thread. The option makes compiled code poll a
flag, which costs a little speed, so it is off by default; on an isolate
created without it an interrupt does nothing. It combines with `bare`.

```swift
let js = try Isolate(options: Isolate.Options(interruptible: true))
let handle = js.interruptHandle

Thread.detachNewThread {
  Thread.sleep(forTimeInterval: 1)
  handle.interrupt()
}

do {
  try js.eval("while (true) {}")
} catch let error as AntError where error.isInterrupt {
  print("stopped")
}
```

- `isolate.interruptHandle` is a `Sendable` handle that can be passed to any
  thread or task. It does not keep the isolate alive, and `interrupt()` on it
  does nothing once the isolate is closed or deinitialized.
- The script unwinds at its next loop back-edge or call. `try`/`catch` in
  JavaScript cannot swallow the interrupt. The outermost call into the isolate
  throws an `AntError` whose `isInterrupt` is true, and the isolate is usable
  again afterwards.
- A host function that catches the interrupt from a nested call cannot swallow
  it either: the engine raises it again when the host function returns.
- An interrupt only stops JavaScript. A script blocked inside a host function
  is stopped when that function returns.
- An interrupt requested while nothing runs stays pending and stops the next
  script. `isolate.clearInterrupt()`, on the isolate's thread, cancels a
  pending one. A watchdog of your own should follow the pattern: clear, start
  the watchdog, run, stop the watchdog.
- `runMicrotasks()` and `runLoop()` do not throw; an interrupted job is
  stopped and they return.

## Limiting the heap

`Options(heapLimit:)` stops an isolate whose live heap (objects, arrays,
strings and array buffer contents) still exceeds that many bytes after a full
collection. Zero, the default, means no limit. It does not need
`interruptible`.

```swift
let js = try Isolate(options: Isolate.Options(heapLimit: 64 << 20))

do {
  try js.eval(untrusted)
} catch let error as AntError where error.isHeapLimitExceeded {
  print("out of memory")
}
```

The script unwinds exactly as it does for an interrupt, so `try`/`catch` cannot
swallow it and the isolate is usable again afterwards. The error's
`isInterrupt` is true as well, and the thrown value's `code` is
`ERR_HEAP_LIMIT_EXCEEDED`.

`eval(_:timeout:)` does all of that for one script:

```swift
try js.eval(untrusted, timeout: .seconds(2))
```

It interrupts the script when the timeout passes and throws the interrupt
error. A timeout that fires after the script has finished is discarded, so it
never stops a later call. It traps on an isolate that is not interruptible.
