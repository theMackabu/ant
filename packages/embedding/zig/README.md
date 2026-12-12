# Ant for Zig

Zig bindings for embedding the Ant JavaScript runtime. The package links the
prebuilt `libant` dist and wraps its C ABI (`ant/embed.h`) in an idiomatic API.
Requires Zig 0.17.1 or newer.

## Pointing at the dist

The build needs the libant dist directory, the one that contains
`lib/libant.json`, `lib/libant.a`, and `include/`. Give it either way:

```sh
zig build test -Dant-embed=/path/to/libant
ANT_EMBED_DIR=/path/to/libant zig build run
```

`build.zig` reads `lib/libant.json` and applies what it lists: the archive, the
C++ runtime, system libraries, frameworks, and library search paths. On macOS
the deployment target from the manifest becomes the default minimum OS version
unless you pass `-Dtarget`.

Steps: `zig build` installs `bin/ant-zig-example`, `zig build run` runs it, and
`zig build test` runs the behavioral tests.

## Using it from another project

`build.zig.zon` (a `.path` must be relative to your build root):

```zig
.dependencies = .{
    .ant = .{ .path = "../ant/packages/embedding/zig" },
},
```

`build.zig`:

```zig
const ant = b.dependency("ant", .{ .target = target, .optimize = optimize });
exe.root_module.addImport("ant", ant.module("ant"));
```

The module carries the link settings, so nothing else is needed. The dist is
found through `ANT_EMBED_DIR`, or pass it explicitly:

```zig
const ant = b.dependency("ant", .{
    .target = target,
    .optimize = optimize,
    .@"ant-embed" = @as([]const u8, "/path/to/libant"),
});
```

## Usage

```zig
const std = @import("std");
const ant = @import("ant");

fn add(call: *const ant.Call(void)) !ant.Value {
    const a = call.arg(0).asNumber() orelse return call.js.throwError(.type, "expected numbers");
    const b = call.arg(1).asNumber() orelse return call.js.throwError(.type, "expected numbers");
    return call.js.number(a + b);
}

pub fn main() !void {
    const js = try ant.Isolate.init(.{});
    defer js.deinit();

    try js.global().set("add", try js.function("add", 2, add));

    const result = js.eval("add(40, 2)") catch |err| switch (err) {
        error.JsException => {
            var buffer: [256]u8 = undefined;
            std.debug.print("{s}\n", .{js.exceptionMessage(&buffer).?});
            return err;
        },
    };
    std.debug.print("{d}\n", .{result.asNumber().?});
}
```

### Errors

Fallible calls return `error.JsException`. The thrown value is kept, rooted, on
the isolate until the next exception replaces it: read it with
`js.exception()`, format it with `js.exceptionMessage(buffer)` or
`js.exceptionMessageAlloc(allocator)`, and drop it with `js.clearException()`.

### Host functions

A host function takes `*const ant.Call(Data)` and returns `ant.Value`, `void`,
or an error union of either. `call.js`, `call.this`, `call.new_target`,
`call.arg(i)`, `call.argCount()`, and `call.data` (a `*Data`) describe the call.
Returning `error.JsException` rethrows the isolate's pending exception
(`call.js.throw(value)` and `call.js.throwError(kind, message)` set it and
return that error). Any other Zig error becomes a JS `Error` whose message is
the error name.

`js.function(name, arity, func)` creates a function without user data;
`js.functionWithData(name, arity, func, &data, finalize)` attaches a typed
pointer and an optional finalizer. The finalizer runs when the function is
collected or the isolate is destroyed and must not call into the isolate.

### Module loader

```zig
const Loader = struct {
    pub fn resolve(self: *Loader, js: *ant.Isolate, specifier: []const u8, referrer: []const u8) !?ant.Value { ... }
    pub fn load(self: *Loader, js: *ant.Isolate, key: []const u8) !ant.Value { ... }
};

const js = try ant.Isolate.init(.{ .bare = true });
js.setModuleLoader(Loader, &loader);
```

`resolve` returns a string key, an exports object, or `null` for "not found".
`load` returns a source string or an exports object. A bare isolate has no
`node:` or host modules, so the loader is the only way to import anything.

### Uncaught errors

