const std = @import("std");

pub const c = @import("c.zig");

pub const Error = error{JsException};
pub const InitError = error{ OutOfMemory, IsolateCreateFailed };
pub const Type = c.Type;
pub const ErrorKind = c.ErrorKind;

pub const Options = struct {
    bare: bool = false,
    web: bool = false,
    interruptible: bool = false,
    args: []const []const u8 = &.{},
    stack_base: ?*anyopaque = null,
    stack_limit: usize = 0,
    heap_limit: usize = 0,
    allocator: std.mem.Allocator = std.heap.c_allocator,
};

pub const PromiseState = union(enum) {
    invalid,
    pending,
    fulfilled: Value,
    rejected: Value,
};

pub fn version() []const u8 {
    return std.mem.span(c.Ant_Embed_Version());
}

fn externalTag(comptime T: type) *const anyopaque {
    const Tag = struct {
        const Owner = T;
        var byte: u8 = 0;
    };
    return &Tag.byte;
}

pub const Isolate = struct {
    ptr: *c.Isolate,
    allocator: std.mem.Allocator,
    pending: ?Pending = null,
    loader_data: ?*anyopaque = null,
    uncaught_data: ?*anyopaque = null,
    argv: []?[*:0]u8 = &.{},
    interrupt_target: *InterruptHandle.Target,

    const Pending = struct {
        raw: u64,
        handle: c.Handle,
    };

    pub const version = root_version;

    pub fn init(options: Options) InitError!*Isolate {
        const allocator = options.allocator;
        const self = try allocator.create(Isolate);
        errdefer allocator.destroy(self);

        const argv = try copyArgs(allocator, options.args);
        errdefer freeArgs(allocator, argv);

        const target = try InterruptHandle.Target.create(allocator);
        errdefer target.unref();

        var flags: u32 = 0;
        if (options.bare) flags |= c.flag_bare;
        if (options.web) flags |= c.flag_web;
        if (options.interruptible) flags |= c.flag_interruptible;

        const raw_options: c.Options = .{
            .flags = flags,
            .argc = @intCast(options.args.len),
            .argv = if (options.args.len == 0) null else argv.ptr,
            .stack_base = options.stack_base,
            .stack_limit = options.stack_limit,
            .heap_limit = options.heap_limit,
        };

        const ptr = c.Ant_Embed_Create(&raw_options) orelse return error.IsolateCreateFailed;
        target.attach(ptr);
        self.* = .{ .ptr = ptr, .allocator = allocator, .argv = argv, .interrupt_target = target };
        return self;
    }

    pub fn deinit(self: *Isolate) void {
        const allocator = self.allocator;
        self.clearException();
        self.interrupt_target.attach(null);
        c.Ant_Embed_Destroy(self.ptr);
        self.interrupt_target.unref();
        freeArgs(allocator, self.argv);
        allocator.destroy(self);
    }

    pub fn setStackBase(self: *Isolate, stack_base: ?*anyopaque) void {
        c.Ant_Embed_SetStackBase(self.ptr, stack_base);
    }

    pub fn collectGarbage(self: *Isolate) void {
        c.Ant_Embed_CollectGarbage(self.ptr);
    }

    pub fn interruptHandle(self: *Isolate) InterruptHandle {
        return .{ .target = self.interrupt_target.ref() };
    }

    pub fn clearInterrupt(self: *Isolate) void {
        c.Ant_Embed_ClearInterrupt(self.ptr);
    }

    pub fn eval(self: *Isolate, source: []const u8) Error!Value {
        var out = c.Ant_Embed_Undefined();
        if (!c.Ant_Embed_Eval(self.ptr, source.ptr, source.len, &out)) return self.fail(out);
        return self.wrap(out);
    }

    pub fn evalModule(self: *Isolate, name: []const u8, source: []const u8) Error!Value {
        var out = c.Ant_Embed_Undefined();
        if (!c.Ant_Embed_EvalModule(self.ptr, name.ptr, name.len, source.ptr, source.len, &out)) return self.fail(out);
        return self.wrap(out);
    }

    pub fn import(self: *Isolate, specifier: []const u8) Error!Value {
        var out = c.Ant_Embed_Undefined();
        if (!c.Ant_Embed_Import(self.ptr, specifier.ptr, specifier.len, &out)) return self.fail(out);
        return self.wrap(out);
    }

    pub fn registerModule(self: *Isolate, specifier: []const u8, source: []const u8) error{ModuleRegistrationFailed}!void {
        if (!c.Ant_Embed_RegisterModule(self.ptr, specifier.ptr, specifier.len, source.ptr, source.len)) return error.ModuleRegistrationFailed;
    }

    pub fn setModuleLoader(self: *Isolate, comptime Loader: type, loader: *Loader) void {
        const Bridge = struct {
            fn resolve(_: *c.Isolate, specifier: [*:0]const u8, referrer: ?[*:0]const u8, data: ?*anyopaque, result: *u64) callconv(.c) bool {
                const js: *Isolate = @ptrCast(@alignCast(data.?));
                const state: *Loader = @ptrCast(@alignCast(js.loader_data.?));
                const from: []const u8 = if (referrer) |text| std.mem.span(text) else "";
                const found: ?Value = Loader.resolve(state, js, std.mem.span(specifier), from) catch |err| {
                    result.* = js.thrownFor(err);
                    return false;
                };
                result.* = if (found) |value| value.raw else c.Ant_Embed_Undefined();
                return true;
            }

            fn load(_: *c.Isolate, key: [*:0]const u8, data: ?*anyopaque, result: *u64) callconv(.c) bool {
                const js: *Isolate = @ptrCast(@alignCast(data.?));
                const state: *Loader = @ptrCast(@alignCast(js.loader_data.?));
                const loaded: Value = Loader.load(state, js, std.mem.span(key)) catch |err| {
                    result.* = js.thrownFor(err);
                    return false;
                };
                result.* = loaded.raw;
                return true;
            }
        };

        self.loader_data = loader;
        c.Ant_Embed_SetModuleLoader(self.ptr, Bridge.resolve, Bridge.load, self);
    }

    pub fn setUncaughtHandler(self: *Isolate, comptime Handler: type, handler: *Handler) void {
        const Bridge = struct {
            fn uncaught(_: *c.Isolate, rejected: u64, reason: u64, data: ?*anyopaque) callconv(.c) void {
                const js: *Isolate = @ptrCast(@alignCast(data.?));
                const state: *Handler = @ptrCast(@alignCast(js.uncaught_data orelse return));
                const from = js.wrap(rejected);
                Handler.uncaught(state, js, if (from.isUndefined()) null else from, js.wrap(reason));
            }
        };

        self.uncaught_data = handler;
        c.Ant_Embed_SetUncaughtHandler(self.ptr, Bridge.uncaught, self);
    }

    pub fn clearUncaughtHandler(self: *Isolate) void {
        c.Ant_Embed_SetUncaughtHandler(self.ptr, null, null);
        self.uncaught_data = null;
    }

    pub fn global(self: *Isolate) Value {
        return self.wrap(c.Ant_Embed_Global(self.ptr));
    }

    pub fn @"undefined"(self: *Isolate) Value {
        return self.wrap(c.Ant_Embed_Undefined());
    }

    pub fn @"null"(self: *Isolate) Value {
        return self.wrap(c.Ant_Embed_Null());
    }

    pub fn boolean(self: *Isolate, value: bool) Value {
        return self.wrap(c.Ant_Embed_FromBoolean(value));
    }

    pub fn number(self: *Isolate, value: f64) Value {
        return self.wrap(c.Ant_Embed_FromNumber(value));
    }

    pub fn string(self: *Isolate, utf8: []const u8) Value {
        return self.wrap(c.Ant_Embed_CreateString(self.ptr, utf8.ptr, utf8.len));
    }

    pub fn object(self: *Isolate) Value {
        return self.wrap(c.Ant_Embed_CreateObject(self.ptr));
    }

    pub fn array(self: *Isolate) Value {
        return self.wrap(c.Ant_Embed_CreateArray(self.ptr));
    }

    pub fn promise(self: *Isolate) Value {
        return self.wrap(c.Ant_Embed_CreatePromise(self.ptr));
    }

    pub fn createError(self: *Isolate, kind: ErrorKind, message: []const u8) Value {
        return self.wrap(c.Ant_Embed_CreateError(self.ptr, kind, message.ptr, message.len));
    }

    pub fn external(self: *Isolate, comptime T: type, data: *T, comptime finalize: ?fn (*T) void) error{OutOfMemory}!Value {
        const Bridge = struct {
            fn release(ptr: ?*anyopaque) callconv(.c) void {
                if (finalize) |run| run(@ptrCast(@alignCast(ptr.?)));
            }
        };

        const raw = c.Ant_Embed_CreateExternal(self.ptr, externalTag(T), data, if (finalize == null) null else Bridge.release);
        if (c.Ant_Embed_TypeOf(raw) != .object) return error.OutOfMemory;
        return self.wrap(raw);
    }

    pub fn function(self: *Isolate, name: []const u8, arity: u32, comptime func: anytype) error{OutOfMemory}!Value {
        return self.createFunction(void, name, arity, func, null, null);
    }

    pub fn functionWithData(
        self: *Isolate,
        name: []const u8,
        arity: u32,
        comptime func: anytype,
        data: *CallData(@TypeOf(func)),
        comptime finalize: ?fn (*CallData(@TypeOf(func))) void,
    ) error{OutOfMemory}!Value {
        return self.createFunction(CallData(@TypeOf(func)), name, arity, func, data, finalize);
    }

    fn createFunction(
        self: *Isolate,
        comptime Data: type,
        name: []const u8,
        arity: u32,
        comptime func: anytype,
        data: ?*anyopaque,
        comptime finalize: ?fn (*Data) void,
    ) error{OutOfMemory}!Value {
        const Bridge = struct {
            fn invoke(_: *c.Isolate, raw: *const c.Call, result: *u64) callconv(.c) bool {
                const binding: *Binding = @ptrCast(@alignCast(raw.data.?));
                const js = binding.js;
                const call: Call(Data) = .{
                    .js = js,
                    .this = js.wrap(raw.this_value),
                    .new_target = js.wrap(raw.new_target),
                    .data = if (Data == void) {} else @ptrCast(@alignCast(binding.data.?)),
                    .raw_args = if (raw.args) |args| args[0..raw.nargs] else &.{},
                };

                const returned = func(&call);
                const value = switch (@typeInfo(@TypeOf(returned))) {
                    .error_union => returned catch |err| {
                        result.* = js.thrownFor(err);
                        return false;
                    },
                    else => returned,
                };

                result.* = if (@TypeOf(value) == void) c.Ant_Embed_Undefined() else value.raw;
                return true;
            }

            fn release(ptr: ?*anyopaque) callconv(.c) void {
                const binding: *Binding = @ptrCast(@alignCast(ptr.?));
                if (finalize) |run| run(@ptrCast(@alignCast(binding.data.?)));
                binding.js.allocator.destroy(binding);
            }
        };

        const binding = try self.allocator.create(Binding);
        binding.* = .{ .js = self, .data = data };

        const raw = c.Ant_Embed_CreateFunction(self.ptr, name.ptr, name.len, arity, Bridge.invoke, binding, Bridge.release);
        if (c.Ant_Embed_TypeOf(raw) != .function) return error.OutOfMemory;

        return self.wrap(raw);
    }

    pub fn runLoop(self: *Isolate) void {
        c.Ant_Embed_RunLoop(self.ptr);
    }

    pub fn poll(self: *Isolate) bool {
        return c.Ant_Embed_Poll(self.ptr);
    }

    pub fn runMicrotasks(self: *Isolate) void {
        c.Ant_Embed_RunMicrotasks(self.ptr);
    }

    pub fn await(self: *Isolate, value: Value) Error!Value {
        var out = c.Ant_Embed_Undefined();
        if (!c.Ant_Embed_Await(self.ptr, value.raw, &out)) return self.fail(out);
        return self.wrap(out);
    }

    pub fn exception(self: *Isolate) ?Value {
        const pending = self.pending orelse return null;
        if (pending.handle == 0) return self.wrap(pending.raw);
        return self.wrap(c.Ant_Embed_HandleValue(self.ptr, pending.handle));
    }

    pub fn clearException(self: *Isolate) void {
        const pending = self.pending orelse return;
        self.pending = null;
        if (pending.handle != 0) c.Ant_Embed_Release(self.ptr, pending.handle);
    }

    pub fn takeException(self: *Isolate) ?Value {
        const value = self.exception() orelse return null;
        self.clearException();
        return value;
    }

    pub fn throw(self: *Isolate, value: Value) Error {
        return self.fail(value.raw);
    }

    pub fn throwError(self: *Isolate, kind: ErrorKind, message: []const u8) Error {
        return self.fail(c.Ant_Embed_CreateError(self.ptr, kind, message.ptr, message.len));
    }

    pub fn exceptionMessage(self: *Isolate, buffer: []u8) ?[]const u8 {
        const text = self.exceptionText() orelse return null;
        const len = @min(text.len, buffer.len);
        @memcpy(buffer[0..len], text[0..len]);
        return buffer[0..len];
    }

    pub fn exceptionMessageAlloc(self: *Isolate, allocator: std.mem.Allocator) error{OutOfMemory}!?[]u8 {
        const text = self.exceptionText() orelse return null;
        return try allocator.dupe(u8, text);
    }

    fn exceptionText(self: *Isolate) ?[]const u8 {
        const value = self.exception() orelse return null;
        var text = c.Ant_Embed_Undefined();
        if (!c.Ant_Embed_ToString(self.ptr, value.raw, &text)) return "exception could not be converted to a string";

        var size: usize = 0;
        const data = c.Ant_Embed_StringData(self.ptr, text, &size) orelse return "";
        return data[0..size];
    }

    fn wrap(self: *Isolate, raw: u64) Value {
        return .{ .raw = raw, .js = self };
    }

    fn fail(self: *Isolate, raw: u64) Error {
        self.clearException();
        self.pending = .{ .raw = raw, .handle = c.Ant_Embed_Retain(self.ptr, raw) };
        return error.JsException;
    }

    fn thrownFor(self: *Isolate, err: anyerror) u64 {
        if (err == error.JsException) {
            if (self.takeException()) |value| return value.raw;
        }

        const name = @errorName(err);
        return c.Ant_Embed_CreateError(self.ptr, .generic, name.ptr, name.len);
    }

    fn copyArgs(allocator: std.mem.Allocator, args: []const []const u8) error{OutOfMemory}![]?[*:0]u8 {
        if (args.len == 0) return &.{};

        const argv = try allocator.alloc(?[*:0]u8, args.len + 1);
        @memset(argv, null);
        errdefer freeArgs(allocator, argv);

        for (args, 0..) |arg, index| argv[index] = (try allocator.dupeSentinel(u8, arg, 0)).ptr;
        return argv;
    }

    fn freeArgs(allocator: std.mem.Allocator, argv: []?[*:0]u8) void {
        if (argv.len == 0) return;
        for (argv) |entry| {
            if (entry) |text| allocator.free(std.mem.span(text));
        }
        allocator.free(argv);
    }
};

