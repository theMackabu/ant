const std = @import("std");
const ant = @import("ant");

const testing = std.testing;
const expect = testing.expect;
const expectEqual = testing.expectEqual;
const expectError = testing.expectError;
const expectEqualStrings = testing.expectEqualStrings;

fn create() !*ant.Isolate {
    return ant.Isolate.init(.{ .allocator = testing.allocator });
}

fn expectString(expected: []const u8, value: ant.Value) !void {
    try expectEqualStrings(expected, value.slice() orelse return error.NotAString);
}

fn expectNumber(expected: f64, value: ant.Value) !void {
    try expectEqual(expected, value.asNumber() orelse return error.NotANumber);
}

fn sleepMs(ms: u32) void {
    var request: std.c.timespec = .{ .sec = 0, .nsec = @as(c_long, ms) * std.time.ns_per_ms };
    _ = std.c.nanosleep(&request, null);
}

fn interruptAfterDelay(handle: ant.InterruptHandle, delivered: *bool) void {
    defer handle.deinit();
    sleepMs(30);
    delivered.* = handle.interrupt();
}

fn expectInterrupted(js: *ant.Isolate, source: []const u8) !void {
    js.clearInterrupt();

    var delivered = false;
    const watchdog = try std.Thread.spawn(.{}, interruptAfterDelay, .{ js.interruptHandle(), &delivered });
    const result = js.eval(source);
    watchdog.join();

    try expectError(error.JsException, result);
    try expect(delivered);
    try expect(js.exception().?.isInterrupt());
}

fn interruptUntilInert(handle: ant.InterruptHandle) void {
    defer handle.deinit();
    while (handle.interrupt()) {}
}

fn spin(call: *const ant.Call(bool)) ant.Value {
    if (call.js.eval("for (;;) {}")) |_| {} else |_| {
        call.data.* = call.js.exception().?.isInterrupt();
        call.js.clearException();
    }
    return call.js.number(1);
}

fn spinAndRethrow(call: *const ant.Call(void)) !ant.Value {
    return call.js.eval("for (;;) {}");
}

noinline fn churn(js: *ant.Isolate) !void {
    var scrub: [4096]u8 = undefined;
    @memset(&scrub, 0);
    std.mem.doNotOptimizeAway(&scrub);
    _ = try js.eval("for (let i = 0; i < 20000; i++) ({ junk: [i, 'x' + i] })");
    js.collectGarbage();
}

test "primitive values round-trip between Zig and JS" {
    const js = try create();
    defer js.deinit();

    try expectNumber(7, try js.eval("1 + 2 * 3"));
    try expectEqual(@as(?f64, null), js.undefined().asNumber());
    try expectEqual(@as(?f64, null), js.string("12").asNumber());
    try expectEqual(@as(f64, 12), try js.string("12").toNumber());

    const global = js.global();
    try global.set("fromZig", js.number(-0.5));
    try global.set("flag", js.boolean(true));
    try global.set("nothing", js.null());
    try global.set("text", js.string("h\xc3\xa9llo \xf0\x9f\x90\x9c"));

    try expect((try js.eval("fromZig === -0.5 && flag === true && nothing === null")).toBool());
    try expectNumber(8, try js.eval("text.length"));
    try expectString("h\xc3\xa9llo \xf0\x9f\x90\x9c", try js.eval("text"));
    try expectString("H\xc3\x89LLO", try js.eval("text.slice(0, 5).toUpperCase()"));

    try expectEqual(ant.Type.bigint, (try js.eval("10n")).typeOf());
    try expectEqual(ant.Type.symbol, (try js.eval("Symbol('s')")).typeOf());
    try expectEqual(ant.Type.function, (try js.eval("class A {}; A")).typeOf());
    try expectEqual(ant.Type.object, (try js.eval("new Map()")).typeOf());
    try expect(js.null().isNull() and js.undefined().isUndefined());
    try expect((try js.eval("[1, 2]")).isArray());
    try expect(!(try js.eval("({ length: 2 })")).isArray());
    try expect((try js.eval("new RangeError('x')")).isError());
    try expect((try js.eval("new Proxy({}, {})")).isProxy());
    try expect(!(try js.eval("({})")).isProxy());

    try expect(js.string("ab").strictEquals(try js.eval("'a' + 'b'")));
    try expect(!js.number(1).strictEquals(js.string("1")));
    try expect(!js.string("").toBool());
    try expectEqual(@as(?[]const u8, null), js.number(1).slice());
    try expectString("1,2,3", try (try js.eval("[1, [2, 3]]")).toString());
    try expect(ant.version().len != 0);
}

