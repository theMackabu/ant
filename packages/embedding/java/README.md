# ant JVM embedding

A Java API (package `dev.ant.embed`, usable from Kotlin) over the stable Ant C embedding ABI
(`<ant/embed.h>`). It binds the shared library with the Foreign Function & Memory API: no JNI, no compiled
shim and no third-party dependencies. Java 22 or newer is required.

## Setup

Build the dist as described in [`../README.md`](../README.md), then point `ANT_EMBED_DIR` at it:

```sh
export ANT_EMBED_DIR=/path/to/ant/build-embed/libant
./build.sh build            # build/ant-embed.jar
./build.sh example          # Java example
./build.sh test             # test runner; optional arguments: [name filter] [rounds]
./build.sh kotlin-example   # Kotlin example (needs kotlinc on PATH, or mise to fetch it)
```

`build.sh` drives plain `javac`, `java` and `jar`; nothing is downloaded for the Java targets.

The library is located at run time, in this order:

1. the system property `ant.embed.library` (full path of the shared library);
2. the system property `ant.embed.dir`, or the environment variable `ANT_EMBED_DIR`: the `shared` entry of
   `lib/libant.json` in that directory (`lib/shared/libant.dylib` on macOS, `lib/shared/libant.so` on Linux).

Run with native access enabled for the code that holds the jar:

```sh
java --enable-native-access=ALL-UNNAMED -cp build/ant-embed.jar:your-classes your.Main
```

## Usage from Java

```java
import dev.ant.embed.Isolate;
import dev.ant.embed.JsException;
import dev.ant.embed.Value;

try (Isolate js = Isolate.create()) {
  js.global().set("add", js.function("add", 2, call -> {
    Double a = call.arg(0).asNumber();
    Double b = call.arg(1).asNumber();
    if (a == null || b == null) throw JsException.typeError("add() expects two numbers");
    return call.isolate().number(a + b);
  }));

  Value sum = js.eval("add(40, 2)");
  System.out.println(sum.asNumber());

  Value module = js.evalModule("app/math.mjs", "export const square = x => x * x;");
  System.out.println(module.callMethod("square", 7));

  try {
    js.eval("add(1)");
  } catch (JsException error) {
    System.out.println(error.getMessage() + " / " + error.value().get("name"));
  }

  Value later = js.eval("new Promise(resolve => setTimeout(() => resolve('done'), 10))");
  System.out.println(js.await(later));
}
```

## Usage from Kotlin

```kotlin
import dev.ant.embed.Isolate
import dev.ant.embed.JsException

Isolate.create().use { js ->
    val global = js.global()

    global["add"] = js.function("add", 2) { call ->
        val a = call.arg(0).asNumber() ?: throw JsException.typeError("add() expects two numbers")
        val b = call.arg(1).asNumber() ?: throw JsException.typeError("add() expects two numbers")
        call.isolate().number(a + b)
    }

    println(js.eval("add(40, 2)").asNumber())

    val config = js.`object`()
    config["limit"] = 3
    println(config["limit"])
}
```

`get` and `set` work as index operators. `object` is a Kotlin keyword, so `Isolate.object()` is written
`` js.`object`() ``.

## Stopping a script

A script that never returns can be stopped, from any thread, if its isolate was created interruptible:

```java
try (Isolate js = Isolate.create(new Isolate.Options().interruptible())) {
  try {
    js.eval("for (;;) {}", Duration.ofMillis(100));
  } catch (JsException error) {
    System.out.println(error.isInterrupt());
  }

  System.out.println(js.eval("1 + 1"));
}
```

- `Isolate.Options` combines `interruptible()`, `bare()`, `args(...)` and `heapLimit(bytes)`. Interruptible
  isolates run slightly slower code because loops and calls poll a flag, so it is opt-in. On any other isolate
  `interrupt()` does nothing and `eval(source, timeout)` throws `IllegalStateException`.
- `eval(source, timeout)` runs the script under a watchdog. All timeouts share one daemon timer thread.
- `interrupt()` is the one `Isolate` method that works from any thread, virtual threads included, and it does
  nothing once the isolate is closed. The running JavaScript unwinds at its next loop iteration or call;
  `try`/`catch` in the script cannot swallow it. The outermost call into the isolate throws a `JsException`
  whose `isInterrupt()` is true, and the isolate is usable again afterwards.
- A host function that catches the interrupt from a nested call cannot swallow it either: the script that
  called it is stopped when the host function returns.
- An interrupt requested while nothing runs stays pending and stops the next script. `clearInterrupt()`, on the
  isolate's own thread, cancels it. A hand-written watchdog is therefore: `clearInterrupt()`, start the
  watchdog, run, stop the watchdog. `eval(source, timeout)` clears the interrupt of its own watchdog when it
  fires too late.
- Only JavaScript is interrupted. A script blocked inside a host function is not stopped until that function
  returns.

## Limiting the heap

`Isolate.Options.heapLimit(bytes)` stops an isolate whose live heap (objects, arrays, strings and array buffer
contents) still exceeds that many bytes after a full collection. Zero, the default, means no limit, and it does
not need `interruptible()`.

```java
try (Isolate js = Isolate.create(new Isolate.Options().heapLimit(64L << 20))) {
  try {
    js.eval(untrusted);
  } catch (JsException error) {
    System.out.println(error.isHeapLimitExceeded());
  }
}
```

