# Ant for Go

Package `ant` embeds the Ant JavaScript runtime in a Go program. It is a cgo
binding over the embedding ABI in `<ant/embed.h>` and links the prebuilt
`libant` archive.

```
import ant "github.com/theMackabu/ant/packages/embedding/go"
```

## Building

Build the archive once from the Ant repository and point `ANT_EMBED_DIR` at it:

```bash
meson setup build-embed -Db_lto=false
meson compile -C build-embed embed
export ANT_EMBED_DIR=$PWD/build-embed/libant
```

The package finds `libant` through pkg-config (`#cgo pkg-config: libant`), so a
plain build only needs the search path:

```bash
export PKG_CONFIG_PATH=$ANT_EMBED_DIR/lib/pkgconfig
go build ./...
```

`embed.sh` wraps any command with the environment the archive needs, and is
what the example and the tests are run with:

```bash
./embed.sh go run ./example
./embed.sh go test -count=1 ./...
```

It does three things that a bare `PKG_CONFIG_PATH` does not:

- **Sets the deployment target.** On macOS it exports
  `MACOSX_DEPLOYMENT_TARGET` from `lib/libant.json`, so the linker does not warn
  that the archive was built for a newer macOS than the program.
- **Picks the system C compiler on macOS.** Go needs the Xcode toolchain to
  link; a `CC` that points at another clang (a Nix wrapper, for instance) fails
  with `library not found for -lresolv`. Set `ANT_GO_CC` to choose a compiler
  yourself.
- **Keeps the Go build cache honest.** Go does not hash pkg-config output or
  the archive it links, so a rebuilt `libant.a` can be paired with stale cached
  objects. The script adds a search path named after a checksum of the archive
  to `CGO_LDFLAGS`, which is part of the cache key. Without the script, run
  `go clean -cache` after rebuilding `libant`.

## Usage

```go
package main

import (
	"fmt"
	"log"

	ant "github.com/theMackabu/ant/packages/embedding/go"
)

func main() {
	err := ant.Run(func(js *ant.Isolate) error {
		add := js.Function("add", 2, func(call *ant.Call) (ant.Value, error) {
			a, okA := call.Arg(0).AsNumber()
			b, okB := call.Arg(1).AsNumber()
			if !okA || !okB {
				return ant.Value{}, ant.Errorf(ant.TypeError, "add() expects two numbers")
			}
			return call.Isolate().Number(a + b), nil
		})
		if err := js.Global().Set("add", add); err != nil {
			return err
		}

		total, err := js.Eval("add(10, 32)")
		if err != nil {
			return err
		}
		fmt.Println(total)

		module, err := js.EvalModule("app.mjs", "export const greet = name => `hello ${name}`;")
		if err != nil {
			return err
		}
		greeting, err := module.CallMethod("greet", "ant")
		if err != nil {
			return err
		}
		fmt.Println(greeting)
		return nil
	})
	if err != nil {
		log.Fatal(err)
	}
}
```

`example/main.go` covers host functions, objects, errors, modules, the event
loop, and a sandboxed isolate with a host module loader.

Anywhere the API takes `any` for a JavaScript value (`Set`, `Push`, `Call`
arguments, `Resolve`, `ValueOf`) it accepts an `ant.Value`, `nil` (null), a
bool, a string, any integer or float type, an `ant.Func`, `[]any`, `[]ant.Value`
and `map[string]any`. Anything else panics, as `syscall/js.ValueOf` does.

## Rules of the API

### One thread per isolate

An isolate belongs to the OS thread that created it. `ant.NewIsolate` calls
`runtime.LockOSThread`, so the calling goroutine stays on that thread, and
`Close` destroys the isolate and unlocks it. `ant.Run` does both around a
function and is the easiest way to get it right:

```go
go func() {
	err := ant.Run(func(js *ant.Isolate) error {
		_, err := js.Eval("1 + 1")
		return err
	})
	...
}()
```