test "objects and arrays are readable and writable from Zig" {
    const js = try create();
    defer js.deinit();

    const object = js.object();
    try object.set("name", js.string("ant"));
    try object.set("count", js.number(3));
    try expectString("ant", try object.get("name"));
    try expect((try object.get("missing")).isUndefined());
    try expect((try object.get("toString")).isFunction());

    try expect(try object.has("count"));
    try expect(try object.delete("count"));
    try expect(!try object.has("count"));

    const symbol = try js.eval("Symbol.for('embed')");
    try object.setValue(symbol, js.number(9));
    try expectNumber(9, try object.getValue(symbol));
    try expectString("ant", try object.getValue(js.string("name")));
    try expect(try object.hasValue(symbol));
    try expectString("'quoted'", try js.string("quoted").inspect());
    try expectString("[ 1, 'two' ]", try (try js.eval("[1, 'two']")).inspect());

    const scratch = js.object();
    try scratch.setValue(symbol, js.number(1));
    try expect(try scratch.deleteValue(symbol));
    try expect(!try scratch.hasValue(symbol));

    try object.set("second", js.null());
    const keys = try object.keys();
    try expectEqual(@as(usize, 2), keys.len());
    try expectString("name", try keys.getIndex(0));
    try expectString("second", try keys.getIndex(1));

    const array = js.array();
    for (0..4) |index| array.push(js.number(@floatFromInt(index * 10)));
    try expectEqual(@as(usize, 4), array.len());
    try expectNumber(20, try array.getIndex(2));
    try expect((try array.getIndex(9)).isUndefined());
    try array.setIndex(5, js.number(50));
    try expectEqual(@as(usize, 6), array.len());

    try js.global().set("hostArray", array);
    try js.global().set("hostObject", object);
    try expectNumber(110, try js.eval("hostArray.reduce((a, b) => a + (b ?? 0), 0)"));
    try expectString("ant", try js.eval("hostObject[Symbol.for('embed')] === 9 ? hostObject.name : 'wrong'"));
    try expectEqual(@as(usize, 0), object.len());
}

test "thrown values surface as error.JsException with the value kept on the isolate" {
    const js = try create();
    defer js.deinit();

    try expectEqual(@as(?ant.Value, null), js.exception());

    try expectError(error.JsException, js.eval("let x = {"));
    const syntax = js.exception().?;
    try expect(syntax.isError());
    try expectString("SyntaxError", try syntax.get("name"));

    try expectError(error.JsException, js.eval("missing + 1"));
    try expectString("ReferenceError", try js.exception().?.get("name"));

    var buffer: [128]u8 = undefined;
    const message = js.exceptionMessage(&buffer).?;
    try expect(std.mem.startsWith(u8, message, "ReferenceError"));
    try expect(std.mem.indexOf(u8, message, "missing") != null);

    var tiny: [9]u8 = undefined;
    try expectEqualStrings("Reference", js.exceptionMessage(&tiny).?);

    const owned = (try js.exceptionMessageAlloc(testing.allocator)).?;
    defer testing.allocator.free(owned);
    try expectEqualStrings(message, owned);

    try expectError(error.JsException, js.eval("throw 42"));
    try expectNumber(42, js.exception().?);
    try expectEqualStrings("42", js.exceptionMessage(&buffer).?);

    try expectError(error.JsException, js.eval("throw { code: 'E_HOST' }"));
    try expectString("E_HOST", try js.exception().?.get("code"));

    const getter = try js.eval("({ get boom() { throw new Error('getter failed') } })");
    try expectError(error.JsException, getter.get("boom"));
    try expectString("getter failed", try js.exception().?.get("message"));

    const setter = try js.eval("({ set boom(v) { throw new TypeError('setter failed') } })");
    try expectError(error.JsException, setter.set("boom", js.null()));
    try expectString("TypeError", try js.exception().?.get("name"));

    try expectError(error.JsException, (try js.eval("Symbol()")).toNumber());
    try expectError(error.JsException, js.number(1).call(null, &.{}));
    try expectError(error.JsException, (try js.eval("(() => 1)")).construct(&.{}));
    try expect(js.exception().?.isError());

    const taken = js.takeException().?;
    try expect(taken.isError());
    try expectEqual(@as(?ant.Value, null), js.exception());
    try expectEqual(@as(?[]const u8, null), js.exceptionMessage(&buffer));

    try expectNumber(4, try js.eval("2 + 2"));
    try expectEqual(@as(?ant.Value, null), js.exception());

    const range = js.createError(.range, "out of range");
    try expectString("RangeError", try range.get("name"));
    try expectString("out of range", try range.get("message"));
}

