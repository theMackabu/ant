# Ant for Ruby

`ant-embed` embeds the Ant JavaScript runtime in a Ruby program. It binds the
embedding ABI in `<ant/embed.h>` through `fiddle`, so there is no compiled
extension and no third-party gem. The module is `Ant`.

## Setup

The gem loads a prebuilt shared `libant`. Build it once from the Ant
repository and point `ANT_EMBED_DIR` at the result:

```bash
meson setup build-embed -Db_lto=false
meson compile -C build-embed embed
export ANT_EMBED_DIR=/path/to/ant/build-embed/libant
```

`require "ant"` reads `$ANT_EMBED_DIR/lib/libant.json` and opens the library
named by its `shared` field (`lib/shared/libant.dylib` on macOS, `lib/shared/libant.so` on
Linux). A missing variable or file raises `LoadError`.

Ruby 3.3 or newer is required. `fiddle` ships with Ruby (as a bundled gem since
Ruby 4.0).

```bash
ruby examples/embed.rb
ruby test/test_embed.rb
```

## Usage

```ruby
require "ant"

Ant::Isolate.open do |js|
  js.global["add"] = ->(a, b) { a.to_f + b.to_f }
  js.global["config"] = { name: "demo", tags: %w[a b] }

  js.eval("add(10, 32)").to_ruby              # => 42
  js.eval("config.tags.map(t => t + '!')").to_ruby  # => ["a!", "b!"]

  mod = js.eval_module("app.mjs", "export const greet = name => `hello ${name}`;")
  mod.call_method("greet", "ant").to_s        # => "hello ant"

  begin
    js.eval("throw new RangeError('too far')")
  rescue Ant::JSError => error
    error.message                             # => "RangeError: too far"
    error.value["name"].to_s                  # => "RangeError"
  end
end
```

`Ant::Isolate.open` closes the isolate when the block returns. Without a block,
use `Ant::Isolate.new` (or `Ant::Isolate.bare`) and call `close` yourself.

`examples/embed.rb` covers host functions, objects, errors, modules, the event
loop, and a sandboxed isolate with a host module loader.

## The thread and fiber rule

An isolate belongs to the thread that created it, and to that thread's own
stack:

- Every call on an `Isolate` or one of its `Value`s must come from the `Thread`
  that created the isolate. Any other thread gets `Ant::WrongThreadError`.
  `js.interrupt` is the one exception.
- Calls must not come from inside a `Fiber`. That includes an `Enumerator`
  driven with `next`, which runs its block on a fiber, and fiber schedulers.
  The call raises `Ant::WrongThreadError`. Creating an isolate inside a fiber
  raises too: the engine refuses to start on a stack that is not the thread's
  own.
- Different isolates may run on different threads at the same time.

The reason is the collector: Ant scans the native stack of the creating thread
for live values. A fiber runs on a separate stack outside that range, so the
engine would scan the wrong memory.

Internal iteration is fine: `value.each { ... }`, `map`, `first`,
`each_slice` and the rest of `Enumerable` never switch fibers. `value.each`
without a block returns an enumerator over a snapshot of the array, so `next`
on it does not touch the isolate.

Do not call into an isolate from a `trap` handler, and do not enable M:N
threads (`RUBY_MN_THREADS=1`) for threads that own isolates.

## Values

`js.eval`, property reads and calls return `Ant::Value`. A value roots itself
in the isolate for as long as the Ruby object is alive, so it is safe to keep
in an array, a hash or an instance variable across any number of collections.
When Ruby collects the wrapper, its root is queued and released at the
isolate's next call; `value.release` does it right away.

Converting into JavaScript is implicit wherever a value is expected:

| Ruby                              | JavaScript                     |
| --------------------------------- | ------------------------------ |
| `nil`                             | `null`                         |
| `true`, `false`                   | boolean                        |
| `Integer`, `Float`                | number                         |
| `String`, `Symbol`                | string                         |
| `Array`                           | array                          |
| `Hash` with string or symbol keys | object                         |
| `Proc`, `Method`                  | function                       |
| `Ant::Value`                      | itself                         |

`js.undefined`, `js.external(object)` and `js.error(message, kind)` build the
values that have no Ruby literal. Anything else raises `TypeError`.

Converting out is explicit:

- `to_ruby` for JSON-like data: `nil`, booleans, `Integer` for integral numbers
  up to 2^53 and `Float` otherwise, `String`, `Array`, `Hash` with string keys
  (`symbolize_names: true` for symbols). BigInts become `Integer`, externals
  become the wrapped Ruby object, and functions, symbols and promises stay
  `Ant::Value`.