```zig
const Reporter = struct {
    pub fn uncaught(self: *Reporter, js: *ant.Isolate, promise: ?ant.Value, reason: ant.Value) void { ... }
};

js.setUncaughtHandler(Reporter, &reporter);
js.clearUncaughtHandler();
```

An isolate never exits the process on an uncaught error. By default the error
is printed to stderr and the isolate keeps running; with a handler set,
`uncaught` is called instead, on the isolate's thread while the loop or
microtasks run, and may call back into the isolate. `promise` is the rejected
promise for an unhandled rejection and `null` for an exception thrown from a
callback such as a timer; `reason` is the rejection or thrown value. JavaScript
handlers (`process.on('unhandledRejection')`, `onunhandledrejection`) take
precedence when present. The handler pointer must stay valid until it is
replaced, cleared, or the isolate is destroyed.

### Stopping a script

An isolate created with `.interruptible = true` can be stopped from another
thread. The option makes compiled code poll a flag, which costs a little speed,
so it is off by default; it combines with `.bare`.

```zig
fn watchdog(handle: ant.InterruptHandle) void {
    defer handle.deinit();
    sleepMs(100);
    _ = handle.interrupt();
}

const js = try ant.Isolate.init(.{ .interruptible = true });
defer js.deinit();

js.clearInterrupt();
const thread = try std.Thread.spawn(.{}, watchdog, .{js.interruptHandle()});
const result = js.eval("for (;;) {}");
thread.join();

if (result) |_| {} else |_| {
    if (js.exception().?.isInterrupt()) std.debug.print("stopped\n", .{});
}
```

- `js.interruptHandle()` returns an `ant.InterruptHandle`, the only part of the
  API that may be used from another thread. Every handle, and every
  `handle.clone()`, is released with `deinit()`, on any thread, before or after
  the isolate is destroyed. `interrupt()` returns `false` and does nothing once
  the isolate is gone, so a late watchdog is harmless. The handle's shared state
  comes from the isolate's allocator, which therefore has to be thread-safe
  when handles are released on other threads (the default `c_allocator` is).
- Running JavaScript unwinds at its next loop back-edge or call. `try`/`catch`
  cannot swallow the interrupt, and a host function that swallows it from a
  nested call has it raised again when the function returns. The outermost call
  returns `error.JsException` and `js.exception().?.isInterrupt()` is true;
  after that the isolate is usable again.
- An interrupt requested while nothing is running stays pending and stops the
  next script. `js.clearInterrupt()` drops a pending one: clear, start the
  watchdog, run, stop the watchdog.
- Only JavaScript is interrupted. A script blocked inside a host function keeps
  waiting until that function returns.
- On an isolate created without the option, `interrupt()` has no effect.

### Heap limit

`.heap_limit` caps the isolate's live heap in bytes: objects, arrays, strings
and array buffer contents. `0`, the default, means no limit, and the option does
not need `.interruptible`.

```zig
const js = try ant.Isolate.init(.{ .heap_limit = 64 << 20 });
defer js.deinit();

if (js.eval("const keep = []; for (;;) keep.push(new Array(1024).fill(0))")) |_| {} else |_| {
    if (js.exception().?.isHeapLimit()) std.debug.print("out of memory\n", .{});
}
```

- A script that is still over the limit after a full collection unwinds like an
  interrupt: `try`/`catch` cannot swallow it, the outermost call returns
  `error.JsException`, and `js.exception().?` answers true to both
  `isInterrupt()` and `isHeapLimit()`. The thrown error's `code` is
  `ERR_HEAP_LIMIT_EXCEEDED`; after that the isolate is usable again.

## Rules

**`Value` is stack-only.** The collector scans the native stack conservatively,
so a `Value` in a local variable or a parameter is safe. A `Value` stored on the
heap (an `ArrayList`, an allocated struct, a global) is invisible to the
collector and may be freed under you. For anything that outlives the current
call stack, use `value.persist()` and keep the `Persistent`; read it back with
`get()` and release it with `deinit()` before the isolate is destroyed. String
slices from `value.slice()` are valid only while the string value is alive.

**One thread per isolate.** An isolate must be used on the thread that created
it; `ant.InterruptHandle` is the one exception. `Isolate.init` returns a heap-allocated isolate whose address is stable;
every `Value` points back at it.
