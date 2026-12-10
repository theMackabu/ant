const std = @import("std");
const ant = @import("ant");

extern "c" fn fflush(stream: ?*anyopaque) c_int;

fn print(comptime format: []const u8, args: anytype) void {
    var buffer: [1024]u8 = undefined;
    var rest: []const u8 = std.fmt.bufPrint(&buffer, format, args) catch buffer[0..];
    while (rest.len != 0) {
        const written = std.c.write(1, rest.ptr, rest.len);
        if (written <= 0) return;
        rest = rest[@intCast(written)..];
    }
}

fn header(index: usize, title: []const u8) void {
    print("\n== {d}. {s} ==\n", .{ index, title });
}

fn text(value: ant.Value) ![]const u8 {
    return (try value.toString()).slice() orelse error.NotAString;
}

fn num(value: ant.Value) !f64 {
    return value.asNumber() orelse error.NotANumber;
}

fn basicEval() !void {
    header(1, "Basic evaluation");

    const js = try ant.Isolate.init(.{});
    defer js.deinit();

    print("  engine version: {s}\n", .{ant.version()});
    print("  1 + 2 * 3 = {d}\n", .{try num(try js.eval("1 + 2 * 3"))});
    print("  template: {s}\n", .{try text(try js.eval("`${'ant'.toUpperCase()} has ${[1, 2, 3].length} parts`"))});
}

fn add(call: *const ant.Call(void)) !ant.Value {
    const left = call.arg(0).asNumber() orelse return call.js.throwError(.type, "add() expects two numbers");
    const right = call.arg(1).asNumber() orelse return call.js.throwError(.type, "add() expects two numbers");
    return call.js.number(left + right);
}

fn greet(call: *const ant.Call(void)) !ant.Value {
    const name = call.arg(0).slice() orelse return error.GreetExpectsAString;
    var buffer: [256]u8 = undefined;
    return call.js.string(try std.fmt.bufPrint(&buffer, "Hello, {s}!", .{name}));
}

fn createPoint(call: *const ant.Call(void)) !ant.Value {
    const made = call.js.object();
    try made.set("x", call.arg(0));
    try made.set("y", call.arg(1));
    return made;
}

const Logger = struct {
    lines: usize = 0,
    closed: bool = false,

    fn log(call: *const ant.Call(Logger)) !void {
        call.data.lines += 1;
        print("  [js #{d}] {s}\n", .{ call.data.lines, try text(call.arg(0)) });
    }

    fn close(self: *Logger) void {
        self.closed = true;
    }
};

fn hostFunctions() !void {
    header(2, "Host functions");

    var logger = Logger{};
    {
        const js = try ant.Isolate.init(.{});
        defer js.deinit();

        const global = js.global();
        try global.set("add", try js.function("add", 2, add));
        try global.set("greet", try js.function("greet", 1, greet));
        try global.set("createPoint", try js.function("createPoint", 2, createPoint));
        try global.set("log", try js.functionWithData("log", 1, Logger.log, &logger, Logger.close));

        print("  add(10, 32) = {d}\n", .{try num(try js.eval("add(10, 32)"))});
        print("  greet('World') = {s}\n", .{try text(try js.eval("greet('World')"))});
        print("  distance squared = {d}\n", .{try num(try js.eval("const p = createPoint(3, 4); p.x * p.x + p.y * p.y"))});

        _ = try js.eval("log('logging through typed user data'); log(`sum is ${add(1, 2)}`)");
        if (logger.lines != 2) return error.UnexpectedLogCount;
    }

    print("  finalizer ran when the isolate was destroyed: {}\n", .{logger.closed});
    if (!logger.closed) return error.FinalizerDidNotRun;
}

fn objectsAndArrays() !void {
    header(3, "Objects and arrays");

    const js = try ant.Isolate.init(.{});
    defer js.deinit();

    const config = js.object();
    try config.set("debug", js.boolean(true));
    try config.set("version", js.number(1.5));
    try config.set("name", js.string("MyApp"));
    try js.global().set("config", config);

    const numbers = js.array();
    for ([_]f64{ 10, 20, 30 }) |value| numbers.push(js.number(value));
    try js.global().set("numbers", numbers);

    const summary = try js.eval("config.name + ' v' + config.version + ' - sum: ' + numbers.reduce((a, b) => a + b, 0)");
    print("  {s}\n", .{try text(summary)});

    const person = try js.eval("({ name: 'Alice', age: 30, city: 'NYC' })");
    const keys = try person.keys();
    for (0..keys.len()) |index| {
        const key = try keys.getIndex(@intCast(index));
        print("  person.{s} = {s}\n", .{ try text(key), try text(try person.getValue(key)) });
    }

    try console(js, "console.log('  console.log sees host objects:', config, numbers)");
}

fn console(js: *ant.Isolate, source: []const u8) !void {
    _ = try js.eval(source);
    _ = fflush(null);
}