test "a pending exception survives garbage collection" {
    const js = try create();
    defer js.deinit();

    try expectError(error.JsException, js.eval("throw { list: Array.from({ length: 32 }, (_, i) => 'entry-' + i) }"));
    for (0..3) |_| try churn(js);

    const list = try js.exception().?.get("list");
    try expectEqual(@as(usize, 32), list.len());
    try expectString("entry-31", try list.getIndex(31));
}

fn add(call: *const ant.Call(void)) !ant.Value {
    if (call.argCount() < 2) return call.js.throwError(.type, "add expects two numbers");
    const left = call.arg(0).asNumber() orelse return error.NotANumber;
    const right = call.arg(1).asNumber() orelse return error.NotANumber;
    return call.js.number(left + right);
}

fn readName(call: *const ant.Call(void)) !ant.Value {
    return call.this.get("name");
}

fn point(call: *const ant.Call(void)) !void {
    if (!call.isConstructCall()) return error.MustBeConstructed;
    try call.this.set("x", call.arg(0));
}

fn invoke(call: *const ant.Call(void)) !ant.Value {
    return call.arg(0).call(null, &.{call.js.string("from host")});
}

fn countArgs(call: *const ant.Call(void)) ant.Value {
    var buffer: [4]ant.Value = undefined;
    const seen = call.args(&buffer);
    var total: f64 = 0;
    for (seen) |value| total += value.asNumber() orelse 0;
    return call.js.number(total + @as(f64, @floatFromInt(call.argCount())) * 1000);
}

test "host functions return values, throw, and map Zig errors" {
    const js = try create();
    defer js.deinit();

    const global = js.global();
    const add_fn = try js.function("add", 2, add);
    try global.set("add", add_fn);
    try global.set("Point", try js.function("Point", 1, point));
    try global.set("invoke", try js.function("invoke", 1, invoke));
    try global.set("countArgs", try js.function("countArgs", 0, countArgs));

    try expectNumber(42, try js.eval("add(10, 32)"));
    try expectString("add:2", try js.eval("add.name + ':' + add.length"));
    try expectString(
        "TypeError:add expects two numbers",
        try js.eval("try { add(1) } catch (e) { e.constructor.name + ':' + e.message }"),
    );
    try expectString(
        "Error:NotANumber",
        try js.eval("try { add('a', 2) } catch (e) { e.constructor.name + ':' + e.message }"),
    );

    try expectNumber(13, try add_fn.call(null, &.{ js.number(6), js.number(7) }));
    try expectError(error.JsException, add_fn.call(null, &.{js.number(6)}));
    try expectString("add expects two numbers", try js.exception().?.get("message"));

    const receiver = try js.eval("({ name: 'receiver' })");
    try receiver.set("read", try js.function("read", 0, readName));
    try global.set("receiver", receiver);
    try expectString("receiver", try js.eval("receiver.read()"));

    try expectNumber(5, try js.eval("const p = new Point(5); p instanceof Point ? p.x : -1"));
    try expectString("MustBeConstructed", try js.eval("try { Point(1) } catch (e) { e.message }"));

    try expectString("got from host", try js.eval("invoke(text => 'got ' + text)"));
    try expectString(
        "true:inner",
        try js.eval(
            \\const original = new RangeError('inner');
            \\let seen;
            \\try { invoke(() => { throw original }) } catch (e) { seen = e }
            \\(seen === original) + ':' + seen.message
        ),
    );
    try expectEqual(@as(?ant.Value, null), js.exception());

    try expectNumber(0, try js.eval("countArgs()"));
    try expectNumber(6010, try js.eval("countArgs(1, 2, 3, 4, 5, 6)"));
}

