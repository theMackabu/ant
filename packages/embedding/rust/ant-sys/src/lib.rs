#![allow(non_camel_case_types)]
#![allow(non_snake_case)]

use std::ffi::{c_char, c_int, c_void};
use std::marker::{PhantomData, PhantomPinned};

#[cfg(all(target_os = "macos", target_arch = "aarch64"))]
use rusty_ant_aarch64_apple_darwin as _;
#[cfg(all(target_os = "linux", target_env = "gnu", target_arch = "aarch64"))]
use rusty_ant_aarch64_unknown_linux_gnu as _;
#[cfg(all(target_os = "macos", target_arch = "x86_64"))]
use rusty_ant_x86_64_apple_darwin as _;
#[cfg(all(target_os = "linux", target_env = "gnu", target_arch = "x86_64"))]
use rusty_ant_x86_64_unknown_linux_gnu as _;

#[repr(C)]
pub struct ant_t {
    _data: [u8; 0],
    _marker: PhantomData<(*mut u8, PhantomPinned)>,
}

pub type ant_value_t = u64;
pub type ant_embed_handle_t = u32;
pub type ant_embed_type_t = c_int;
pub type ant_embed_error_t = c_int;
pub type ant_embed_promise_state_t = c_int;

pub const ANT_EMBED_BARE: u32 = 1 << 0;
pub const ANT_EMBED_INTERRUPTIBLE: u32 = 1 << 1;
pub const ANT_EMBED_WEB: u32 = 1 << 2;
pub const ANT_EMBED_EXCEPTION_RECORDS: u32 = 1 << 3;

pub const ANT_EMBED_TYPE_UNDEFINED: ant_embed_type_t = 0;
pub const ANT_EMBED_TYPE_NULL: ant_embed_type_t = 1;
pub const ANT_EMBED_TYPE_BOOLEAN: ant_embed_type_t = 2;
pub const ANT_EMBED_TYPE_NUMBER: ant_embed_type_t = 3;
pub const ANT_EMBED_TYPE_BIGINT: ant_embed_type_t = 4;
pub const ANT_EMBED_TYPE_STRING: ant_embed_type_t = 5;
pub const ANT_EMBED_TYPE_SYMBOL: ant_embed_type_t = 6;
pub const ANT_EMBED_TYPE_OBJECT: ant_embed_type_t = 7;
pub const ANT_EMBED_TYPE_FUNCTION: ant_embed_type_t = 8;

pub const ANT_EMBED_ERROR_GENERIC: ant_embed_error_t = 0;
pub const ANT_EMBED_ERROR_TYPE: ant_embed_error_t = 1;
pub const ANT_EMBED_ERROR_SYNTAX: ant_embed_error_t = 2;
pub const ANT_EMBED_ERROR_REFERENCE: ant_embed_error_t = 3;
pub const ANT_EMBED_ERROR_RANGE: ant_embed_error_t = 4;

pub const ANT_EMBED_PROMISE_INVALID: ant_embed_promise_state_t = 0;
pub const ANT_EMBED_PROMISE_PENDING: ant_embed_promise_state_t = 1;
pub const ANT_EMBED_PROMISE_FULFILLED: ant_embed_promise_state_t = 2;
pub const ANT_EMBED_PROMISE_REJECTED: ant_embed_promise_state_t = 3;

#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct ant_embed_options_t {
    pub flags: u32,
    pub argc: c_int,
    pub argv: *mut *mut c_char,
    pub stack_base: *mut c_void,
    pub stack_limit: usize,
    pub heap_limit: usize,
}

#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct ant_embed_stack_frame_t {
    pub function_name: *const c_char,
    pub function_name_len: usize,
    pub file_name: *const c_char,
    pub file_name_len: usize,
    pub line: u32,
    pub column: u32,
    pub is_constructor: bool,
}

#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct ant_embed_diagnostics_t {
    pub message: *const c_char,
    pub message_len: usize,
    pub frames: *mut ant_embed_stack_frame_t,
    pub frame_count: usize,
    pub truncated: bool,
}

#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct ant_embed_call_t {
    pub this_value: ant_value_t,
    pub new_target: ant_value_t,
    pub args: *const ant_value_t,
    pub nargs: usize,
    pub data: *mut c_void,
}

pub type ant_embed_function_fn =
    unsafe extern "C" fn(js: *mut ant_t, call: *const ant_embed_call_t, result: *mut ant_value_t) -> bool;

pub type ant_embed_resolve_fn = unsafe extern "C" fn(
    js: *mut ant_t,
    specifier: *const c_char,
    referrer: *const c_char,
    data: *mut c_void,
    result: *mut ant_value_t,
) -> bool;

pub type ant_embed_load_fn =
    unsafe extern "C" fn(js: *mut ant_t, key: *const c_char, data: *mut c_void, result: *mut ant_value_t) -> bool;

pub type ant_embed_finalize_fn = unsafe extern "C" fn(data: *mut c_void);