fn errorHandling() !void {
    header(4, "Error handling");

    const js = try ant.Isolate.init(.{});
    defer js.deinit();
    try js.global().set("add", try js.function("add", 2, add));
    try js.global().set("greet", try js.function("greet", 1, greet));

    const cases = [_]struct { label: []const u8, source: []const u8 }{
        .{ .label = "syntax error", .source = "let x = {" },
        .{ .label = "reference error", .source = "undefinedVariable + 1" },
        .{ .label = "host TypeError", .source = "add('not', 'numbers')" },
        .{ .label = "Zig error", .source = "greet(42)" },
        .{ .label = "thrown number", .source = "throw 42" },
    };

    var buffer: [256]u8 = undefined;
    for (cases) |case| {
        if (js.eval(case.source)) |_| {
            return error.ExpectedAnException;
        } else |err| switch (err) {
            error.JsException => print("  {s}: {s}\n", .{ case.label, js.exceptionMessage(&buffer).? }),
        }
        js.clearException();
    }

    print("  the isolate still works: 2 + 2 = {d}\n", .{try num(try js.eval("2 + 2"))});
}

fn callingJs() !void {
    header(5, "Calling JavaScript from Zig");

    const js = try ant.Isolate.init(.{});
    defer js.deinit();

    const module = try js.evalModule("example/functions.mjs",
        \\export function multiply(a, b) { return a * b }
        \\export function formatName(first, last) { return last + ', ' + first }
        \\export class Stack {
        \\  items = [];
        \\  push(item) { this.items.push(item); return this.items.length }
        \\}
    );

    const product = try (try module.get("multiply")).call(null, &.{ js.number(6), js.number(7) });
    print("  multiply(6, 7) = {d}\n", .{try num(product)});

    const formatted = try (try module.get("formatName")).call(null, &.{ js.string("John"), js.string("Doe") });
    print("  formatName('John', 'Doe') = {s}\n", .{try text(formatted)});

    const stack = try (try module.get("Stack")).construct(&.{});
    const push = try stack.get("push");
    _ = try push.call(stack, &.{js.string("a")});
    const depth = try push.call(stack, &.{js.string("b")});
    print("  new Stack() after two pushes holds {d} items\n", .{try num(depth)});
}

const Session = struct {
    increment: ant.Persistent,
    count: ant.Persistent,

    fn open(js: *ant.Isolate) !Session {
        const module = try js.evalModule("example/session.mjs",
            \\let counter = 0;
            \\export function increment() { return ++counter }
            \\export function getCount() { return counter }
        );
        return .{
            .increment = (try module.get("increment")).persist(),
            .count = (try module.get("getCount")).persist(),
        };
    }

    fn close(self: *Session) void {
        self.increment.deinit();
        self.count.deinit();
    }
};

fn statefulModule(allocator: std.mem.Allocator) !void {
    header(6, "Module state held through Persistent handles");

    const js = try ant.Isolate.init(.{});
    defer js.deinit();

    const session = try allocator.create(Session);
    defer allocator.destroy(session);
    session.* = try Session.open(js);
    defer session.close();

    _ = try js.eval("for (let i = 0; i < 50000; i++) ({ garbage: [i, 'x' + i] })");
    js.collectGarbage();

    for (0..3) |_| _ = try session.increment.get().call(null, &.{});
    const count = try num(try session.count.get().call(null, &.{}));
    print("  count after three increments and a collection: {d}\n", .{count});
    if (count != 3) return error.UnexpectedCount;
}

fn asyncAndTimers() !void {
    header(7, "Promises, timers, and the event loop");

    const js = try ant.Isolate.init(.{});
    defer js.deinit();

    const module = try js.evalModule("example/async.mjs",
        \\export const results = [];
        \\setTimeout(() => results.push('timer 1 (50ms)'), 50);
        \\setTimeout(() => results.push('timer 2 (10ms)'), 10);
        \\Promise.resolve('promise').then(v => results.push(v));
        \\queueMicrotask(() => results.push('microtask'));
        \\results.push('sync');
    );

    js.runLoop();

    const results = try module.get("results");
    for (0..results.len()) |index| {
        print("  {d}. {s}\n", .{ index + 1, try text(try results.getIndex(@intCast(index))) });
    }
    if (results.len() != 5) return error.UnexpectedResultCount;

    const delayed = try js.eval("new Promise(resolve => setTimeout(() => resolve('resolved after 20ms'), 20))");
    print("  await: {s}\n", .{try text(try js.await(delayed))});

    const deferred = js.promise();
    try js.global().set("hostWork", deferred);
    const chained = try js.eval("hostWork.then(value => `JS received ${value} from Zig`)");
    deferred.resolve(js.number(99));
    print("  host-resolved promise: {s}\n", .{try text(try js.await(chained))});

    const failing = try js.eval("(async () => { await null; throw new RangeError('async failure') })()");
    if (js.await(failing)) |_| {
        return error.ExpectedARejection;
    } else |_| {
        var buffer: [128]u8 = undefined;
        print("  rejected await: {s}\n", .{js.exceptionMessage(&buffer).?});
    }
}