- `to_s` is JavaScript `ToString`, `to_f` and `to_i` are `ToNumber`, `truthy?`
  is `ToBoolean`, `inspect` is the engine's own inspector, `as_string` returns
  a `String` only for JavaScript strings.
- `type` returns `:undefined`, `:null`, `:boolean`, `:number`, `:bigint`,
  `:string`, `:symbol`, `:object` or `:function`; `array?`, `promise?`,
  `error?`, `external?` and one predicate per type refine it.

Objects and arrays: `value["key"]`, `value[:key]`, `value[2]`, `value[-1]`,
`[]=`, `key?`, `delete`, `keys`, `each_pair`, `length`, `push`, `<<`, `each`
and `Enumerable`. A `Value` used as a key reaches symbol-keyed properties.

Functions: `call(*args)`, `call_with(this, *args)`, `call_method(name, *args)`,
`construct(*args)` (alias `new_instance`).

Equality: `==` and `strict_equal?` are JavaScript `===`.

## Errors

A failed call raises `Ant::JSError`. Its message is the JavaScript `ToString`
of what was thrown and `error.value` is the thrown value itself.

A script stopped by `js.interrupt` or a timeout raises `Ant::Interrupted`, a
subclass of `Ant::JSError`. A script stopped by the isolate's `heap_limit:`
raises `Ant::HeapLimitExceeded`, a subclass of `Ant::Interrupted`.

Misuse of the binding raises `Ant::Error` (`Ant::JSError` is a subclass):
`Ant::WrongThreadError` for the thread and fiber rule, `Ant::ClosedError` for a
closed isolate or a released value. After `close`, every value of that isolate
is inert and raises `Ant::ClosedError` when used.

## Host functions

A `Proc` or `Method` converts to a function on its own. `js.function(name,
arity) { ... }` names it and sets `length`. Arguments arrive as `Ant::Value`s;
lambdas and methods are padded with `undefined` or truncated to their
parameter list, as JavaScript would. The return value is converted like any
other Ruby value. `js.current_call` gives `this`, `new_target`, `construct?`
and `args` for the call in progress.

What a host function raises becomes a JavaScript exception:

- `Ant::JSError` carrying a value rethrows that same value.
- `TypeError` and `ArgumentError` become a `TypeError`, `RangeError` a
  `RangeError`, any other `StandardError` an `Error` with its message.
- `throw`, `break` and other non-local exits are stopped at the boundary and
  become an `Error`.
- Exceptions outside `StandardError` (`Interrupt`, `SystemExit`,
  `SystemStackError`, a failed test assertion) throw an `Error` into
  JavaScript so the engine unwinds normally, and are raised again in Ruby when
  the outermost call into the isolate returns.

Nothing unwinds through the engine's frames.

The proc is kept alive by the isolate and dropped when its function object is
collected or the isolate is closed.

## Promises and the event loop

`js.promise` creates a pending promise; `resolve`, `reject`, `promise_state`
(`:pending`, `:fulfilled`, `:rejected`, or `nil` for a non-promise) and
`promise_result` work on it. `js.wait(value)` (or `value.await`) runs the event
loop until the promise settles and returns its value or raises its rejection.
`js.run_loop` runs until no work is left, `js.poll` runs one non-blocking turn
and reports whether work remains, `js.run_microtasks` drains the microtask
queue.

`eval`, `eval_module`, `import`, `wait` and `run_loop` release Ruby's global VM
lock while JavaScript runs, so other Ruby threads keep going; host functions
take it back for the duration of the callback.

An uncaught error does not exit the process. `js.uncaught_handler = handler`
installs anything that responds to `call(promise, reason)`: it is called while
the event loop runs for each unhandled promise rejection, and with a `nil`
promise for an exception thrown from a callback such as a timer. JavaScript
handlers such as `process.on('unhandledRejection')` come first. Without a
handler the error is printed to stderr and the isolate carries on; assigning
`nil` clears the handler. An exception raised by the handler is raised again
when the outermost call into the isolate returns.

## Stopping a script

An isolate created with `interruptible: true` can have its running JavaScript
stopped. The flag is opt-in because it makes compiled code poll for the
request, which costs a little speed.