test "calls from Zig pass this and many arguments" {
    const js = try create();
    defer js.deinit();

    const multiply = try js.eval("(function (a, b) { return a * b * (this?.scale ?? 1) })");
    const receiver = try js.eval("({ scale: 2 })");
    try expectNumber(42, try multiply.call(null, &.{ js.number(6), js.number(7) }));
    try expectNumber(84, try multiply.call(receiver, &.{ js.number(6), js.number(7) }));

    var many: [40]ant.Value = undefined;
    for (&many, 0..) |*slot, index| slot.* = js.number(@floatFromInt(index + 1));
    const sum = try js.eval("(function () { let total = 0; for (const n of arguments) total += n; return total + ':' + arguments.length })");
    try expectString("820:40", try sum.call(null, &many));

    const box = try (try js.eval("(class Box { constructor(v) { this.v = v } })")).construct(&.{js.number(6)});
    try expectNumber(6, try box.get("v"));

    const date = try (try js.eval("Date")).construct(&.{js.number(0)});
    try expectNumber(0, try (try date.get("getTime")).call(date, &.{}));
}

const Counter = struct {
    total: f64 = 0,
    calls: usize = 0,
    finalized: usize = 0,

    fn accumulate(call: *const ant.Call(Counter)) ant.Value {
        call.data.calls += 1;
        call.data.total += call.arg(0).asNumber() orelse 0;
        return call.js.number(call.data.total);
    }

    fn finalize(self: *Counter) void {
        self.finalized += 1;
    }
};

test "host function user data is typed and finalized when the isolate is destroyed" {
    var kept = Counter{};
    var dropped = Counter{};

    {
        const js = try create();
        defer js.deinit();

        try js.global().set("accumulate", try js.functionWithData("accumulate", 1, Counter.accumulate, &kept, Counter.finalize));
        try expectNumber(60, try js.eval("accumulate(10); accumulate(20); accumulate(30)"));
        try expectEqual(@as(usize, 3), kept.calls);
        try expectEqual(@as(f64, 60), kept.total);

        for (0..8) |_| try makeUnreachableFunction(js, &dropped);
        for (0..3) |_| try churn(js);

        try expect(dropped.finalized > 0);
        try expectEqual(@as(usize, 0), kept.finalized);
        try expectNumber(61, try js.eval("accumulate(1)"));
    }

    try expectEqual(@as(usize, 1), kept.finalized);
    try expectEqual(@as(usize, 8), dropped.finalized);
}

noinline fn makeUnreachableFunction(js: *ant.Isolate, counter: *Counter) !void {
    const made = try js.functionWithData("temporary", 0, Counter.accumulate, counter, Counter.finalize);
    try expect(made.isFunction());
}

const Resource = struct {
    id: u32,
    released: *usize,

    fn release(self: *Resource) void {
        self.released.* += 1;
    }
};

noinline fn persistResource(js: *ant.Isolate, resource: *Resource) !ant.Persistent {
    const holder = js.object();
    try holder.set("resource", try js.external(Resource, resource, Resource.release));
    try holder.set("list", try js.eval("Array.from({ length: 64 }, (_, i) => ({ i, text: 'item-' + i }))"));
    return holder.persist();
}

noinline fn dropResource(js: *ant.Isolate, resource: *Resource) !void {
    const made = try js.external(Resource, resource, Resource.release);
    try expectEqual(@as(u32, resource.id), made.externalData(Resource).?.id);
    try expectEqual(@as(?*u32, null), made.externalData(u32));
    try expectError(error.JsException, js.null().get("anything"));
}

