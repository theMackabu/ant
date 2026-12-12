# Ant for Python

A pure-Python package, `ant`, for embedding the Ant JavaScript runtime. It
loads the shared `libant` with `ctypes` and binds the embedding ABI in
`<ant/embed.h>`. There is no compiled extension and no dependency outside the
standard library. Python 3.9 or newer.

## Setup

Build `libant` once from the Ant repository:

```bash
meson setup build-embed -Db_lto=false
meson compile -C build-embed embed
export ANT_EMBED_DIR=$PWD/build-embed/libant
```

The package reads `ANT_EMBED_DIR` and takes the library path from the `shared`
field of `lib/libant.json` in that directory (`lib/shared/libant.dylib` on macOS,
`lib/shared/libant.so` on Linux). To use a library somewhere else, call
`ant.load(path)` before creating an isolate; `path` is either the shared
library itself or a directory laid out like `ANT_EMBED_DIR`. If neither is
available, the first use raises `ant.LibraryError`.

Then, from this directory:

```bash
PYTHONPATH=src python3 examples/embed.py
PYTHONPATH=src python3 -m unittest discover -s tests -v
```

or install it with `pip install .`.

## Usage

```python
import ant

with ant.Isolate() as js:
    def add(a, b):
        left, right = a.as_number(), b.as_number()
        if left is None or right is None:
            raise ant.JSError("add() expects two numbers", ant.ErrorKind.TYPE)
        return left + right

    js.globals["add"] = add
    assert js.eval("add(10, 32)").to_python() == 42

    module = js.eval_module("app.mjs", "export const greet = name => `hello ${name}`;")
    print(module["greet"]("ant"))

    config = js.eval("({ name: 'ant', tags: ['fast', 'small'] })")
    print(config["name"], len(config["tags"]), config.to_python())

    try:
        js.eval("throw new RangeError('too far')")
    except ant.JSError as error:
        print(error, error.value["name"])
```

`examples/embed.py` covers host functions, objects, errors, modules, the event
loop, and a sandboxed isolate with a host module loader.

## The API in brief

`ant.Isolate(bare=False, interruptible=False, heap_limit=None, args=())` creates an isolate; use it
as a context manager or call `close()`.

| Call | Result |
| --- | --- |
| `js.eval(source, timeout=None)` | evaluates a script |
| `js.eval_module(name, source, timeout=None)` | evaluates an ES module, returns its namespace |
| `js.import_module(specifier, timeout=None)` | imports a module, returns its namespace |
| `js.register_module(specifier, source)` | makes a source importable under a specifier |
| `js.set_module_loader(loader)` | installs `resolve(specifier, referrer)` and `load(key)` |
| `js.globals`, `js.undefined`, `js.null` | the global object and the two empty values |
| `js.value(obj)` | converts a Python object to a `Value` |
| `js.object(mapping)`, `js.array(items)`, `js.promise()`, `js.error(message, kind)` | new JavaScript values |
| `js.function(callable, name=None, arity=None)` | a host function |
| `js.external(obj)` | an opaque JavaScript object carrying any Python object |
| `js.set_uncaught_handler(handler)` | calls `handler(promise, reason)` for uncaught errors; `None` clears it |
| `js.wait(value)` | blocks until a promise settles, running the event loop |
| `js.run_loop()`, `js.poll()`, `js.run_microtasks()` | event loop control |
| `js.collect_garbage()` | a full collection |
| `js.interrupt()`, `js.clear_interrupt()` | stop the running script from any thread; cancel a pending stop |
| `js.current_call` | inside a host function: `this`, `new_target`, `args`, `is_construct` |
| `ant.version()`, `ant.load(path)` | engine version, explicit library path |

A `Value` supports:

- `value[key]`, `value[key] = x`, `del value[key]`, `key in value` with a
  string, an index, or another `Value` (a symbol, for instance) as the key.
  These follow JavaScript: a missing property is `undefined`, `in` is the
  JavaScript `in` operator, and `array[-1]` is the property `"-1"`.