pub type ant_embed_uncaught_fn =
    unsafe extern "C" fn(js: *mut ant_t, promise: ant_value_t, reason: ant_value_t, data: *mut c_void);

extern "C" {
    pub fn Ant_Embed_Version() -> *const c_char;

    pub fn Ant_Embed_Create(options: *const ant_embed_options_t) -> *mut ant_t;
    pub fn Ant_Embed_Destroy(js: *mut ant_t);
    pub fn Ant_Embed_SetStackBase(js: *mut ant_t, stack_base: *mut c_void);
    pub fn Ant_Embed_SetData(js: *mut ant_t, data: *mut c_void);
    pub fn Ant_Embed_GetData(js: *mut ant_t) -> *mut c_void;
    pub fn Ant_Embed_CollectGarbage(js: *mut ant_t);

    pub fn Ant_Embed_Interrupt(js: *mut ant_t);
    pub fn Ant_Embed_ClearInterrupt(js: *mut ant_t);
    pub fn Ant_Embed_IsInterrupt(value: ant_value_t) -> bool;
    pub fn Ant_Embed_IsHeapLimit(js: *mut ant_t, value: ant_value_t) -> bool;
    pub fn Ant_Embed_SetUncaughtHandler(js: *mut ant_t, handler: Option<ant_embed_uncaught_fn>, data: *mut c_void);

    pub fn Ant_Embed_Undefined() -> ant_value_t;
    pub fn Ant_Embed_Null() -> ant_value_t;
    pub fn Ant_Embed_FromBoolean(value: bool) -> ant_value_t;
    pub fn Ant_Embed_FromNumber(value: f64) -> ant_value_t;
    pub fn Ant_Embed_Global(js: *mut ant_t) -> ant_value_t;

    pub fn Ant_Embed_CreateString(js: *mut ant_t, utf8: *const c_char, len: usize) -> ant_value_t;
    pub fn Ant_Embed_CreateObject(js: *mut ant_t) -> ant_value_t;
    pub fn Ant_Embed_CreateArray(js: *mut ant_t) -> ant_value_t;
    pub fn Ant_Embed_CreatePromise(js: *mut ant_t) -> ant_value_t;
    pub fn Ant_Embed_CreateError(
        js: *mut ant_t,
        kind: ant_embed_error_t,
        message: *const c_char,
        len: usize,
    ) -> ant_value_t;
    pub fn Ant_Embed_CreateExternal(
        js: *mut ant_t,
        tag: *const c_void,
        data: *mut c_void,
        finalize: Option<ant_embed_finalize_fn>,
    ) -> ant_value_t;
    pub fn Ant_Embed_CreateFunction(
        js: *mut ant_t,
        name: *const c_char,
        name_len: usize,
        arity: u32,
        function: Option<ant_embed_function_fn>,
        data: *mut c_void,
        finalize: Option<ant_embed_finalize_fn>,
    ) -> ant_value_t;

    pub fn Ant_Embed_TypeOf(value: ant_value_t) -> ant_embed_type_t;
    pub fn Ant_Embed_IsArray(value: ant_value_t) -> bool;
    pub fn Ant_Embed_IsPromise(value: ant_value_t) -> bool;
    pub fn Ant_Embed_IsError(value: ant_value_t) -> bool;
    pub fn Ant_Embed_IsProxy(value: ant_value_t) -> bool;
    pub fn Ant_Embed_StrictEquals(js: *mut ant_t, left: ant_value_t, right: ant_value_t) -> bool;

    pub fn Ant_Embed_ExceptionValue(js: *mut ant_t, exception: ant_value_t) -> ant_value_t;
    pub fn Ant_Embed_CaptureDiagnostics(js: *mut ant_t, exception: ant_value_t) -> *mut ant_embed_diagnostics_t;
    pub fn Ant_Embed_FreeDiagnostics(diagnostics: *mut ant_embed_diagnostics_t);

    pub fn Ant_Embed_ToBoolean(js: *mut ant_t, value: ant_value_t) -> bool;
    pub fn Ant_Embed_AsNumber(value: ant_value_t) -> f64;
    pub fn Ant_Embed_ExternalData(value: ant_value_t, tag: *const c_void) -> *mut c_void;
    pub fn Ant_Embed_StringData(js: *mut ant_t, value: ant_value_t, len: *mut usize) -> *const c_char;

    pub fn Ant_Embed_ToNumber(js: *mut ant_t, value: ant_value_t, number: *mut f64, out: *mut ant_value_t) -> bool;
    pub fn Ant_Embed_ToString(js: *mut ant_t, value: ant_value_t, out: *mut ant_value_t) -> bool;
    pub fn Ant_Embed_Inspect(js: *mut ant_t, value: ant_value_t, out: *mut ant_value_t) -> bool;

    pub fn Ant_Embed_Get(
        js: *mut ant_t,
        object: ant_value_t,
        key: *const c_char,
        key_len: usize,
        out: *mut ant_value_t,
    ) -> bool;
    pub fn Ant_Embed_Set(
        js: *mut ant_t,
        object: ant_value_t,
        key: *const c_char,
        key_len: usize,
        value: ant_value_t,
        out: *mut ant_value_t,
    ) -> bool;
    pub fn Ant_Embed_Has(
        js: *mut ant_t,
        object: ant_value_t,
        key: *const c_char,
        key_len: usize,
        out: *mut ant_value_t,
    ) -> bool;
    pub fn Ant_Embed_Delete(
        js: *mut ant_t,
        object: ant_value_t,
        key: *const c_char,
        key_len: usize,
        out: *mut ant_value_t,
    ) -> bool;

    pub fn Ant_Embed_GetValue(js: *mut ant_t, object: ant_value_t, key: ant_value_t, out: *mut ant_value_t) -> bool;
    pub fn Ant_Embed_SetValue(
        js: *mut ant_t,
        object: ant_value_t,
        key: ant_value_t,
        value: ant_value_t,
        out: *mut ant_value_t,
    ) -> bool;
    pub fn Ant_Embed_HasValue(js: *mut ant_t, object: ant_value_t, key: ant_value_t, out: *mut ant_value_t) -> bool;
    pub fn Ant_Embed_DeleteValue(js: *mut ant_t, object: ant_value_t, key: ant_value_t, out: *mut ant_value_t)
        -> bool;
    pub fn Ant_Embed_GetIndex(js: *mut ant_t, object: ant_value_t, index: u32, out: *mut ant_value_t) -> bool;
    pub fn Ant_Embed_SetIndex(
        js: *mut ant_t,
        object: ant_value_t,
        index: u32,
        value: ant_value_t,
        out: *mut ant_value_t,
    ) -> bool;
    pub fn Ant_Embed_Keys(js: *mut ant_t, object: ant_value_t, out: *mut ant_value_t) -> bool;

    pub fn Ant_Embed_ArrayLength(js: *mut ant_t, array: ant_value_t) -> usize;
    pub fn Ant_Embed_ArrayPush(js: *mut ant_t, array: ant_value_t, value: ant_value_t);

    pub fn Ant_Embed_Eval(js: *mut ant_t, source: *const c_char, len: usize, out: *mut ant_value_t) -> bool;
    pub fn Ant_Embed_EvalModule(
        js: *mut ant_t,
        name: *const c_char,
        name_len: usize,
        source: *const c_char,
        len: usize,
        out: *mut ant_value_t,
    ) -> bool;
    pub fn Ant_Embed_Import(js: *mut ant_t, specifier: *const c_char, len: usize, out: *mut ant_value_t) -> bool;
    pub fn Ant_Embed_Construct(
        js: *mut ant_t,
        constructor: ant_value_t,
        args: *const ant_value_t,
        nargs: usize,
        out: *mut ant_value_t,
    ) -> bool;
    pub fn Ant_Embed_Call(
        js: *mut ant_t,
        function: ant_value_t,
        this_value: ant_value_t,
        args: *const ant_value_t,
        nargs: usize,
        out: *mut ant_value_t,
    ) -> bool;

    pub fn Ant_Embed_RegisterModule(
        js: *mut ant_t,
        specifier: *const c_char,
        specifier_len: usize,
        source: *const c_char,
        len: usize,
    ) -> bool;
    pub fn Ant_Embed_SetModuleLoader(
        js: *mut ant_t,
        resolve: Option<ant_embed_resolve_fn>,
        load: Option<ant_embed_load_fn>,
        data: *mut c_void,
    );

    pub fn Ant_Embed_ResolvePromise(js: *mut ant_t, promise: ant_value_t, value: ant_value_t);
    pub fn Ant_Embed_RejectPromise(js: *mut ant_t, promise: ant_value_t, value: ant_value_t);
    pub fn Ant_Embed_PromiseState(
        js: *mut ant_t,
        promise: ant_value_t,
        out: *mut ant_value_t,
    ) -> ant_embed_promise_state_t;
    pub fn Ant_Embed_PromiseException(js: *mut ant_t, promise: ant_value_t) -> ant_value_t;
    pub fn Ant_Embed_Await(js: *mut ant_t, value: ant_value_t, out: *mut ant_value_t) -> bool;

    pub fn Ant_Embed_RunMicrotasks(js: *mut ant_t);
    pub fn Ant_Embed_RunLoop(js: *mut ant_t);
    pub fn Ant_Embed_Poll(js: *mut ant_t) -> bool;

    pub fn Ant_Embed_Retain(js: *mut ant_t, value: ant_value_t) -> ant_embed_handle_t;
    pub fn Ant_Embed_HandleValue(js: *mut ant_t, handle: ant_embed_handle_t) -> ant_value_t;
    pub fn Ant_Embed_Release(js: *mut ant_t, handle: ant_embed_handle_t);
}
