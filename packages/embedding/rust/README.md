# Ant for Rust

Two crates for embedding the Ant JavaScript runtime in a Rust program:

- `rusty_ant_sys`: raw `extern "C"` declarations for the embedding ABI in
  `<ant/embed.h>`, plus the build script that builds and links `libant`.
- `rusty_ant`: a safe API on top of it.

```bash
cargo add rusty_ant
cargo build
```

## Building

On these targets `cargo build` links a prebuilt `libant` and needs nothing but
a C++ runtime to link against:

| Target                      | Crate                                 |
| --------------------------- | ------------------------------------- |
| `aarch64-apple-darwin`      | `rusty_ant_aarch64_apple_darwin`      |
| `x86_64-apple-darwin`       | `rusty_ant_x86_64_apple_darwin`       |
| `aarch64-unknown-linux-gnu` | `rusty_ant_aarch64_unknown_linux_gnu` |
| `x86_64-unknown-linux-gnu`  | `rusty_ant_x86_64_unknown_linux_gnu`  |

Each of those crates carries the release build of Ant for one target, linked
with LTO into a single object that exports only the embedding ABI.
`rusty_ant_sys` depends on the one that matches the target, so Cargo downloads
a single library and the build script never touches the network.

### Building from source

On any other target, and whenever the `canary` feature is on, the build script
compiles Ant itself. A published version carries the commit of its Ant
release, for example `17.2.0+e0ad9358` for the tag `v17.2.e0ad9358.0`; the
script fetches that tag and builds it with Meson into Cargo's output
directory. `canary` fetches the `master` branch instead:

```toml
[dependencies]
rusty_ant = { version = "17", features = ["canary"] }
```

The first build takes several minutes and later builds reuse the result; the
branch is fetched once per output directory, so `cargo clean` fetches it again.

A source build needs what an Ant build needs: Git, Meson and Ninja, CMake,
pkg-config, Node.js 22 or newer, and LLVM Clang 22 or newer. `CC` and `CXX`
choose the compiler and default to `clang` and `clang++`. On macOS, point them
at Homebrew's LLVM, because Apple Clang cannot build Ant:

```bash
export CC=$(brew --prefix llvm)/bin/clang
export CXX=$(brew --prefix llvm)/bin/clang++
```

### Choosing the library

The build script takes `libant` from the first of these that applies:

1. `ANT_EMBED_DIR`: an already built `libant` directory. Nothing is built.
2. `ANT_SOURCE_DIR`: an Ant checkout, built from source.
3. The prebuilt crate for the target, unless `canary` is on.
4. A `libant.pc` that `pkg-config` finds.
5. A source build of the release tag, or of `master` with `canary`.
   `ANT_SOURCE_REPO` replaces the Git URL it fetches from.

The link settings (system libraries, C++ runtime) come from
`lib/libant.json` in the `libant` directory, so nothing is hard-coded per
platform.

### Inside the Ant repository

The crates have the placeholder version `0.0.0` and the prebuilt crates under
`prebuilt/` are empty. Build `libant` with Meson and point Cargo at it:

```bash
meson setup build-embed -Db_lto=false
meson compile -C build-embed embed
export ANT_EMBED_DIR=$PWD/build-embed/libant
cargo test --manifest-path packages/embedding/rust/Cargo.toml
```

`meson compile -C build embed_prebuilt` produces `build/libant-prebuilt`, the
directory a prebuilt crate ships: from an LTO tree it links every archive into
one native object. The "Publish Crate" workflow takes those directories from a
release, stamps the version and publishes all six crates.

## Usage

```rust
use rusty_ant::{Error, Isolate, Result};

fn main() -> Result<()> {
    let js = Isolate::new()?;

    js.global().set(
        "add",
        js.function("add", 2, |call| {
            match (call.arg(0).as_number(), call.arg(1).as_number()) {
                (Some(a), Some(b)) => Ok(call.isolate().number(a + b)),
                _ => Err(Error::type_error("add() expects two numbers")),
            }
        }),
    )?;

    let total = js.eval("add(10, 32)")?;
    assert_eq!(total.as_number(), Some(42.0));

    let module = js.eval_module("app.mjs", "export const greet = name => `hello ${name}`;")?;
    println!("{}", module.call_method("greet", &[&js.string("ant")])?);
    Ok(())
}
```

