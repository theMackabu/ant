pub const Isolate = opaque {};
pub const Value = u64;
pub const Handle = u32;

pub const flag_bare: u32 = 1 << 0;
pub const flag_interruptible: u32 = 1 << 1;
pub const flag_web: u32 = 1 << 2;
pub const flag_exception_records: u32 = 1 << 3;

pub const StackFrame = extern struct {
    function_name: ?[*]const u8,
    function_name_len: usize,
    file_name: ?[*]const u8,
    file_name_len: usize,
    line: u32,
    column: u32,
    is_constructor: bool,
};

pub const Diagnostics = extern struct {
    message: ?[*]const u8,
    message_len: usize,
    frames: ?[*]StackFrame,
    frame_count: usize,
    truncated: bool,
};

pub const Options = extern struct {
    flags: u32 = 0,
    argc: c_int = 0,
    argv: ?[*]?[*:0]u8 = null,
    stack_base: ?*anyopaque = null,
    stack_limit: usize = 0,
    heap_limit: usize = 0,
};

pub const Type = enum(c_uint) {
    undefined,
    null,
    boolean,
    number,
    bigint,
    string,
    symbol,
    object,
    function,
};

pub const ErrorKind = enum(c_uint) {
    generic,
    type,
    syntax,
    reference,
    range,
};

pub const PromiseState = enum(c_uint) {
    invalid,
    pending,
    fulfilled,
    rejected,
};

pub const Call = extern struct {
    this_value: Value,
    new_target: Value,
    args: ?[*]const Value,
    nargs: usize,
    data: ?*anyopaque,
};

pub const FunctionFn = *const fn (js: *Isolate, call: *const Call, result: *Value) callconv(.c) bool;
pub const ResolveFn = *const fn (js: *Isolate, specifier: [*:0]const u8, referrer: ?[*:0]const u8, data: ?*anyopaque, result: *Value) callconv(.c) bool;
pub const LoadFn = *const fn (js: *Isolate, key: [*:0]const u8, data: ?*anyopaque, result: *Value) callconv(.c) bool;
pub const FinalizeFn = *const fn (data: ?*anyopaque) callconv(.c) void;
pub const UncaughtFn = *const fn (js: *Isolate, promise: Value, reason: Value, data: ?*anyopaque) callconv(.c) void;

pub extern fn Ant_Embed_Version() [*:0]const u8;

pub extern fn Ant_Embed_Create(options: ?*const Options) ?*Isolate;
pub extern fn Ant_Embed_Destroy(js: *Isolate) void;
pub extern fn Ant_Embed_SetStackBase(js: *Isolate, stack_base: ?*anyopaque) void;
pub extern fn Ant_Embed_SetData(js: *Isolate, data: ?*anyopaque) void;
pub extern fn Ant_Embed_GetData(js: *Isolate) ?*anyopaque;
pub extern fn Ant_Embed_CollectGarbage(js: *Isolate) void;

pub extern fn Ant_Embed_Interrupt(js: *Isolate) void;
pub extern fn Ant_Embed_ClearInterrupt(js: *Isolate) void;
pub extern fn Ant_Embed_IsInterrupt(value: Value) bool;
pub extern fn Ant_Embed_IsHeapLimit(js: *Isolate, value: Value) bool;
pub extern fn Ant_Embed_SetUncaughtHandler(js: *Isolate, handler: ?UncaughtFn, data: ?*anyopaque) void;

pub extern fn Ant_Embed_Undefined() Value;
pub extern fn Ant_Embed_Null() Value;
pub extern fn Ant_Embed_FromBoolean(value: bool) Value;
pub extern fn Ant_Embed_FromNumber(value: f64) Value;
pub extern fn Ant_Embed_Global(js: *Isolate) Value;

pub extern fn Ant_Embed_CreateString(js: *Isolate, utf8: ?[*]const u8, len: usize) Value;
pub extern fn Ant_Embed_CreateObject(js: *Isolate) Value;
pub extern fn Ant_Embed_CreateArray(js: *Isolate) Value;
pub extern fn Ant_Embed_CreatePromise(js: *Isolate) Value;
pub extern fn Ant_Embed_CreateError(js: *Isolate, kind: ErrorKind, message: ?[*]const u8, len: usize) Value;
pub extern fn Ant_Embed_CreateExternal(js: *Isolate, tag: ?*const anyopaque, data: ?*anyopaque, finalize: ?FinalizeFn) Value;

pub extern fn Ant_Embed_CreateFunction(
    js: *Isolate,
    name: ?[*]const u8,
    name_len: usize,
    arity: u32,
    func: FunctionFn,
    data: ?*anyopaque,
    finalize: ?FinalizeFn,
) Value;

pub extern fn Ant_Embed_TypeOf(value: Value) Type;
pub extern fn Ant_Embed_IsArray(value: Value) bool;
pub extern fn Ant_Embed_IsPromise(value: Value) bool;
pub extern fn Ant_Embed_IsError(value: Value) bool;
pub extern fn Ant_Embed_IsProxy(value: Value) bool;
pub extern fn Ant_Embed_StrictEquals(js: *Isolate, left: Value, right: Value) bool;
pub extern fn Ant_Embed_ExceptionValue(js: *Isolate, exception: Value) Value;
pub extern fn Ant_Embed_CaptureDiagnostics(js: *Isolate, exception: Value) ?*Diagnostics;
pub extern fn Ant_Embed_FreeDiagnostics(diagnostics: ?*Diagnostics) void;