The script unwinds exactly as it does for an interrupt: `try`/`catch` in the script cannot swallow it, the
`JsException` has `isInterrupt()` and `isHeapLimitExceeded()` both true, its value's `code` is
`ERR_HEAP_LIMIT_EXCEEDED`, and the isolate is usable again afterwards.

## Rules

- **One thread per isolate.** An isolate belongs to the platform thread that created it, and the collector scans
  that thread's native stack. Every call on an `Isolate`, a `Value` or a `CallInfo` from another thread throws
  `IllegalStateException`. Virtual threads are always rejected, for creation and for use: they move between
  carrier threads and have their own stacks. Run each isolate on a dedicated platform thread; any number of
  isolates can run in parallel on different threads. Three calls are safe from any thread: `Value.close()`, which
  queues the release for the owning thread, `Value.toString()`, which returns a placeholder there, and
  `Isolate.interrupt()`.
- **Values are rooted.** Ant cannot see references held by Java objects, so every `Value` that refers to a heap
  object owns a handle. `close()` releases it immediately. A `Value` that is dropped without `close()` is
  released by a `Cleaner`: the handle is queued and freed at the start of the isolate's next call on its own
  thread. Numbers, booleans, `undefined` and `null` hold no handle. Close values in hot loops; rely on the
  cleaner elsewhere.
- **Close the isolate** on its own thread (`try`-with-resources). It cannot be closed from inside one of its own
  callbacks. Afterwards its values are inert: using one throws `IllegalStateException`, closing one does nothing.
  An isolate that is never closed is not reclaimed.
- **Errors.** A failed call throws `JsException`; `value()` is the thrown JavaScript value and `getMessage()` its
  string form.
- **Host functions.** Whatever a `HostFunction` or `ModuleLoader` throws becomes a JavaScript exception:
  `JsException.of(value)` or a caught `JsException` rethrows that exact value, `JsException.typeError(...)` and
  friends create that error kind, and any other `Throwable` becomes an `Error` with its message. Returning
  `null` returns `undefined`. Values read from a `CallInfo` stay valid after the call; the
  `CallInfo` itself does not.
- **Conversions.** Methods that take `Object` accept a `Value`, `String`, `Boolean`, any `Number`, or `null`
  (JavaScript `null`). `asNumber()`, `asString()` and `asBoolean()` return `null` when the value has another
  type; `toNumber()` and `coerceString()` coerce and can throw.
- **Sandboxing.** `Isolate.bare()` creates an isolate with no module loader and no host globals. Install a
  `ModuleLoader` to decide what every import resolves to: `resolve` returns a string key, an exports object, or
  `null` for not found; `load` returns module source or an exports object.
- **Uncaught errors.** An error nothing in JavaScript handles does not end the process: it is printed to stderr
  and the isolate carries on. `setUncaughtHandler((isolate, promise, reason) -> ...)` receives each one
  instead, on the isolate's thread while the loop or microtasks run. `promise` is the rejected promise for an
  unhandled rejection and `null` for an exception thrown from a callback such as a timer; `reason` is the
  rejection value or the thrown value. JavaScript `unhandledRejection` handlers take precedence. The handler may
  call back into the isolate; what it throws goes to the thread's `UncaughtExceptionHandler` and never into
  native code. `setUncaughtHandler(null)` removes it.

## API

| Type           | Members |
| -------------- | ------- |
| `Isolate`      | `create(args...)`, `create(Options)`, `bare()`, `version()`, `close()`, `eval(source)`, `eval(source, timeout)`, `evalModule(name, source)`, `importModule`, `registerModule`, `setModuleLoader`, `setUncaughtHandler`, `global`, `undefined`, `nullValue`, `bool`, `number`, `string`, `object`, `array`, `promise`, `error(kind, message)`, `value(Object)`, `function(name, arity, fn)`, `external(Object)`, `await`, `runLoop`, `poll`, `runMicrotasks`, `collectGarbage`, `interrupt`, `clearInterrupt`, `thread`, `isBare`, `isInterruptible`, `isClosed`, `handleCount`, `bindingCount` |
| `Isolate.Options` | `bare()`, `interruptible()`, `args(...)`, `heapLimit(bytes)` |
| `Value`        | `type`, `isUndefined` ... `isFunction`, `isArray`, `isPromise`, `isError`, `truthy`, `asBoolean`, `asNumber`, `asString`, `toNumber`, `coerceString`, `inspect`, `strictEquals`, `get`/`set`/`has`/`delete` by `String` or `Value` key, `get`/`set` by index, `keys`, `length`, `push`, `toList`, `call(thisValue, args...)`, `callMethod(name, args...)`, `construct(args...)`, `resolve`, `reject`, `promiseState`, `promiseResult`, `external()`, `external(Class)`, `close`, `isClosed`, `isolate` |
| `CallInfo`     | `isolate`, `thisValue`, `newTarget`, `isConstruct`, `length`, `arg(index)`, `args` |
| `HostFunction` | `Value call(CallInfo info) throws Exception` |
| `ModuleLoader` | `resolve(isolate, specifier, referrer)`, `load(isolate, key)` |
| `UncaughtHandler` | `void handle(isolate, promise, reason) throws Exception` |
| `JsException`  | `value`, `isThrown`, `isInterrupt`, `isHeapLimitExceeded`, `kind`, `of(Value)`, `typeError`, `rangeError`, `referenceError`, `syntaxError` |
| enums          | `JsType`, `ErrorKind`, `PromiseState` |

`handleCount()` and `bindingCount()` report the live value handles and the live host functions plus externals;
they exist for tests and leak hunting.