`examples/embed.rs` covers host functions, objects, errors, modules, the event
loop, a sandboxed isolate with a host module loader, and stopping a script.

## Web isolates

`Isolate::web()` (or `Options { web: true, .. }`) creates a sealed isolate like
`Isolate::bare()` and adds the web APIs that need no host access: `crypto`,
`structuredClone`, `atob`, `btoa`, `TextEncoder`, `TextDecoder`, `URL`,
`URLSearchParams`, `DOMException`, `EventTarget`, `Event`, `AbortController`,
`AbortSignal`, the queuing strategies, `ReadableStream`, `WritableStream`,
`TransformStream`, `TextEncoderStream`, `TextDecoderStream`,
`CompressionStream` and `DecompressionStream`. There is still no file system,
network, timer, `process` or module loader.

Every realm of a web isolate gets its own copy of these globals, so contexts
made with `node:vm` do not share prototypes. The host can import built-in
modules in a bare or web isolate; scripts cannot.

```rust
use rusty_ant::Isolate;

let js = Isolate::web()?;
let run = js.import("node:vm")?.get("runInNewContext")?;
let kind = run.call(None, &[&js.string("typeof ReadableStream")])?;
assert_eq!(kind.as_string().as_deref(), Some("function"));
```

## Stopping a script

An isolate created with `Options { interruptible: true, .. }` (or
`Isolate::interruptible()`) can be stopped from another thread. The option makes
compiled code poll a flag, which costs a little speed, so it is off by default;
it combines with `bare`.

```rust
use std::{thread, time::Duration};
use rusty_ant::Isolate;

let js = Isolate::interruptible()?;
let handle = js.interrupt_handle();

js.clear_interrupt();
let watchdog = thread::spawn(move || {
    thread::sleep(Duration::from_millis(100));
    handle.interrupt();
});

let error = js.eval("for (;;) {}").unwrap_err();
assert!(error.is_interrupt());
watchdog.join().unwrap();

assert_eq!(js.eval("1 + 1")?.as_number(), Some(2.0));
```

- `InterruptHandle` is `Send + Sync + Clone` and is the only part of the API
  that may be used from another thread. `interrupt()` returns `false` and does
  nothing once the isolate has been dropped, so a late watchdog is harmless.
- Running JavaScript unwinds at its next loop back-edge or call. `try`/`catch`
  cannot swallow the interrupt, and a host function that swallows it from a
  nested call has it raised again when the function returns. The outermost call
  returns an `Error` whose `is_interrupt()` is true (`Value::is_interrupt` does
  the same for a value); after that the isolate is usable again.
- An interrupt requested while nothing is running stays pending and stops the
  next script. `js.clear_interrupt()` drops a pending one: clear, start the
  watchdog, run, stop the watchdog.
- Only JavaScript is interrupted. A script blocked inside a host function keeps
  waiting until that function returns.
- On an isolate created without the option, `interrupt()` has no effect.

## Heap limit

`Options { heap_limit: bytes, .. }` caps the isolate's live heap: objects,
arrays, strings and array buffer contents. `0`, the default, means no limit, and
the option does not need `interruptible`.

```rust
use rusty_ant::{Isolate, Options};

let js = Isolate::with_options(Options { heap_limit: 64 << 20, ..Options::default() })?;

let error = js.eval("const keep = []; for (;;) keep.push(new Array(1024).fill(0))").unwrap_err();
assert!(error.is_heap_limit());

assert_eq!(js.eval("1 + 1")?.as_number(), Some(2.0));
```

- A script that is still over the limit after a full collection unwinds like an
  interrupt: `try`/`catch` cannot swallow it and the outermost call returns an
  `Error` whose `is_interrupt()` and `is_heap_limit()` are both true
  (`Value::is_heap_limit` does the same for a value). The thrown error's `code`
  is `ERR_HEAP_LIMIT_EXCEEDED`; after that the isolate is usable again.