test "Persistent keeps a graph alive across collections while unrooted values are reclaimed" {
    var kept_released: usize = 0;
    var dropped_released: usize = 0;
    var kept = Resource{ .id = 7, .released = &kept_released };
    var dropped = Resource{ .id = 9, .released = &dropped_released };

    {
        const js = try create();
        defer js.deinit();

        const handles = try testing.allocator.create([2]ant.Persistent);
        defer testing.allocator.destroy(handles);

        handles[0] = try persistResource(js, &kept);
        handles[1] = js.number(5).persist();
        try expect(handles[0].handle != 0);
        try expectEqual(@as(u32, 0), handles[1].handle);

        for (0..8) |_| try dropResource(js, &dropped);
        for (0..3) |_| try churn(js);

        try expect(dropped_released > 0);
        try expectEqual(@as(usize, 0), kept_released);

        const holder = handles[0].get();
        const list = try holder.get("list");
        try expectEqual(@as(usize, 64), list.len());
        try expectString("item-63", try (try list.getIndex(63)).get("text"));
        try expectEqual(@as(u32, 7), (try holder.get("resource")).externalData(Resource).?.id);
        try expectEqual(@as(?*Resource, null), holder.externalData(Resource));
        try expectNumber(5, handles[1].get());

        handles[0].deinit();
        handles[1].deinit();
        try expect(handles[0].get().isUndefined());
    }

    try expectEqual(@as(usize, 1), kept_released);
    try expectEqual(@as(usize, 8), dropped_released);
}

test "promises settle through microtasks, await, timers, and polling" {
    const js = try create();
    defer js.deinit();

    const promise = js.promise();
    try expect(promise.isPromise());
    try expect(promise.promiseState() == .pending);
    try expect(js.null().promiseState() == .invalid);

    try js.global().set("hostPromise", promise);
    _ = try js.eval("globalThis.seen = []; hostPromise.then(v => seen.push(v))");
    promise.resolve(js.string("resolved"));
    try expectString("", try js.eval("seen.join()"));
    js.runMicrotasks();
    try expectString("resolved", try js.eval("seen.join()"));
    try expectString("resolved", promise.promiseState().fulfilled);

    const rejected = js.promise();
    rejected.reject(js.number(7));
    try expectError(error.JsException, js.await(rejected));
    try expectNumber(7, js.exception().?);
    try expectNumber(7, rejected.promiseState().rejected);

    try expectNumber(5, try js.await(js.number(5)));
    try expectString("later", try js.await(try js.eval("new Promise(resolve => setTimeout(() => resolve('later'), 10))")));

    try expectError(error.JsException, js.await(try js.eval("(async () => { await null; throw new Error('async failure') })()")));
    try expectString("async failure", try js.exception().?.get("message"));

    _ = try js.eval(
        \\globalThis.order = [];
        \\setTimeout(() => order.push('b'), 20);
        \\setTimeout(() => order.push('a'), 5);
        \\queueMicrotask(() => order.push('micro'));
        \\order.push('sync');
    );
    js.runLoop();
    try expectString("sync,micro,a,b", try js.eval("order.join()"));

    _ = try js.eval("globalThis.polled = false; setTimeout(() => { polled = true }, 5)");
    var turns: usize = 0;
    while (js.poll()) {
        turns += 1;
        try expect(turns < 100_000_000);
    }
    try expect((try js.eval("polled")).toBool());
}

