# ant .NET embedding

A C# wrapper (assembly and namespace `Ant`) over the Ant C embedding ABI (`<ant/embed.h>`). It
P/Invokes the shared library from the prebuilt package (`lib/shared/libant.dylib` or `lib/shared/libant.so`); nothing
from the package is copied here, and there are no NuGet dependencies.

| Project                 | What it is                                             |
| ----------------------- | ------------------------------------------------------ |
| `src/Ant`               | the class library                                      |
| `examples/Ant.Example`  | a console tour of the API                              |
| `tests/Ant.Tests`       | a console test executable (exits non-zero on failure)  |

All three target `net11.0`.

## Setup

Build the package from the repository root (see `packages/embedding/README.md`), then point
`ANT_EMBED_DIR` at it:

```sh
export ANT_EMBED_DIR=/path/to/ant/build-embed/libant
dotnet run -c Release --project examples/Ant.Example
dotnet run -c Release --project tests/Ant.Tests
```

`dotnet run --project tests/Ant.Tests -- <text>` runs only the tests whose name contains `<text>`.

The library is located on first use, in this order:

1. the path given to `AntLibrary.Use(path)`,
2. `ANT_EMBED_DIR`, through the `shared` entry of `lib/libant.json`,
3. `libant.dylib` / `libant.so` / `ant.dll` next to the application.

When none of these works a `DllNotFoundException` says which step failed and why. `AntLibrary.Load()`
forces the lookup and returns the path; `AntLibrary.Path` reports it afterwards.

## Usage

```csharp
using Ant;

using Isolate js = new();

js.Global["add"] = js.Function("add", 2, call =>
{
    if (call[0].AsNumber() is double a && call[1].AsNumber() is double b) return call.Isolate.Number(a + b);
    throw JsException.TypeError("add() expects two numbers");
});

Console.WriteLine(js.Eval("add(40, 2)").AsNumber());

try
{
    js.Eval("add(1)");
}
catch (JsException error)
{
    Console.WriteLine($"{error.Message} / {error.Value?["name"]}");
}

Value module = js.EvalModule("app/main.mjs", "export const twice = x => x * 2;");
Console.WriteLine(module.CallMethod("twice", js.Number(21)));

List<Value> kept = [js.Eval("({ answer: 42 })")];
js.CollectGarbage();
Console.WriteLine(kept[0]["answer"]);

Value later = js.Eval("new Promise(resolve => setTimeout(() => resolve('done'), 10))");
Console.WriteLine(js.Wait(later));
```

## Threads, and `async`/`await`

An isolate belongs to the OS thread that created it. Every member of `Isolate`, `Value` and `CallInfo`
checks the calling thread and throws `InvalidOperationException` from any other one, so a mistake is an
exception and not a corrupted heap.

That rule rules out the usual `async` pattern. After an `await`, a console or ASP.NET Core method
resumes on whichever thread-pool thread is free:

```csharp
using Isolate js = new();
await Task.Delay(10);
js.Eval("1 + 1");
```

The last line throws. Keep an isolate on a thread you own: a dedicated `Thread` that takes work from a
queue, or a single-threaded `SynchronizationContext`. JavaScript promises do not need .NET tasks:
`Isolate.Wait` blocks while it drives the event loop, and `RunLoop`, `Poll` and `RunMicrotasks` let the
host drive it step by step.

Three things are allowed from any thread: `Value.Dispose()`, which hands the release to the owning thread,
`Isolate.PendingReleaseCount`, and `Isolate.Interrupt()`.

Dispose an isolate on its own thread. There is no finalizer for it, because the collector's finalizer
thread is the wrong thread; an isolate that is never disposed stays alive until the process exits.

## Stopping a script

A script that never returns can be stopped, from any thread, if its isolate was created with
`IsolateOptions.Interruptible`:

```csharp
using Isolate js = new(new IsolateOptions { Interruptible = true });

try
{
    js.Eval("for (;;) {}", TimeSpan.FromMilliseconds(100));
}
catch (JsException error)
{
    Console.WriteLine(error.IsInterrupt);
}

Console.WriteLine(js.Eval("1 + 1"));
```

- `Interruptible` combines with `Bare`, `Arguments` and `HeapLimit`. Interruptible isolates run slightly slower code
  because loops and calls poll a flag, so it is opt-in. On any other isolate `Interrupt()` does nothing,
  and the two `Eval` overloads below throw `InvalidOperationException`.
- `Eval(source, timeout)` stops the script when the time is up, and `Eval(source, cancellationToken)`
  when the token is cancelled. Both throw a `JsException` whose `IsInterrupt` is true, not an
  `OperationCanceledException`. Neither starts a thread: the first uses a `System.Threading.Timer`, the
  second a registration on the token.
- `Interrupt()` is the one member that acts on a running isolate from another thread, and it does nothing
  once the isolate is disposed. The running JavaScript unwinds at its next loop iteration or call;
  `try`/`catch` in the script cannot swallow it. The outermost call into the isolate throws the
  `JsException`, and the isolate is usable again afterwards.
- A host function that catches the interrupt from a nested call cannot swallow it either: the script that
  called it is stopped when the host function returns.
- An interrupt requested while nothing runs stays pending and stops the next script. `ClearInterrupt()`,
  on the isolate's own thread, cancels it. A hand-written watchdog is therefore: `ClearInterrupt()`, start
  the watchdog, run, stop the watchdog. The two `Eval` overloads clear the interrupt of their own watchdog
  when it fires too late.
- Only JavaScript is interrupted. A script blocked inside a host function is not stopped until that
  function returns.

## Limiting the heap