const root_version = version;

pub const InterruptHandle = struct {
    target: *Target,

    const Target = struct {
        allocator: std.mem.Allocator,
        refs: std.atomic.Value(usize) = .init(1),
        locked: std.atomic.Value(bool) = .init(false),
        isolate: ?*c.Isolate = null,

        fn create(allocator: std.mem.Allocator) error{OutOfMemory}!*Target {
            const self = try allocator.create(Target);
            self.* = .{ .allocator = allocator };
            return self;
        }

        fn ref(self: *Target) *Target {
            _ = self.refs.fetchAdd(1, .monotonic);
            return self;
        }

        fn unref(self: *Target) void {
            if (self.refs.fetchSub(1, .acq_rel) == 1) self.allocator.destroy(self);
        }

        fn lock(self: *Target) void {
            while (self.locked.swap(true, .acquire)) std.atomic.spinLoopHint();
        }

        fn unlock(self: *Target) void {
            self.locked.store(false, .release);
        }

        fn attach(self: *Target, isolate: ?*c.Isolate) void {
            self.lock();
            defer self.unlock();
            self.isolate = isolate;
        }
    };

    pub fn interrupt(self: InterruptHandle) bool {
        self.target.lock();
        defer self.target.unlock();

        const isolate = self.target.isolate orelse return false;
        c.Ant_Embed_Interrupt(isolate);
        return true;
    }

    pub fn isAlive(self: InterruptHandle) bool {
        self.target.lock();
        defer self.target.unlock();
        return self.target.isolate != null;
    }

    pub fn clone(self: InterruptHandle) InterruptHandle {
        return .{ .target = self.target.ref() };
    }

    pub fn deinit(self: InterruptHandle) void {
        self.target.unref();
    }
};

