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
loop, and a sandboxed isolate with a host module loader.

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
