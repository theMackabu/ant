use std::rc::Rc;
use std::collections::HashMap;

use core::cell::{Cell, RefCell};
use core::ffi::c_char;
use core::mem::MaybeUninit;
use core::ptr;
use core::slice;

use sf_nano_core::value_type::{RefType, ValueType};
use sf_nano_core::wasi::{wasi_imports, WasiContextBuilder};
use sf_nano_core::{Caller, Config, Engine, FunctionType, Import, InstanceId, Limits, Module, RefValue, RuntimeWorld, Value, WasmError, WorldAccess};

mod bindings;
mod cache;
mod externs;
mod instance;
mod module;
mod store;
mod value;

pub use self::bindings::Bindings;
pub use self::instance::Instance;
pub use self::module::{Compiled, Descriptor, FunctionTypes};
pub use self::store::Store;
pub use self::value::{Error, Payload, Val};

use self::store::Function;
use self::value::with_scratch;

pub type ValKind = u32;
pub const WASM_I32: ValKind = 0x7f;
pub const WASM_I64: ValKind = 0x7e;
pub const WASM_F32: ValKind = 0x7d;
pub const WASM_F64: ValKind = 0x7c;
pub const WASM_FUNCREF: ValKind = 0x70;
pub const WASM_EXTERNREF: ValKind = 0x6f;

pub type ExternKind = u8;
pub const WASM_EXTERN_FUNC: ExternKind = 0;
pub const WASM_EXTERN_TABLE: ExternKind = 1;
pub const WASM_EXTERN_MEMORY: ExternKind = 2;
pub const WASM_EXTERN_GLOBAL: ExternKind = 3;
pub const WASM_EXTERN_TAG: ExternKind = 4;

const MODULE_NAME: &str = "ant";
const MAX_PAGES: u32 = 65536;
const MAX_EXTERN_LABELS: usize = 1 << 27;
const WASI_ERRNO_FAULT: i32 = 21;
const WASI_ERRNO_IO: i32 = 29;

pub struct AntIsolate {
  _private: [u8; 0],
}

pub struct StoreHandle(Rc<Store>);
pub struct External(Import);

pub type Mark = unsafe extern "C" fn(*mut AntIsolate, u64);
pub type Callback = unsafe extern "C" fn(*mut AntIsolate, u64, *const Val, usize, *mut Val, usize) -> bool;
pub type SlotCallback = unsafe extern "C" fn(*mut AntIsolate, u64, *const FunctionTypes, *const u64, *mut u64) -> bool;

fn boxed<T>(value: T) -> *mut T {
  Box::into_raw(Box::new(value))
}

unsafe fn release<T>(handle: *mut T) {
  if !handle.is_null() {
    drop(Box::from_raw(handle));
  }
}

unsafe fn view<'a, T>(data: *const T, len: usize) -> &'a [T] {
  if len == 0 {
    &[]
  } else {
    slice::from_raw_parts(data, len)
  }
}

impl External {
  fn new(import: Import) -> *mut Self {
    boxed(Self(import))
  }
}

fn kind(ty: &ValueType) -> ValKind {
  match ty {
    ValueType::I32 => WASM_I32,
    ValueType::I64 => WASM_I64,
    ValueType::F32 => WASM_F32,
    ValueType::F64 => WASM_F64,
    _ if ty.is_funcref() => WASM_FUNCREF,
    _ if ty.is_externref() => WASM_EXTERNREF,
    _ => 0,
  }
}

fn value_type(kind: ValKind) -> Option<ValueType> {
  Some(match kind {
    WASM_I32 => ValueType::I32,
    WASM_I64 => ValueType::I64,
    WASM_F32 => ValueType::F32,
    WASM_F64 => ValueType::F64,
    WASM_FUNCREF => ValueType::funcref(),
    WASM_EXTERNREF => ValueType::externref(),
    _ => return None,
  })
}

fn limits(min: u32, max: u32) -> Option<Limits> {
  Limits::new(min as usize, (max != u32::MAX).then_some(max as usize)).ok()
}
