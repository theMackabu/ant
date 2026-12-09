# Ant for Zig

Zig bindings for embedding the Ant JavaScript runtime. The package links the
prebuilt `libant` dist and wraps its C ABI (`ant/embed.h`) in an idiomatic API.
Requires Zig 0.16.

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

### C++ runtime

libant contains C++ code. `-Dant-cxx` selects the runtime:

- `auto` (default): on a native macOS build, link the SDK's `libc++`; everywhere
  else use Zig's bundled libc++ (`linkLibCpp`).
- `bundled`: always use Zig's bundled libc++.
- `system`: always link the Apple SDK's `libc++`.

The native macOS default exists because Zig 0.16 cannot compile its bundled
libc++ against recent macOS SDK headers.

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

## Rules

**`Value` is stack-only.** The collector scans the native stack conservatively,
so a `Value` in a local variable or a parameter is safe. A `Value` stored on the
heap (an `ArrayList`, an allocated struct, a global) is invisible to the
collector and may be freed under you. For anything that outlives the current
call stack, use `value.persist()` and keep the `Persistent`; read it back with
`get()` and release it with `deinit()` before the isolate is destroyed. String
slices from `value.slice()` are valid only while the string value is alive.

**One thread per isolate.** An isolate must be used on the thread that created
it. `Isolate.init` returns a heap-allocated isolate whose address is stable;
every `Value` points back at it.
