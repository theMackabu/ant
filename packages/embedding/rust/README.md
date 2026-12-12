# Ant for Rust

Two crates for embedding the Ant JavaScript runtime in a Rust program:

- `ant-sys`: raw `extern "C"` declarations for the embedding ABI in
  `<ant/embed.h>`, plus the build script that links `libant`.
- `ant`: a safe API on top of it.

## Building

The crates link a prebuilt `libant`. Build it once from the Ant repository:

```bash
meson setup build-embed -Db_lto=false
meson compile -C build-embed embed
```

Then point Cargo at the result:

```bash
export ANT_EMBED_DIR=/path/to/ant/build-embed/libant
cargo run --example embed
cargo test
```

If `ANT_EMBED_DIR` is unset, the build script asks `pkg-config` for `libant`.
The link settings (system libraries, C++ runtime) come from
`lib/libant.json` in that directory, so nothing is hard-coded per platform.

Depend on the safe crate by path:

```toml
[dependencies]
ant = { path = "/path/to/ant/packages/embedding/rust/ant" }
```

## Usage

```rust
use ant::{Error, Isolate, Result};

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

## Stopping a script

An isolate created with `Options { interruptible: true, .. }` (or
`Isolate::interruptible()`) can be stopped from another thread. The option makes
compiled code poll a flag, which costs a little speed, so it is off by default;
it combines with `bare`.

```rust
use std::{thread, time::Duration};
use ant::Isolate;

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
use ant::{Isolate, Options};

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
- **Errors carry the thrown value.** A failed call returns `ant::Error`; its
  `Display` is the JavaScript `ToString` of what was thrown and
  `error.value(&js)` gives the value back. Returning `Err` from a host function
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
