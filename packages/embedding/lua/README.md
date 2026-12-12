# Ant for Lua

LuaJIT bindings for embedding the Ant JavaScript runtime. The package is one
file, `ant.lua`, that binds the C ABI in `<ant/embed.h>` through LuaJIT's `ffi`
library and loads the prebuilt `libant` shared library at runtime.

**LuaJIT 2.1 is required.** Plain PUC Lua has no FFI and cannot load this
module.

## Setup

Build the dist once from the Ant repository and point `ANT_EMBED_DIR` at it:

```bash
meson setup build-embed -Db_lto=false
meson compile -C build-embed embed
export ANT_EMBED_DIR=$PWD/build-embed/libant
```

`ant.lua` reads the `shared` field of `$ANT_EMBED_DIR/lib/libant.json`
(`lib/shared/libant.dylib` on macOS, `lib/shared/libant.so` on Linux) and passes that path to
`ffi.load`. With `ANT_EMBED_DIR` unset it falls back to `ffi.load("ant")`, which
searches the system library path.

Put `ant.lua` on `package.path`, or install it with
`luarocks make ant-embed-scm-1.rockspec`. From this directory:

```bash
luajit examples/embed.lua
luajit tests/test_embed.lua
```

The test runner takes an optional substring to run matching tests only, prints
one line per test, and exits non-zero when anything fails.

## Usage

```lua
local ant = require("ant")

local js = ant.new()
local global = js:global()

global:set("add", js:func("add", 2, function(call, a, b)
  if not (a and b and a:is_number() and b:is_number()) then
    error(ant.type_error("add() expects two numbers"))
  end
  return a:number() + b:number()
end))

print(js:eval("add(10, 32)"))

local module = js:eval_module("app.mjs", "export const greet = name => `hello ${name}`;")
print(module:call_method("greet", "ant"))

local ok, problem = pcall(js.eval, js, "throw new RangeError('too far')")
print(ok, problem.message, problem.value:get("name"))

js:close()
```

`examples/embed.lua` covers host functions, objects, errors, modules, garbage
collection, the event loop, and a sandboxed isolate with a host module loader.

## API

### Module

| Call | Result |
| ---- | ------ |
| `ant.version()` | engine version string |
| `ant.new(options)` | a full isolate; `options` may carry `args` (becomes `process.argv`), `stack_limit`, `heap_limit`, `loader`, `interruptible` |
| `ant.bare(options)` | a sealed isolate: no `process`, no `node:` modules, no loader of its own |
| `ant.null`, `ant.undefined` | sentinels for JavaScript `null` and `undefined` |
| `ant.array(t)`, `ant.object(t)` | mark a table so it always converts to an array or an object |
| `ant.error(message, kind)`, `ant.type_error(message)`, `ant.range_error(message)` | error objects to raise from a host function; `kind` is `"error"`, `"type"`, `"syntax"`, `"reference"` or `"range"` |
| `ant.throw(value)` | error object that rethrows `value` itself |
| `ant.is_value(x)`, `ant.is_error(x)` | type tests |

### Isolate

`js:eval(source)`, `js:eval_module(name, source)`, `js:import(specifier)`,
`js:register_module(specifier, source)`, `js:set_module_loader(loader)`,
`js:set_uncaught_handler(fn)`,
`js:global()`, `js:value(x)`, `js:string(s)`, `js:number(n)`, `js:boolean(b)`,
`js:null()`, `js:undefined()`, `js:object(t)`, `js:array(t)`, `js:promise()`,
`js:error(message, kind)`, `js:func([name, [arity,]] fn)`, `js:external(x)`,
`js:wait(value)`, `js:run_loop()`, `js:poll()`, `js:run_microtasks()`,
`js:collect_garbage()`, `js:interrupt()`, `js:clear_interrupt()`,
`js:is_interruptible()`, `js:pointer()`, `js:close()`, `js:is_closed()`.

`js:wait(value)` blocks, running the event loop, until a promise settles: it
returns the fulfilment value or raises the rejection. `js:poll()` runs one
non-blocking turn of the loop and returns whether work remains.

An isolate is not closed by the Lua garbage collector. Call `js:close()` when
you are done with it; that destroys the engine and releases every host function
and external.

### Values

A JavaScript value is a small cdata object. It keeps its value rooted in the
isolate until Lua collects it or you call `v:release()`.