pub extern fn Ant_Embed_ToBoolean(js: *Isolate, value: Value) bool;
pub extern fn Ant_Embed_AsNumber(value: Value) f64;
pub extern fn Ant_Embed_ExternalData(value: Value, tag: ?*const anyopaque) ?*anyopaque;
pub extern fn Ant_Embed_StringData(js: *Isolate, value: Value, len: ?*usize) ?[*]const u8;

pub extern fn Ant_Embed_ToNumber(js: *Isolate, value: Value, number: ?*f64, out: ?*Value) bool;
pub extern fn Ant_Embed_ToString(js: *Isolate, value: Value, out: ?*Value) bool;
pub extern fn Ant_Embed_Inspect(js: *Isolate, value: Value, out: ?*Value) bool;

pub extern fn Ant_Embed_Get(js: *Isolate, object: Value, key: ?[*]const u8, key_len: usize, out: ?*Value) bool;
pub extern fn Ant_Embed_Set(js: *Isolate, object: Value, key: ?[*]const u8, key_len: usize, value: Value, out: ?*Value) bool;
pub extern fn Ant_Embed_Has(js: *Isolate, object: Value, key: ?[*]const u8, key_len: usize, out: ?*Value) bool;
pub extern fn Ant_Embed_Delete(js: *Isolate, object: Value, key: ?[*]const u8, key_len: usize, out: ?*Value) bool;
pub extern fn Ant_Embed_HasValue(js: *Isolate, object: Value, key: Value, out: ?*Value) bool;
pub extern fn Ant_Embed_DeleteValue(js: *Isolate, object: Value, key: Value, out: ?*Value) bool;

pub extern fn Ant_Embed_GetValue(js: *Isolate, object: Value, key: Value, out: ?*Value) bool;
pub extern fn Ant_Embed_SetValue(js: *Isolate, object: Value, key: Value, value: Value, out: ?*Value) bool;
pub extern fn Ant_Embed_GetIndex(js: *Isolate, object: Value, index: u32, out: ?*Value) bool;
pub extern fn Ant_Embed_SetIndex(js: *Isolate, object: Value, index: u32, value: Value, out: ?*Value) bool;
pub extern fn Ant_Embed_Keys(js: *Isolate, object: Value, out: ?*Value) bool;

pub extern fn Ant_Embed_ArrayLength(js: *Isolate, array: Value) usize;
pub extern fn Ant_Embed_ArrayPush(js: *Isolate, array: Value, value: Value) void;

pub extern fn Ant_Embed_Eval(js: *Isolate, source: ?[*]const u8, len: usize, out: ?*Value) bool;
pub extern fn Ant_Embed_EvalModule(js: *Isolate, name: ?[*]const u8, name_len: usize, source: ?[*]const u8, len: usize, out: ?*Value) bool;
pub extern fn Ant_Embed_Import(js: *Isolate, specifier: ?[*]const u8, len: usize, out: ?*Value) bool;
pub extern fn Ant_Embed_Construct(js: *Isolate, constructor: Value, args: ?[*]const Value, nargs: usize, out: ?*Value) bool;

pub extern fn Ant_Embed_Call(
    js: *Isolate,
    function: Value,
    this_value: Value,
    args: ?[*]const Value,
    nargs: usize,
    out: ?*Value,
) bool;

pub extern fn Ant_Embed_RegisterModule(js: *Isolate, specifier: ?[*]const u8, specifier_len: usize, source: ?[*]const u8, len: usize) bool;
pub extern fn Ant_Embed_SetModuleLoader(js: *Isolate, resolve: ?ResolveFn, load: ?LoadFn, data: ?*anyopaque) void;

pub extern fn Ant_Embed_ResolvePromise(js: *Isolate, promise: Value, value: Value) void;
pub extern fn Ant_Embed_RejectPromise(js: *Isolate, promise: Value, value: Value) void;
pub extern fn Ant_Embed_PromiseState(js: *Isolate, promise: Value, out: ?*Value) PromiseState;
pub extern fn Ant_Embed_PromiseException(js: *Isolate, promise: Value) Value;
pub extern fn Ant_Embed_Await(js: *Isolate, value: Value, out: ?*Value) bool;

pub extern fn Ant_Embed_RunMicrotasks(js: *Isolate) void;
pub extern fn Ant_Embed_RunLoop(js: *Isolate) void;
pub extern fn Ant_Embed_Poll(js: *Isolate) bool;

pub extern fn Ant_Embed_Retain(js: *Isolate, value: Value) Handle;
pub extern fn Ant_Embed_HandleValue(js: *Isolate, handle: Handle) Value;
pub extern fn Ant_Embed_Release(js: *Isolate, handle: Handle) void;