`IsolateOptions.HeapLimit` stops an isolate whose live heap (objects, arrays, strings and array buffer
contents) still exceeds that many bytes after a full collection. Zero, the default, means no limit, and it
does not need `Interruptible`.

```csharp
using Isolate js = new(new IsolateOptions { HeapLimit = 64L << 20 });

try
{
    js.Eval(untrusted);
}
catch (JsException error) when (error.IsHeapLimitExceeded)
{
    Console.WriteLine("out of memory");
}
```

The script unwinds exactly as it does for an interrupt: `try`/`catch` in the script cannot swallow it, the
`JsException` has `IsInterrupt` and `IsHeapLimitExceeded` both true, its `Value` has the `code`
`ERR_HEAP_LIMIT_EXCEEDED`, and the isolate is usable again afterwards.

## Values and garbage collection

Ant cannot see into the managed heap, so every `Value` that refers to a heap object owns a root in its
isolate for as long as it lives. Numbers, booleans, `undefined` and `null` need no root.

- `Value.Dispose()` releases the root at once. Use it (or `using`) in loops that create many values.
- A `Value` that is simply dropped is released later: its finalizer queues the root, and the isolate
  drains the queue at the start of its next call and on `Dispose`. Until the .NET collector runs, the
  JavaScript object stays reachable.
- After its isolate is disposed a `Value` is inert: `Dispose()` does nothing, every other member throws
  `ObjectDisposedException`, and `ToString()` returns a placeholder.
- A `Value` cannot be used with another isolate; that throws `ArgumentException`.

## Errors

A failed call throws `JsException`. `Value` is the thrown JavaScript value, whatever it was, and
`Message` is its string form (`"RangeError: too far"`, or `"42"` for `throw 42`). `IsInterrupt` is true
when the script was stopped by `Isolate.Interrupt()`, a timeout, a cancellation token or the heap limit;
`IsHeapLimitExceeded` is true for the last of those.

Inside a host function or a module loader:

- `throw new JsException(value)` throws exactly that JavaScript value; rethrowing a caught
  `JsException` keeps the identity of what JavaScript threw.
- `throw JsException.TypeError("...")`, or `new JsException(ErrorKind.Range, "...")`, throws a new error
  of that kind.
- any other exception becomes a JavaScript `Error` with the exception's message.

No managed exception crosses into native code.

## Uncaught errors

An error nothing in JavaScript handles does not end the process. With no handler it is printed to stderr
and the isolate carries on. `SetUncaughtHandler` installs an `Action<Value?, Value>` that receives each
one instead, and `SetUncaughtHandler(null)` removes it:

```csharp
js.SetUncaughtHandler((promise, reason) => Console.Error.WriteLine($"uncaught: {reason}"));
```

- For an unhandled promise rejection the first argument is the rejected promise and the second its
  rejection value. For an exception thrown from a callback such as a timer, the first is `null` and the
  second is what was thrown.
- The handler runs on the isolate's thread, inside `RunLoop`, `RunMicrotasks`, `Poll` or `Wait`, and may
  call back into the isolate.
- `process.on('unhandledRejection')` and `onunhandledrejection` handlers in JavaScript take precedence.
- An exception thrown by the handler is written to stderr and does not cross into native code.

## API

| Area        | Members |
| ----------- | ------- |
| Isolate     | `new Isolate()`, `new Isolate(IsolateOptions)`, `Isolate.CreateBare()`, `Isolate.Version`, `Dispose`, `IsDisposed`, `IsInterruptible` |
| Running     | `Eval(source)`, `Eval(source, timeout)`, `Eval(source, cancellationToken)`, `Interrupt`, `ClearInterrupt`, `EvalModule(name, source)`, `Import`, `Global`, `RegisterModule`, `SetModuleLoader`, `SetUncaughtHandler` |
| Creating    | `Undefined`, `Null`, `Boolean`, `Number`, `String`, `Object`, `Array`, `Promise`, `Error(kind, message)`, `Function(name, arity, callback)`, `External(object)` |
| Event loop  | `Wait`, `RunLoop`, `Poll`, `RunMicrotasks`, `CollectGarbage`, `PendingReleaseCount` |
| Inspecting  | `Type`, `IsUndefined` ... `IsFunction`, `IsArray`, `IsPromise`, `IsError`, `Truthy`, `StrictEquals` |
| Converting  | `AsBoolean`, `AsNumber`, `AsString` (null when the value is not of that type), `ToNumber`, `ToJsString`, `Inspect`, `ToString` |
| Properties  | `Get`/`Set`/`Has`/`Delete` by `string` or `Value` key, `Get`/`Set` by index, the three indexers, `Keys` |
| Arrays      | `Length`, `Push`, `ToArray` |
| Calling     | `Call(args)`, `CallWithThis(thisValue, args)`, `CallMethod(name, args)`, `Construct(args)` |
| Promises    | `Resolve`, `Reject`, `PromiseState`, `PromiseResult` |
| Externals   | `ExternalData`, `External<T>()` |
| Host calls  | `CallInfo.Isolate`, `This`, `NewTarget`, `IsConstruct`, `Count`, `[index]`, `Args` |

A host function is a `Func<CallInfo, Value?>`; returning `null` returns `undefined`. `CallInfo` is only
valid while the function runs. The delegate, and anything it captures, is released when the function
object is collected or the isolate is disposed. The same holds for the object given to `External`.

`Isolate.CreateBare()` makes a sealed isolate with no module loader and no host globals. Install an
`IModuleLoader` to decide what every import means: `Resolve` returns a string key, an exports object, or
`null` for "not found"; `Load` returns module source as a string, or an exports object.