| Group | Methods |
| ----- | ------- |
| Type | `v:type()`, `v:is_undefined()`, `v:is_null()`, `v:is_nullish()`, `v:is_boolean()`, `v:is_number()`, `v:is_string()`, `v:is_object()`, `v:is_function()`, `v:is_array()`, `v:is_promise()`, `v:is_error()` |
| Reading | `v:number()`, `v:string()`, `v:boolean()` return `nil` when the value is not of that type; `v:truthy()`; `v:to_number()` and `v:to_string()` coerce as JavaScript does and may raise; `tostring(v)` is JavaScript `ToString`; `v:inspect()`; `v:to_lua()` |
| Properties | `v:get(key)`, `v:set(key, value)`, `v:has(key)`, `v:delete(key)`, `v:keys()` |
| Arrays | `v:len()` (also `#v`), `v:push(...)`, `v:items()` |
| Calling | `v:call(this, ...)`, `v(...)`, `v:call_method(name, ...)`, `v:construct(...)` |
| Promises | `v:resolve(x)`, `v:reject(x)`, `v:promise_state()` returns `"pending"`, or `"fulfilled"` / `"rejected"` plus the settled value, or `nil` for a non-promise |
| Other | `v:strict_equals(x)` (also `a == b` between two values), `v:external()`, `v:release()`, `v:is_alive()`, `v:raw()`, `v:isolate()` |

A property key is a string, a number, or a value (a symbol, for example).
**Indices are zero based, exactly as in JavaScript:** `array:get(0)` is the
first element. Only `v:to_lua()` and `v:items()` build Lua tables, and those
are ordinary one-based sequences.

`v:raw()` is the engine's 64-bit representation as a `uint64_t` cdata. Never
pass it through `tonumber`: a Lua number has 53 bits of mantissa and the value
would be corrupted.

### Conversions

Wherever a JavaScript value is expected you can pass a Lua value:

| Lua | JavaScript |
| --- | ---------- |
| `nil`, `ant.undefined` | `undefined` |
| `ant.null` | `null` |
| boolean, number, string | boolean, number, string |
| table with keys `1..n` only | array |
| any other table | object; number keys become strings, an empty table is `{}` (use `ant.array({})` for `[]`) |
| function | host function |
| value | itself |

Nothing converts back implicitly. `v:to_lua()` turns JSON-like data into Lua:
`undefined` becomes `nil`, `null` becomes `ant.null`, arrays become sequences,
plain objects become tables keyed by their own enumerable string keys.
Functions, promises, symbols and bigints stay values. Cyclic data raises.

### Errors

Every failure raises a Lua error object, so wrap calls in `pcall`. The object
has `message` (JavaScript `ToString` of what was thrown), `value` (the thrown
value, absent for usage errors raised by the binding), `err:is_thrown()`,
`err:is_interrupt()`, `err:is_heap_limit()`, and a `__tostring`.

### Stopping a script

An isolate created with `interruptible = true` (it combines with `bare`) can
have its running JavaScript stopped. The flag is opt-in because it makes
compiled code poll for the request, which costs a little speed.

```lua
local js = ant.new({ interruptible = true })

local budget = 1000
js:global():set("tick", function()
  budget = budget - 1
  if budget == 0 then js:interrupt() end
end)

local ok, problem = pcall(js.eval, js, "for (;;) tick()")
print(ok, problem:is_interrupt())
print(js:eval("1 + 1"))
```

- `js:interrupt()` asks the script to stop. It unwinds at its next loop
  iteration or call into a built-in or host function, so a statement or two
  after the host function returns may still run. `try`/`catch` does not catch
  the interrupt and `finally` blocks do not run. The outermost call into the
  isolate raises an error whose `err:is_interrupt()` is true, and the isolate
  is usable again afterwards. On an isolate without `interruptible = true`,
  and after `js:close()`, `js:interrupt()` does nothing.
- An interrupt stops the whole stack of calls. If a host function catches the
  error from a nested `js:eval` and returns normally, the engine raises the
  interrupt again in the script that called the host function.
- An interrupt requested while nothing runs stays pending and stops a later
  script. `js:clear_interrupt()` cancels it.
- **There is no timeout helper.** A Lua state runs on one OS thread, and while
  JavaScript runs that thread is inside the engine: no Lua code, and no debug
  hook, gets a turn unless the script calls a host function. Stopping a script
  that calls nothing, such as `for (;;) {}`, takes a second OS thread in the
  host program. `Ant_Embed_Interrupt(ant_t *)` is the one function of the C ABI
  that is safe to call from any thread, and `js:pointer()` returns the
  `ant_t *` (a cdata, `nil` once closed) to hand to it. The host owns the
  lifetime: the watchdog thread must be stopped before `js:close()`, because
  the pointer dangles afterwards. Call `js:clear_interrupt()` after stopping
  the watchdog so a late interrupt cannot stop the next script.