Every method on `Isolate`, `Value` and `Call` checks that it runs on the owning
thread and panics with `ant: isolate used from a thread other than the one that
created it` if it does not. The one exception is `Interrupt`, described in
[Stopping a script](#stopping-a-script). To use an isolate from other goroutines, send work
to the goroutine that owns it over a channel. Different isolates run on
different goroutines at the same time without any locking.

`Close` must be called on the owning goroutine. An isolate that is never closed
is leaked together with its thread; the Go garbage collector cannot destroy it
from another thread.

On macOS, threads started by the Go runtime have a 512 KiB stack and Ant sizes
its recursion limit from the thread it is created on. Deeply recursive
JavaScript reaches `RangeError: Maximum call stack size exceeded` sooner on a
goroutine's thread than on the main thread; it does not crash.

### Values are rooted

Ant's collector scans the native stack, but it cannot see memory owned by Go.
Every `ant.Value` that refers to a heap value therefore holds a root in the
isolate, and is safe to keep in a slice, a struct, a closure or a channel for
as long as the isolate is open, across any number of collections.

The root is dropped when the last copy of the `Value` becomes unreachable. Go
runs that cleanup on another thread, so it only queues the root; the isolate
releases queued roots at the start of its next call on its own thread, and on
`Close`. A JavaScript object can therefore outlive its last Go reference by one
Go collection cycle. When that matters, for a large buffer or a tight loop,
call `value.Release()`. Copies of a `Value` share one root: releasing one
releases all of them, and using a released value panics.

Numbers, booleans, `undefined` and `null` need no root and cost nothing to
keep. The zero `Value` is not a JavaScript value: it reads as `undefined` when
passed as an argument or returned from a host function, and panics when used
as a receiver.

### Errors carry the thrown value

A failed call returns an `*ant.Error`. `Message` is the JavaScript `ToString`
of what was thrown and `Value` is the thrown value itself:

```go
_, err := js.Eval("throw new RangeError('too far')")
var thrown *ant.Error
if errors.As(err, &thrown) {
	name, _ := thrown.Value.Get("name")
}
```

### Host functions

A host function is a `func(call *ant.Call) (ant.Value, error)`. The `Call` and
its arguments are valid until the function returns; `Value`s taken from it stay
valid afterwards.

- Returning an `*ant.Error` that came from JavaScript rethrows the same value,
  so an exception passing through Go keeps its identity.
- Returning `ant.Errorf(kind, ...)` throws a new error of that kind, and
  `ant.Throw(value)` throws any value.
- Any other `error` is thrown as a JavaScript `Error` with its message.
- A panic is recovered and thrown as an `Error`. It never unwinds through the
  engine.

`runtime.Goexit` cannot be recovered, so do not call it, or `t.Fatal` and
`t.FailNow`, inside a host function or module loader. Return an error instead.

The closure is released when its function object is collected or the isolate
is closed, whichever comes first. The same holds for the Go value inside an
external made with `js.External(value)`; read it back with `value.External()`
or `ant.ExternalOf[T](value)`.

### Bare isolates are sealed

`ant.NewIsolate(ant.Bare())`, `ant.NewBareIsolate()` or
`ant.Run(fn, ant.Bare())` create an isolate with no file, URL or `node_modules`
loading and no `process`. `SetModuleLoader` installs an `ant.ModuleLoader` that
decides what every import resolves to:

- `Resolve` returns a string key, an exports object, or the zero `Value` (or
  `undefined`) when the specifier does not exist.
- `Load` returns module source as a string, or an exports object, for a key.

Each static or dynamic import calls `Resolve` once, and `Load` once per key.

### Uncaught errors

An error nothing in JavaScript handles does not end the process. With no
handler it is printed to stderr and the isolate carries on.
`SetUncaughtHandler` installs an `ant.UncaughtHandler` that receives each one
instead, and `SetUncaughtHandler(nil)` removes it:

```go
js.SetUncaughtHandler(func(js *ant.Isolate, promise, reason ant.Value) {
	log.Printf("uncaught: %v", reason)
})
```

- For an unhandled promise rejection `promise` is the rejected promise and
  `reason` its rejection value. For an exception thrown from a callback such
  as a timer, `promise` is the zero `Value` and `reason` is what was thrown.
- The handler runs on the isolate's goroutine, inside `RunLoop`,
  `RunMicrotasks`, `Poll` or `Wait`, and may call back into the isolate.
- `process.on('unhandledRejection')` and `onunhandledrejection` handlers in
  JavaScript take precedence over it.
- A panic in the handler is recovered and printed to stderr.

### Stopping a script

An isolate created with `ant.Interruptible()` can have its running JavaScript
stopped from another goroutine. The option makes compiled code poll a flag,
which costs a little speed, so it is off by default; on an isolate created
without it `Interrupt` does nothing. It combines with `ant.Bare()`.

```go
js, err := ant.NewIsolate(ant.Interruptible())
...
timer := time.AfterFunc(time.Second, js.Interrupt)
_, err = js.Eval("while (true) {}")
timer.Stop()

if errors.Is(err, ant.ErrInterrupted) {
	fmt.Println("stopped")
}
```

- `Interrupt` is the only method that may be called from any goroutine. It
  does nothing once the isolate is closed.
- The script unwinds at its next loop back-edge or call. `try`/`catch` in
  JavaScript cannot swallow the interrupt. The outermost call into the isolate
  returns an `*ant.Error` whose `Interrupted()` is true and which matches
  `errors.Is(err, ant.ErrInterrupted)`, and the isolate is usable again
  afterwards.
- A host function that receives the interrupt from a nested call cannot
  swallow it either: the engine raises it again when the host function
  returns.
- An interrupt only stops JavaScript. A script blocked inside a host function
  is stopped when that function returns.
- An interrupt requested while nothing runs stays pending and stops the next
  script. `ClearInterrupt`, on the owning goroutine, cancels a pending one. A
  watchdog of your own should follow the pattern: clear, start the watchdog,
  run, stop the watchdog.
- `RunMicrotasks` and `RunLoop` return no error; an interrupted job is stopped
  and they return.

### Limiting the heap

`ant.HeapLimit(bytes)` stops an isolate whose live heap (objects, arrays,
strings and array buffer contents) still exceeds that many bytes after a full
collection. Zero, the default, means no limit. It does not need
`ant.Interruptible()`.

```go
js, err := ant.NewIsolate(ant.HeapLimit(64 << 20))
...
_, err = js.Eval(untrusted)
if errors.Is(err, ant.ErrHeapLimitExceeded) {
	fmt.Println("out of memory")
}
```

The script unwinds exactly as it does for an interrupt, so `try`/`catch` cannot
swallow it and the isolate is usable again afterwards. The error matches
`ant.ErrInterrupted` as well as `ant.ErrHeapLimitExceeded`, its
`HeapLimitExceeded()` is true, and the thrown value's `code` is
`ERR_HEAP_LIMIT_EXCEEDED`.

`EvalContext` does all of that for one script and a `context.Context`:

```go
ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
defer cancel()

_, err := js.EvalContext(ctx, untrusted)
if errors.Is(err, context.DeadlineExceeded) {
	...
}
```

When the context ends first, the error wraps both `ctx.Err()` and the
interrupt. A context that is already done returns `ctx.Err()` without running
anything, and one that ends just after the script finished is ignored, so it
never stops a later call. `EvalContext` returns an error on an isolate that is
not interruptible.