test "modules keep state, see registered host modules, and report failures" {
    const js = try create();
    defer js.deinit();

    const counter = try js.evalModule("embed/counter.mjs",
        \\let counter = 0;
        \\export function increment() { return ++counter }
        \\export const label = 'module';
        \\export function where() { return import.meta.url }
    );
    try expectString("module", try counter.get("label"));

    const increment = try counter.get("increment");
    for (0..2) |_| _ = try increment.call(null, &.{});
    try expectNumber(3, try increment.call(null, &.{}));

    const where = try (try counter.get("where")).call(null, &.{});
    try expect(std.mem.indexOf(u8, where.slice().?, "embed/counter.mjs") != null);

    try expectError(error.JsException, js.evalModule("embed/broken.mjs", "export const = 1"));
    try expect(js.exception().?.isError());

    const library = "export const answer = 42; export default 'host library';";
    try js.registerModule("host:library", library);
    try expectError(error.ModuleRegistrationFailed, js.registerModule("host:library", library));

    const consumer = try js.evalModule(
        "embed/consumer.mjs",
        "import text, { answer } from 'host:library'; export const seen = text + ':' + answer;",
    );
    try expectString("host library:42", try consumer.get("seen"));

    try expectNumber(42, try (try js.import("host:library")).get("answer"));
    try expect((try (try js.import("node:path")).get("join")).isFunction());
    try expectError(error.JsException, js.import("host:missing"));
}

const Sandbox = struct {
    resolved: usize = 0,
    loaded: usize = 0,
    last_referrer: [64]u8 = undefined,
    last_referrer_len: usize = 0,

    pub fn resolve(self: *Sandbox, js: *ant.Isolate, specifier: []const u8, referrer: []const u8) !?ant.Value {
        self.resolved += 1;
        self.last_referrer_len = @min(referrer.len, self.last_referrer.len);
        @memcpy(self.last_referrer[0..self.last_referrer_len], referrer[0..self.last_referrer_len]);

        if (std.mem.eql(u8, specifier, "./math")) return js.string("app:math");
        if (std.mem.eql(u8, specifier, "host:config")) return js.string("app:config");
        if (std.mem.eql(u8, specifier, "host:broken")) return js.string("app:broken");
        if (std.mem.eql(u8, specifier, "host:denied")) return js.throwError(.generic, "denied by host");
        if (std.mem.eql(u8, specifier, "host:failing")) return error.ResolverFailed;
        return null;
    }

    pub fn load(self: *Sandbox, js: *ant.Isolate, key: []const u8) !ant.Value {
        self.loaded += 1;

        if (std.mem.eql(u8, key, "app:math")) return js.string("export const square = x => x * x;");
        if (std.mem.eql(u8, key, "app:config")) {
            const config = js.object();
            try config.set("limit", js.number(3));
            return config;
        }
        return error.UnknownModuleKey;
    }
};

test "a web isolate has the web globals and no host access" {
    const js = try ant.Isolate.init(.{ .web = true, .allocator = testing.allocator });
    defer js.deinit();

    const probe = "[typeof ReadableStream, typeof URL, typeof crypto.subtle, typeof process].join()";
    try expectString("function,function,object,undefined", try js.eval(probe));
    try expectError(error.JsException, js.evalModule("sandbox/untrusted.mjs", "import fs from 'node:fs';"));

    const bare = try ant.Isolate.init(.{ .bare = true, .allocator = testing.allocator });
    defer bare.deinit();
    try expectString("undefined", try bare.eval("typeof ReadableStream"));
}

test "a bare isolate only sees modules served by the host loader" {
    const js = try ant.Isolate.init(.{ .bare = true, .allocator = testing.allocator });
    defer js.deinit();

    try expectNumber(6, try js.eval("[1, 2, 3].map(x => x * 2).at(-1)"));
    try expectString("undefined", try js.eval("typeof process"));

    const untrusted = "import fs from 'node:fs'; export const leaked = fs.readFileSync('/etc/passwd', 'utf8');";
    try expectError(error.JsException, js.evalModule("sandbox/untrusted.mjs", untrusted));
    try expect(js.exception().?.isError());

    var sandbox = Sandbox{};
    js.setModuleLoader(Sandbox, &sandbox);

    const main = try js.evalModule("sandbox/main.mjs",
        \\import { square } from './math';
        \\import config from 'host:config';
        \\export const area = square(config.limit);
    );
    try expectNumber(9, try main.get("area"));
    try expectEqual(@as(usize, 2), sandbox.resolved);
    try expectEqual(@as(usize, 2), sandbox.loaded);
    try expect(std.mem.indexOf(u8, sandbox.last_referrer[0..sandbox.last_referrer_len], "sandbox/main.mjs") != null);

    try expectError(error.JsException, js.evalModule("sandbox/denied.mjs", "import 'host:denied';"));
    try expectString("denied by host", try js.exception().?.get("message"));

    try expectError(error.JsException, js.evalModule("sandbox/failing.mjs", "import 'host:failing';"));
    try expectString("ResolverFailed", try js.exception().?.get("message"));

    try expectError(error.JsException, js.evalModule("sandbox/broken.mjs", "import 'host:broken';"));
    try expectString("UnknownModuleKey", try js.exception().?.get("message"));

    try expectError(error.JsException, js.evalModule("sandbox/missing.mjs", "import 'node:fs';"));
    try expect(js.exception().?.isError());
}