## Exception diagnostics

Errors from evaluation, calls and `wait` include owned `StackFrame` values in
`error.frames()`, newest first. Each frame has a function name, file name,
one-based line and UTF-16 column, and a constructor flag. Zero coordinates
mean unavailable. Subtract one from nonzero coordinates for source-map lookup;
Ant does not apply source maps itself.

Rust enables the C ABI's exception-record mode. Host rethrows preserve the
original thrown value and its saved record. `error.value(&js)` still returns
the ordinary JavaScript value. Frame strings remain usable after GC or isolate
destruction, and do not depend on JavaScript's writable `.stack` property.

Diagnostic extraction never calls `toString`, accessors or proxy traps.
Messages use text for strings, numbers, booleans, null and undefined, or
string-valued data properties for objects. Other values report
`uncaught exception`. Custom coercions are no longer used for `Display`.
Snapshots stop at 128 frames and 64 KiB of text; check
`error.diagnostics_truncated()`. If native allocation fails, the thrown value
is retained with an empty frame list and the truncation flag set.

For a rejected promise, `value.rejection_error()` returns the same diagnostic
view without changing `value.promise_state()`. The record is preserved when
Ant receives an exception completion from an executor, reaction, thenable or
async function. Ordinary rejection values have no invented throw site, and
frames follow `Error.stackTraceLimit`. Promise forwarding and async ancestry
are not reconstructed. Other language packages keep their existing error
behavior; their native bindings expose the additive C API.

## Uncaught errors

An isolate never exits the process on an uncaught error. By default the error
is printed to stderr and the isolate keeps running; `set_uncaught_handler`
routes it to the host instead.

```rust
js.set_uncaught_handler(|js, promise, reason| {
    let kind = if promise.is_some() { "unhandled rejection" } else { "uncaught exception" };
    eprintln!("{kind}: {reason}");
});

js.eval("Promise.reject(new Error('oopsie'))")?;
js.run_loop();

js.clear_uncaught_handler();
```

- The handler runs on the isolate's thread while the loop or microtasks run
  (`run_loop`, `run_microtasks`, `poll`, `wait`), and may call back into the
  isolate.
- `promise` is `Some` for an unhandled promise rejection and `None` for an
  exception thrown from a callback such as a timer; `reason` is the rejection
  or thrown value.
- JavaScript handlers (`process.on('unhandledRejection')`,
  `onunhandledrejection`) take precedence when present.
- A panic in the handler is caught and discarded.

## Rules of the API

- **Values are rooted.** A `Value<'js>` holds a handle in the isolate for as
  long as it lives, so it is safe to keep in a `Vec`, a struct, or across any
  number of garbage collections. It cannot outlive its `Isolate`.
- **`Persistent` has no lifetime.** Use `value.persist()` to keep a value inside
  a host closure or any `'static` state. `persistent.get(&js)` returns `None`
  for another isolate or after the owning isolate is gone, and dropping it late
  is harmless.
- **One thread per isolate.** `Isolate` and everything borrowed from it are
  `!Send`. Different isolates can run on different threads at the same time.
  `InterruptHandle` is the one exception.
- **Errors carry the thrown value.** A failed call returns `rusty_ant::Error`;
  `Display` uses its safe diagnostic message, and `error.value(&js)` gives the
  value back. Returning `Err` from a host function
  throws: an error that came from JavaScript is rethrown as the same value, and
  `Error::new`, `Error::type_error` and `Error::range_error` create new ones.
- **Panics do not cross the engine.** A panic in a host function or module
  loader is caught and thrown into JavaScript as an `Error`.
- **Host closures are dropped by the collector.** A closure passed to
  `Isolate::function` is dropped when its function object is collected or the
  isolate is destroyed, whichever comes first. Its `Drop` must not call back
  into the isolate, apart from dropping `Persistent` values.
- **Bare isolates are sealed.** `Isolate::bare()` has no file, URL or
  `node_modules` loading. `set_module_loader` decides what every import
  resolves to.