const Binding = struct {
    js: *Isolate,
    data: ?*anyopaque,
};

fn CallData(comptime Func: type) type {
    const params = @typeInfo(Func).@"fn".param_types;
    if (params.len != 1) @compileError("host functions take one parameter: *const ant.Call(Data)");
    const Param = params[0] orelse @compileError("host function parameter must be *const ant.Call(Data)");
    const info = @typeInfo(Param);
    if (info != .pointer or !@hasDecl(info.pointer.child, "UserData")) @compileError("host function parameter must be *const ant.Call(Data)");
    return info.pointer.child.UserData;
}

pub fn Call(comptime Data: type) type {
    return struct {
        js: *Isolate,
        this: Value,
        new_target: Value,
        data: if (Data == void) void else *Data,
        raw_args: []const u64,

        const Self = @This();
        pub const UserData = Data;

        pub fn argCount(self: *const Self) usize {
            return self.raw_args.len;
        }

        pub fn arg(self: *const Self, index: usize) Value {
            if (index >= self.raw_args.len) return self.js.undefined();
            return .{ .raw = self.raw_args[index], .js = self.js };
        }

        pub fn args(self: *const Self, buffer: []Value) []Value {
            const count = @min(buffer.len, self.raw_args.len);
            for (buffer[0..count], self.raw_args[0..count]) |*slot, raw| slot.* = .{ .raw = raw, .js = self.js };
            return buffer[0..count];
        }

        pub fn isConstructCall(self: *const Self) bool {
            return self.new_target.typeOf() != .undefined;
        }
    };
}