- Only JavaScript is interrupted. A script blocked inside a host function
  keeps going until that function returns, and `js:wait()` or `js:run_loop()`
  sitting idle in the event loop is not woken.

### Limiting the heap

`heap_limit = bytes` stops an isolate whose live heap (objects, arrays, strings
and array buffer contents) is still larger than that after a full collection.
It does not need `interruptible = true`.

```lua
local js = ant.new({ heap_limit = 64 * 1024 * 1024 })

local ok, problem = pcall(js.eval, js, "const keep = []; for (;;) keep.push(new Array(1024).fill(0))")
print(ok, problem:is_heap_limit())
print(js:eval("1 + 1"))
```

The script unwinds like an interrupt: `try`/`catch` does not catch it and
`finally` blocks do not run. The outermost call into the isolate raises an
error whose `err:is_interrupt()` and `err:is_heap_limit()` are both true and
whose `value` has the `code` `"ERR_HEAP_LIMIT_EXCEEDED"`, and the isolate is
usable again afterwards.

### Host functions

`fn(call, ...)` receives the arguments as values after a `call` table with
`js`, `this`, `new_target`, `is_construct`, `nargs` and `args`. Whatever it
returns is converted as above.

Raising inside a host function throws in JavaScript:

- an error object that carries a value (one caught from a failed call, or
  `ant.throw(value)`) rethrows that same value, identity preserved;
- `ant.error`, `ant.type_error` and `ant.range_error` throw the matching
  JavaScript error;
- any other Lua error throws an `Error` whose message is the error text. Use
  `error(message, 0)` to leave out the `file:line:` prefix.

The Lua function is released when its JavaScript function is collected, or when
the isolate closes. All host functions share one FFI callback, so their number
is not bounded by LuaJIT's callback slots.

### Module loader

```lua
local js = ant.bare()

js:set_module_loader({
  resolve = function(specifier, referrer)
    if specifier == "./math" then return "app:math" end
    if specifier == "host:config" then return { limit = 3 } end
  end,
  load = function(key)
    return "export const square = x => x * x;"
  end,
})
```

`resolve` returns a string key, an exports object, or `nil` for "not found".
`load` returns a source string or an exports object. A bare isolate has no
`node:` or host modules, so the loader decides what every import resolves to.

### Uncaught errors

```lua
js:set_uncaught_handler(function(promise, reason)
  io.stderr:write("uncaught: ", reason:get("message"):string(), "\n")
end)
```

An uncaught error does not exit the process. The handler is called while the
event loop runs for each unhandled promise rejection, and with a `nil` promise
for an exception thrown from a callback such as a timer. JavaScript handlers
such as `process.on('unhandledRejection')` come first. Without a handler the
error is printed to stderr and the isolate carries on; `nil` clears the
handler. A Lua error raised by the handler is discarded.

### Externals

`js:external(x)` wraps any Lua value in an opaque JavaScript object and
`v:external()` gives it back (`nil` for anything else). The Lua value is
released when the object is collected or the isolate closes.

## Rules

**One OS thread per isolate.** An isolate belongs to the thread that created it
and uses that thread's stack for garbage collection. Coroutines are fine: they
run on the same C stack. `Ant_Embed_Interrupt` on `js:pointer()` is the only
thing another thread may do to an isolate. Never hand an isolate or its values to a `lua_State`
running on another OS thread; create a separate isolate there instead.

**Do not yield across the engine.** A host function or loader callback cannot
`coroutine.yield` out through JavaScript; the yield fails and becomes a
JavaScript exception.

**Values are rooted, and inert after close.** The engine cannot see what Lua
holds, so every value roots itself and may be stored anywhere for any length of
time. The Lua finalizer never touches the engine directly: it queues the root,
and the isolate frees queued roots at the start of its next operation and on
close. After `js:close()` every method on the isolate and its values raises
`isolate is closed`; `v:release()` and collection stay harmless. A value cannot
be used with another isolate.

**The module is not JIT-compiled.** Almost any engine call can run a garbage
collection that calls back into Lua, and LuaJIT forbids callbacks from compiled
FFI calls, so `ant.lua` turns the JIT off for its own functions. Your code stays
compiled.

**`ant.lua` holds four FFI callbacks for the life of the process**, shared by
every isolate.