const Uncaught = struct {
    calls: usize = 0,
    promise: bool = false,
    message: [32]u8 = undefined,
    message_len: usize = 0,

    pub fn uncaught(self: *Uncaught, js: *ant.Isolate, promise: ?ant.Value, reason: ant.Value) void {
        const message = reason.get("message") catch return;
        const text = message.slice() orelse return;
        const answer = js.eval("20 + 1") catch return;
        if (answer.asNumber() != 21) return;

        self.calls += 1;
        self.promise = if (promise) |value| value.isPromise() else false;
        self.message_len = @min(text.len, self.message.len);
        @memcpy(self.message[0..self.message_len], text[0..self.message_len]);
    }
};

test "uncaught errors reach the host handler" {
    const js = try create();
    defer js.deinit();

    var seen = Uncaught{};
    js.setUncaughtHandler(Uncaught, &seen);

    _ = try js.eval("Promise.reject(new Error('oopsie')); 0");
    js.runLoop();
    try expectEqual(@as(usize, 1), seen.calls);
    try expect(seen.promise);
    try expectEqualStrings("oopsie", seen.message[0..seen.message_len]);

    _ = try js.eval("Promise.reject(new Error('caught')).catch(() => {}); 0");
    js.runLoop();
    try expectEqual(@as(usize, 1), seen.calls);

    _ = try js.eval("setTimeout(() => { throw new Error('later') }, 0); 0");
    js.runLoop();
    try expectEqual(@as(usize, 2), seen.calls);
    try expect(!seen.promise);
    try expectEqualStrings("later", seen.message[0..seen.message_len]);

    js.clearUncaughtHandler();
    _ = try js.eval("Promise.reject(new Error('expected on stderr')); 0");
    js.runLoop();
    try expectEqual(@as(usize, 2), seen.calls);
    try expectNumber(8, try js.eval("4 + 4"));
}

test "process arguments given at creation reach the script" {
    const js = try ant.Isolate.init(.{ .allocator = testing.allocator, .args = &.{ "host-app", "--mode", "embedded" } });
    defer js.deinit();

    try expect((try js.eval("process.argv.includes('--mode') && process.argv.includes('embedded')")).toBool());
}

test "an interrupt from another thread stops a running script" {
    const js = try ant.Isolate.init(.{ .interruptible = true, .allocator = testing.allocator });
    defer js.deinit();

    try expectInterrupted(js, "while (true) {}");
    try expectString("Script execution interrupted", try js.exception().?.get("message"));
    try expect(!js.exception().?.isHeapLimit());
    try expectNumber(2, try js.eval("1 + 1"));

    try expectInterrupted(js, "for (;;) { try { for (;;) {} } catch {} finally { globalThis.ranFinally = true } }");
    try expectInterrupted(js, "function step(i) { return i + 1 } let total = 0; for (;;) total = step(total);");
    try expectNumber(3, try js.eval("[1, 2, 3].length"));

    try expect(!(try js.eval("new Error('plain')")).isInterrupt());
    try expectError(error.JsException, js.eval("throw new Error('plain')"));
    try expect(!js.exception().?.isInterrupt());
}