const Sandbox = struct {
    served: usize = 0,

    pub fn resolve(_: *Sandbox, js: *ant.Isolate, specifier: []const u8, referrer: []const u8) !?ant.Value {
        print("  resolve: '{s}' from {s}\n", .{ specifier, referrer });

        if (std.mem.eql(u8, specifier, "./math")) return js.string("app:math");
        if (std.mem.eql(u8, specifier, "node:fs")) return js.string("app:fs");
        if (std.mem.eql(u8, specifier, "host:config")) return js.string("app:config");
        return null;
    }

    pub fn load(self: *Sandbox, js: *ant.Isolate, key: []const u8) !ant.Value {
        print("  load:    {s}\n", .{key});
        self.served += 1;

        if (std.mem.eql(u8, key, "app:math")) return js.string("export const square = x => x * x;");
        if (std.mem.eql(u8, key, "app:fs")) {
            return js.string("export function readFileSync() { throw new Error('no filesystem in the sandbox') }");
        }
        if (std.mem.eql(u8, key, "app:config")) {
            const config = js.object();
            try config.set("tenant", js.string("acme"));
            try config.set("limit", js.number(3));
            return config;
        }
        return error.UnknownModule;
    }
};

fn sandboxedModules() !void {
    header(8, "Sandboxed bare isolate with a host module loader");

    const js = try ant.Isolate.init(.{ .bare = true });
    defer js.deinit();

    var buffer: [256]u8 = undefined;
    const untrusted = "import fs from 'node:fs'; export const leaked = fs.readFileSync('/etc/passwd', 'utf8');";
    if (js.evalModule("sandbox/untrusted.mjs", untrusted)) |_| {
        return error.SandboxLeaked;
    } else |_| {
        print("  without a loader: {s}\n\n", .{js.exceptionMessage(&buffer).?});
    }

    var sandbox = Sandbox{};
    js.setModuleLoader(Sandbox, &sandbox);

    const main_module = try js.evalModule("sandbox/main.mjs",
        \\import { square } from './math';
        \\import config from 'host:config';
        \\import { readFileSync } from 'node:fs';
        \\export const area = square(config.limit);
        \\export const tenant = config.tenant;
        \\export let fsError;
        \\try { readFileSync('/etc/passwd') } catch (e) { fsError = e.message }
        \\export let missing = 'pending';
        \\import('node:child_process').then(() => { missing = 'loaded' }, e => { missing = 'rejected: ' + e.message });
    );
    js.runMicrotasks();

    print("\n  area:        {d}\n", .{try num(try main_module.get("area"))});
    print("  tenant:      {s}\n", .{try text(try main_module.get("tenant"))});
    print("  node:fs:     {s}\n", .{try text(try main_module.get("fsError"))});
    print("  unresolved:  {s}\n", .{try text(try main_module.get("missing"))});

    if (try num(try main_module.get("area")) != 9) return error.UnexpectedArea;
    if (sandbox.served != 3) return error.UnexpectedLoadCount;
}

fn interruptLater(handle: ant.InterruptHandle) void {
    defer handle.deinit();
    var delay: std.c.timespec = .{ .sec = 0, .nsec = 50 * std.time.ns_per_ms };
    _ = std.c.nanosleep(&delay, null);
    _ = handle.interrupt();
}

fn stoppingAScript() !void {
    header(9, "Stopping a script");

    const js = try ant.Isolate.init(.{ .interruptible = true });
    defer js.deinit();

    js.clearInterrupt();
    const watchdog = try std.Thread.spawn(.{}, interruptLater, .{js.interruptHandle()});
    const result = js.eval("globalThis.spins = 0; for (;;) spins++");
    watchdog.join();

    if (result) |_| return error.ScriptWasNotStopped else |_| {}
    const stopped = js.exception().?.isInterrupt();

    var buffer: [256]u8 = undefined;
    print("  stopped:      {s}\n", .{js.exceptionMessage(&buffer).?});
    print("  interrupt:    {}\n", .{stopped});
    print("  still alive:  {}\n", .{(try js.eval("spins > 0")).toBool()});

    if (!stopped) return error.ScriptWasNotStopped;
}

fn run(allocator: std.mem.Allocator) !void {
    try basicEval();
    try hostFunctions();
    try objectsAndArrays();
    try errorHandling();
    try callingJs();
    try statefulModule(allocator);
    try asyncAndTimers();
    try sandboxedModules();
    try stoppingAScript();
}

pub fn main() u8 {
    print("Ant JavaScript engine - Zig embedding example\n", .{});

    run(std.heap.c_allocator) catch |err| {
        print("\nexample failed: {s}\n", .{@errorName(err)});
        return 1;
    };

    print("\nall examples completed\n", .{});
    return 0;
}