```ruby
Ant::Isolate.open(interruptible: true) do |js|
  begin
    js.eval("for (;;) {}", timeout: 0.5)
  rescue Ant::Interrupted
    puts "too slow"
  end
  js.eval("1 + 1")
end
```

- `timeout: seconds` on `eval`, `eval_module` and `import` starts a watchdog
  thread that interrupts the isolate, stops it when the call returns, and
  clears an interrupt that fired too late to stop anything. It raises
  `ArgumentError` on an isolate that is not interruptible.
- `js.interrupt` may be called from any thread or fiber. The script unwinds at
  its next loop iteration or call into a built-in or host function, so a
  statement or two may still run first. `try`/`catch` does not catch the
  interrupt and `finally` blocks do not run. The outermost call into the
  isolate raises `Ant::Interrupted`, a subclass of `Ant::JSError`, and the
  isolate is usable again afterwards. On an isolate without
  `interruptible: true`, and after `close`, `interrupt` does nothing.
- An interrupt stops the whole stack of calls. If a host function rescues
  `Ant::Interrupted` from a nested `eval` and returns normally, the engine
  raises the interrupt again in the script that called the host function. A
  timeout on a nested call therefore ends the outer script too.
- An interrupt requested while nothing runs stays pending and stops a later
  script. `js.clear_interrupt`, on the isolate's thread, cancels it. When you
  drive your own watchdog, clear first, start the watchdog, run, stop the
  watchdog.
- Another Ruby thread can only call `interrupt` while the isolate's thread has
  released the global VM lock: inside `eval`, `eval_module`, `import`, `wait`
  and `run_loop`. Every other entry point (`value.call`, `construct`, property
  access that runs a getter, `run_microtasks`, `poll`) holds the lock while
  JavaScript runs, so a loop entered that way cannot be stopped from Ruby
  unless it calls a host function that sleeps or does I/O. Run untrusted code
  through `eval` with a `timeout:`.
- Only JavaScript is interrupted. A script blocked inside a host function
  keeps going until that function returns, and `js.wait` or `js.run_loop`
  sitting idle in the event loop is not woken: an interrupt ends the callback
  that is running, not the wait. For that reason `wait` takes no timeout.

## Limiting the heap

`heap_limit: bytes` stops an isolate whose live heap (objects, arrays, strings
and array buffer contents) is still larger than that after a full collection.
It does not need `interruptible: true`.

```ruby
Ant::Isolate.open(heap_limit: 64 << 20) do |js|
  begin
    js.eval("const keep = []; for (;;) keep.push(new Array(1024).fill(0))")
  rescue Ant::HeapLimitExceeded
    puts "too big"
  end
  js.eval("1 + 1")
end
```

The script unwinds like an interrupt: `try`/`catch` does not catch it and
`finally` blocks do not run. The outermost call into the isolate raises
`Ant::HeapLimitExceeded`, a subclass of `Ant::Interrupted` whose
`error.value["code"]` is `"ERR_HEAP_LIMIT_EXCEEDED"`, and the isolate is usable
again afterwards.

## Modules

`js.eval_module(name, source)` evaluates an ES module and returns its
namespace; `name` shows up in stack traces. `js.import(specifier)` imports
through the isolate's loader. `js.register_module(specifier, source)` adds a
synthetic module.

`Ant::Isolate.bare` creates a sealed isolate with no file, URL or
`node_modules` loading and no host globals such as `process`. Install a loader
to decide what every import resolves to:

```ruby
class Sandbox
  def resolve(specifier, referrer)
    { "./math" => "app:math", "host:config" => "app:config" }[specifier]
  end

  def load(key)
    case key
    when "app:math" then "export const square = x => x * x;"
    when "app:config" then { limit: 3 }
    end
  end
end

Ant::Isolate.open(bare: true) do |js|
  js.module_loader = Sandbox.new
  js.eval_module("main.mjs", "import { square } from './math'; export const area = square(3);")["area"].to_ruby
end
```

`resolve` returns a string key, an exports object (a `Hash` or `Ant::Value`),
or `nil` for not found. `load` returns module source as a `String` or an
exports object.

## Externals

`js.external(object)` wraps any Ruby object in an opaque JavaScript object.
`value.external` returns the object back (`nil` for anything that is not an
external) and `value.external?` tells the two apart. The Ruby object stays
alive until the external is collected or the isolate is closed.

## Closing

An isolate that is never closed is never destroyed: Ruby cannot run the
engine's teardown from a finalizer, because it has to happen on the owning
thread. Use the block form or call `close`.