test "an interrupt passes through host functions and microtasks" {
    const js = try ant.Isolate.init(.{ .interruptible = true, .allocator = testing.allocator });
    defer js.deinit();

    var inner = false;
    try js.global().set("spin", try js.functionWithData("spin", 0, spin, &inner, null));
    try expectInterrupted(js, "spin(); globalThis.afterSpin = true");
    try expect(inner);
    try expect((try js.eval("globalThis.afterSpin")).isUndefined());

    try js.global().set("rethrow", try js.function("rethrow", 0, spinAndRethrow));
    try expectInterrupted(js, "try { rethrow() } catch {} globalThis.afterRethrow = true");
    try expect((try js.eval("globalThis.afterRethrow")).isUndefined());

    _ = try js.eval("Promise.resolve().then(() => { for (;;) {} }); 0");
    var delivered = false;
    const watchdog = try std.Thread.spawn(.{}, interruptAfterDelay, .{ js.interruptHandle(), &delivered });
    js.runMicrotasks();
    watchdog.join();
    try expect(delivered);
    try expectNumber(4, try js.eval("2 + 2"));
}

test "a pending interrupt stops the next script unless it is cleared" {
    const js = try ant.Isolate.init(.{ .interruptible = true, .allocator = testing.allocator });
    defer js.deinit();

    const handle = js.interruptHandle();
    defer handle.deinit();

    try expect(handle.interrupt());
    try expectError(error.JsException, js.eval("for (;;) {}"));
    try expect(js.exception().?.isInterrupt());
    try expectNumber(3, try js.eval("1 + 2"));

    try expect(handle.interrupt());
    js.clearInterrupt();
    try expectNumber(499500, try js.eval("let n = 0; for (let i = 0; i < 1000; i++) n += i; n"));
}

test "an interrupt does nothing on an isolate created without the option" {
    const js = try create();
    defer js.deinit();

    const handle = js.interruptHandle();
    defer handle.deinit();

    try expect(handle.interrupt());
    try expectNumber(45, try js.eval("let n = 0; for (let i = 0; i < 10; i++) n += i; n"));
    js.clearInterrupt();
}

test "a bare isolate can be interruptible" {
    const js = try ant.Isolate.init(.{ .bare = true, .interruptible = true, .allocator = testing.allocator });
    defer js.deinit();

    try expectString("undefined", try js.eval("typeof process"));
    try expectInterrupted(js, "for (;;) {}");
    try expectNumber(42, try js.eval("6 * 7"));
}

test "a heap limit stops a script that outgrows it" {
    const js = try ant.Isolate.init(.{ .heap_limit = 64 << 20, .allocator = testing.allocator });
    defer js.deinit();

    try expectError(error.JsException, js.eval("(() => { const keep = []; for (;;) keep.push(new Array(1024).fill(0)) })()"));
    try expect(js.exception().?.isInterrupt());
    try expect(js.exception().?.isHeapLimit());
    try expectString("ERR_HEAP_LIMIT_EXCEEDED", try js.exception().?.get("code"));
    try expectNumber(2, try js.eval("1 + 1"));

    try expectError(
        error.JsException,
        js.eval("(() => { const keep = []; try { for (;;) keep.push([keep.length]) } catch { globalThis.caught = true } })()"),
    );
    try expect(js.exception().?.isHeapLimit());
    try expect((try js.eval("globalThis.caught")).isUndefined());
    try expectNumber(2, try js.eval("1 + 1"));

    try expectError(error.JsException, js.eval("throw new Error('plain')"));
    try expect(!js.exception().?.isHeapLimit());
}

test "an interrupt handle is inert after its isolate is destroyed" {
    const js = try ant.Isolate.init(.{ .interruptible = true, .allocator = testing.allocator });

    const handle = js.interruptHandle();
    defer handle.deinit();
    try expect(handle.isAlive());

    const hammer = try std.Thread.spawn(.{}, interruptUntilInert, .{handle.clone()});
    sleepMs(10);
    js.deinit();
    hammer.join();

    try expect(!handle.isAlive());
    try expect(!handle.interrupt());

    const next = try ant.Isolate.init(.{ .interruptible = true, .allocator = testing.allocator });
    defer next.deinit();
    try expect(!handle.interrupt());
    try expectNumber(45, try next.eval("let n = 0; for (let i = 0; i < 10; i++) n += i; n"));
}