- `len(value)` for arrays and anything with a numeric `length`; iteration over
  arrays and anything with `Symbol.iterator`.
- `value(*args, this=...)`, `value.call_method(name, *args)`,
  `value.construct(*args)` (also spelled `value.new(*args)`). Calls take
  `timeout=seconds` as well.
- `value.attrs.name` for attribute-style access. A function read this way
  remembers its object, so `counter.attrs.increment()` calls it as a method.
  Plain attribute access on `Value` itself is not mapped to JavaScript
  properties, because property names such as `get` or `keys` would collide
  with the Python methods and a misspelled method would silently read
  `undefined`.
- `value.to_python()` for JSON-like data: `None`, `bool`, `int` or `float`,
  `str`, `list`, `dict`. Integral numbers within the safe integer range become
  `int`; BigInts become `int`; an external becomes its Python object;
  functions, symbols, promises and errors stay `Value`s; a cycle raises
  `ValueError`.
- Typed accessors that never coerce (`as_bool()`, `as_number()`,
  `as_string()`, each `None` on a type mismatch), coercions that can throw
  (`to_number()`, `to_string()`, `float(value)`, `int(value)`), `value.type`,
  the `is_*()` predicates, `keys()`, `push()`, `to_list()`, `inspect()`,
  `external()`, and for promises `resolve()`, `reject()`, `promise_state()`,
  `promise_result()`.
- `str(value)` is JavaScript `ToString`, `repr(value)` wraps the engine's
  inspect output, and `bool(value)` is JavaScript truthiness (so an empty
  array is true).
- `==` is identity of the Python wrapper, not JavaScript equality. Two
  wrappers for the same object are not `==`; use `a.strict_equals(b)` for
  `===`. This keeps `Value` hashable and keeps `==` from running engine code.

Python objects passed where a value is expected are converted: `None` to
`null`, `ant.UNDEFINED` to `undefined`, `bool`, `int` and `float` to booleans
and numbers, `str` to a string, `list` and `tuple` to an array, `dict` with
string keys to an object, a callable to a host function, and a `Value` to
itself. Anything else raises `TypeError`.

## Stopping a script

An isolate created with `interruptible=True` can have its running JavaScript
stopped. The flag is opt-in because it makes compiled code poll for the
request, which costs a little speed.

```python
with ant.Isolate(interruptible=True) as js:
    try:
        js.eval("for (;;) {}", timeout=0.5)
    except ant.Interrupted:
        print("too slow")
    js.eval("1 + 1")
```

- `timeout=seconds` on `eval`, `eval_module`, `import_module`, `value(...)`,
  `value.call(...)` and `value.call_method(...)` starts a `threading.Timer`
  that interrupts the isolate, cancels it when the call returns, and clears an
  interrupt that fired too late to stop anything. It raises `ValueError` on an
  isolate that is not interruptible.
- `js.interrupt()` is the one method that may be called from any thread. The
  script unwinds at its next loop iteration or call into a built-in or host
  function, so a statement or two may still run first. `try`/`catch` does not
  catch the interrupt and `finally` blocks do not run. The outermost call into
  the isolate raises `ant.Interrupted`, a subclass of `ant.JSError`, and the
  isolate is usable again afterwards. On an isolate without
  `interruptible=True`, and after `close()`, `interrupt()` does nothing.
- An interrupt stops the whole stack of calls. If a host function catches
  `ant.Interrupted` from a nested `eval` and returns normally, the engine
  raises the interrupt again in the script that called the host function. A
  timeout on a nested call therefore ends the outer script too.
- An interrupt requested while nothing runs stays pending and stops a later
  script. `js.clear_interrupt()`, on the isolate's thread, cancels it. When you
  drive your own watchdog, clear first, start the watchdog, run, stop the
  watchdog.
- Only JavaScript is interrupted. A script blocked inside a host function
  keeps going until that function returns, and `js.wait()` or `js.run_loop()`
  sitting idle in the event loop is not woken: an interrupt ends the callback
  that is running, not the wait. For that reason `wait` takes no timeout.