pub const Value = struct {
    raw: u64,
    js: *Isolate,

    const inline_args = 16;

    pub fn typeOf(self: Value) Type {
        return c.Ant_Embed_TypeOf(self.raw);
    }

    pub fn isUndefined(self: Value) bool {
        return self.typeOf() == .undefined;
    }

    pub fn isNull(self: Value) bool {
        return self.typeOf() == .null;
    }

    pub fn isString(self: Value) bool {
        return self.typeOf() == .string;
    }

    pub fn isFunction(self: Value) bool {
        return self.typeOf() == .function;
    }

    pub fn isArray(self: Value) bool {
        return c.Ant_Embed_IsArray(self.raw);
    }

    pub fn isPromise(self: Value) bool {
        return c.Ant_Embed_IsPromise(self.raw);
    }

    pub fn isError(self: Value) bool {
        return c.Ant_Embed_IsError(self.raw);
    }

    pub fn isProxy(self: Value) bool {
        return c.Ant_Embed_IsProxy(self.raw);
    }

    pub fn isInterrupt(self: Value) bool {
        return c.Ant_Embed_IsInterrupt(self.raw);
    }

    pub fn isHeapLimit(self: Value) bool {
        if (!self.isInterrupt()) return false;
        const key = "code";
        var out = c.Ant_Embed_Undefined();
        if (!c.Ant_Embed_Get(self.js.ptr, self.raw, key.ptr, key.len, &out)) return false;
        const code = self.js.wrap(out).slice() orelse return false;
        return std.mem.eql(u8, code, "ERR_HEAP_LIMIT_EXCEEDED");
    }

    pub fn strictEquals(self: Value, other: Value) bool {
        return c.Ant_Embed_StrictEquals(self.js.ptr, self.raw, other.raw);
    }

    pub fn toBool(self: Value) bool {
        return c.Ant_Embed_ToBoolean(self.js.ptr, self.raw);
    }

    pub fn asNumber(self: Value) ?f64 {
        if (self.typeOf() != .number) return null;
        return c.Ant_Embed_AsNumber(self.raw);
    }

    pub fn toNumber(self: Value) Error!f64 {
        var converted: f64 = 0;
        var out = c.Ant_Embed_Undefined();
        if (!c.Ant_Embed_ToNumber(self.js.ptr, self.raw, &converted, &out)) return self.js.fail(out);
        return converted;
    }

    pub fn toString(self: Value) Error!Value {
        var out = c.Ant_Embed_Undefined();
        if (!c.Ant_Embed_ToString(self.js.ptr, self.raw, &out)) return self.js.fail(out);
        return self.js.wrap(out);
    }

    pub fn inspect(self: Value) Error!Value {
        var out = c.Ant_Embed_Undefined();
        if (!c.Ant_Embed_Inspect(self.js.ptr, self.raw, &out)) return self.js.fail(out);
        return self.js.wrap(out);
    }

    pub fn slice(self: Value) ?[]const u8 {
        var size: usize = 0;
        const data = c.Ant_Embed_StringData(self.js.ptr, self.raw, &size) orelse return null;
        return data[0..size];
    }

    pub fn externalData(self: Value, comptime T: type) ?*T {
        return @ptrCast(@alignCast(c.Ant_Embed_ExternalData(self.raw, externalTag(T)) orelse return null));
    }

    pub fn get(self: Value, key: []const u8) Error!Value {
        var out = c.Ant_Embed_Undefined();
        if (!c.Ant_Embed_Get(self.js.ptr, self.raw, key.ptr, key.len, &out)) return self.js.fail(out);
        return self.js.wrap(out);
    }

    pub fn set(self: Value, key: []const u8, value: Value) Error!void {
        var out = c.Ant_Embed_Undefined();
        if (!c.Ant_Embed_Set(self.js.ptr, self.raw, key.ptr, key.len, value.raw, &out)) return self.js.fail(out);
    }

    pub fn has(self: Value, key: []const u8) Error!bool {
        var out = c.Ant_Embed_Undefined();
        if (!c.Ant_Embed_Has(self.js.ptr, self.raw, key.ptr, key.len, &out)) return self.js.fail(out);
        return c.Ant_Embed_ToBoolean(self.js.ptr, out);
    }

    pub fn delete(self: Value, key: []const u8) Error!bool {
        var out = c.Ant_Embed_Undefined();
        if (!c.Ant_Embed_Delete(self.js.ptr, self.raw, key.ptr, key.len, &out)) return self.js.fail(out);
        return c.Ant_Embed_ToBoolean(self.js.ptr, out);
    }

    pub fn hasValue(self: Value, key: Value) Error!bool {
        var out = c.Ant_Embed_Undefined();
        if (!c.Ant_Embed_HasValue(self.js.ptr, self.raw, key.raw, &out)) return self.js.fail(out);
        return c.Ant_Embed_ToBoolean(self.js.ptr, out);
    }

    pub fn deleteValue(self: Value, key: Value) Error!bool {
        var out = c.Ant_Embed_Undefined();
        if (!c.Ant_Embed_DeleteValue(self.js.ptr, self.raw, key.raw, &out)) return self.js.fail(out);
        return c.Ant_Embed_ToBoolean(self.js.ptr, out);
    }

    pub fn getValue(self: Value, key: Value) Error!Value {
        var out = c.Ant_Embed_Undefined();
        if (!c.Ant_Embed_GetValue(self.js.ptr, self.raw, key.raw, &out)) return self.js.fail(out);
        return self.js.wrap(out);
    }

    pub fn setValue(self: Value, key: Value, value: Value) Error!void {
        var out = c.Ant_Embed_Undefined();
        if (!c.Ant_Embed_SetValue(self.js.ptr, self.raw, key.raw, value.raw, &out)) return self.js.fail(out);
    }

    pub fn getIndex(self: Value, index: u32) Error!Value {
        var out = c.Ant_Embed_Undefined();
        if (!c.Ant_Embed_GetIndex(self.js.ptr, self.raw, index, &out)) return self.js.fail(out);
        return self.js.wrap(out);
    }

    pub fn setIndex(self: Value, index: u32, value: Value) Error!void {
        var out = c.Ant_Embed_Undefined();
        if (!c.Ant_Embed_SetIndex(self.js.ptr, self.raw, index, value.raw, &out)) return self.js.fail(out);
    }

    pub fn keys(self: Value) Error!Value {
        var out = c.Ant_Embed_Undefined();
        if (!c.Ant_Embed_Keys(self.js.ptr, self.raw, &out)) return self.js.fail(out);
        return self.js.wrap(out);
    }

    pub fn len(self: Value) usize {
        return c.Ant_Embed_ArrayLength(self.js.ptr, self.raw);
    }

    pub fn push(self: Value, value: Value) void {
        c.Ant_Embed_ArrayPush(self.js.ptr, self.raw, value.raw);
    }

    pub fn call(self: Value, this: ?Value, args: []const Value) Error!Value {
        var inline_buffer: [inline_args]u64 = undefined;
        const raw_args = try self.rawArgs(&inline_buffer, args);
        defer self.freeArgs(&inline_buffer, raw_args);

        const receiver = if (this) |value| value.raw else c.Ant_Embed_Undefined();
        var out = c.Ant_Embed_Undefined();
        if (!c.Ant_Embed_Call(self.js.ptr, self.raw, receiver, raw_args.ptr, raw_args.len, &out)) return self.js.fail(out);
        return self.js.wrap(out);
    }

    pub fn construct(self: Value, args: []const Value) Error!Value {
        var inline_buffer: [inline_args]u64 = undefined;
        const raw_args = try self.rawArgs(&inline_buffer, args);
        defer self.freeArgs(&inline_buffer, raw_args);

        var out = c.Ant_Embed_Undefined();
        if (!c.Ant_Embed_Construct(self.js.ptr, self.raw, raw_args.ptr, raw_args.len, &out)) return self.js.fail(out);
        return self.js.wrap(out);
    }

    pub fn resolve(self: Value, value: Value) void {
        c.Ant_Embed_ResolvePromise(self.js.ptr, self.raw, value.raw);
    }

    pub fn reject(self: Value, value: Value) void {
        c.Ant_Embed_RejectPromise(self.js.ptr, self.raw, value.raw);
    }

    pub fn promiseState(self: Value) PromiseState {
        var out = c.Ant_Embed_Undefined();
        return switch (c.Ant_Embed_PromiseState(self.js.ptr, self.raw, &out)) {
            .invalid => .invalid,
            .pending => .pending,
            .fulfilled => .{ .fulfilled = self.js.wrap(out) },
            .rejected => .{ .rejected = self.js.wrap(out) },
        };
    }

    pub fn persist(self: Value) Persistent {
        return .{ .handle = c.Ant_Embed_Retain(self.js.ptr, self.raw), .raw = self.raw, .js = self.js };
    }

    fn rawArgs(self: Value, inline_buffer: *[inline_args]u64, args: []const Value) Error![]u64 {
        const raw_args = if (args.len <= inline_args)
            inline_buffer[0..args.len]
        else
            self.js.allocator.alloc(u64, args.len) catch return self.js.throwError(.range, "out of memory while passing arguments");

        for (raw_args, args) |*slot, value| slot.* = value.raw;
        return raw_args;
    }

    fn freeArgs(self: Value, inline_buffer: *[inline_args]u64, raw_args: []u64) void {
        if (raw_args.ptr != @as([*]u64, inline_buffer)) self.js.allocator.free(raw_args);
    }
};

pub const Persistent = struct {
    handle: c.Handle,
    raw: u64,
    js: *Isolate,

    pub fn get(self: Persistent) Value {
        if (self.handle == 0) return .{ .raw = self.raw, .js = self.js };
        return .{ .raw = c.Ant_Embed_HandleValue(self.js.ptr, self.handle), .js = self.js };
    }

    pub fn deinit(self: *Persistent) void {
        if (self.handle != 0) c.Ant_Embed_Release(self.js.ptr, self.handle);
        self.handle = 0;
        self.raw = c.Ant_Embed_Undefined();
    }
};