- A `Timer` or any other thread can interrupt because `ctypes` releases the
  GIL for every call into the engine. A signal handler cannot: Python runs it
  on the main thread only after the call returns.

## Limiting the heap

`heap_limit=bytes` stops an isolate whose live heap (objects, arrays, strings
and array buffer contents) is still larger than that after a full collection.
It does not need `interruptible=True`.

```python
with ant.Isolate(heap_limit=64 << 20) as js:
    try:
        js.eval("const keep = []; for (;;) keep.push(new Array(1024).fill(0))")
    except ant.HeapLimitExceeded:
        print("too big")
    js.eval("1 + 1")
```

The script unwinds like an interrupt: `try`/`catch` does not catch it and
`finally` blocks do not run. The outermost call into the isolate raises
`ant.HeapLimitExceeded`, a subclass of `ant.Interrupted` whose `value["code"]` is
`"ERR_HEAP_LIMIT_EXCEEDED"`, and the isolate is usable again afterwards.

## Rules of the API

- **One thread per isolate.** An isolate belongs to the OS thread that created
  it, and every call on it or on its values must come from that thread; any
  other thread gets `RuntimeError`; `js.interrupt()` is the one exception.
  Different isolates can run on different
  threads at the same time, and the GIL is released while JavaScript runs.
  The collector scans that thread's native stack, so the calls must also come
  from its normal stack: greenlets and other stack-switching schemes are not
  supported.
- **Values are rooted.** A `Value` holds a handle in its isolate for as long as
  it lives, so it can sit in a list, a dict, an object attribute or a closure
  across any number of collections. `value.close()` releases it early.
  A `Value` may be dropped on any thread: its handle is queued and released
  the next time the isolate is used on its own thread.
- **Values die with their isolate.** After `js.close()`, every operation on
  the isolate or on its values raises `RuntimeError`; `repr()`, `close()` and
  garbage collection of the wrappers stay safe.
- **Close isolates.** An isolate dropped without `close()` is closed by its
  finalizer only if that runs on the owning thread. Otherwise it is leaked
  with a `ResourceWarning`.
- **Errors carry the thrown value.** A failed call raises `ant.JSError`;
  `str(error)` and `error.message` are the JavaScript `ToString` of what was
  thrown and `error.value` is the thrown `Value`.
- **Host functions.** A callable receives its arguments as `Value`s and may
  return anything convertible; returning `None` gives `undefined`. Raising
  `ant.JSError(value)` throws that exact value, so an error caught from
  JavaScript and re-raised keeps its identity. `ant.JSError(message, kind)`
  throws a new error of that kind. Any other exception becomes a JavaScript
  `Error` with the exception's text as its message. `KeyboardInterrupt` and
  `SystemExit` are thrown into JavaScript the same way and raised again in
  Python when the outermost call into the isolate returns, even if the script
  caught them.
- **Callables are released by the collector.** A callable passed to
  `js.function`, and an object passed to `js.external`, is released after its
  JavaScript object is collected, or when the isolate closes, whichever comes
  first.
- **Bare isolates are sealed.** `ant.Isolate(bare=True)` has no file, URL or
  `node_modules` loading. `set_module_loader` decides what every import
  resolves to: `resolve` returns a string key, an exports object, or `None`
  for not found; `load` returns module source as a string, or an exports
  object (a `dict` or a `Value`).
- **Uncaught errors do not exit the process.** An unhandled promise rejection
  reaches the `set_uncaught_handler` callable as `(promise, reason)`, and an
  exception thrown from a callback such as a timer as `(None, reason)`, while
  the event loop runs. JavaScript handlers such as
  `process.on('unhandledRejection')` come first. Without a handler the error
  is printed to stderr and the isolate carries on. An exception raised by the
  handler is raised again in Python when the outermost call into the isolate
  returns.
- **Strings are UTF-8 at the boundary.** A lone surrogate in a Python string
  is replaced with U+FFFD on the way in. One in a JavaScript string comes out
  as a lone surrogate in the Python `str`.
