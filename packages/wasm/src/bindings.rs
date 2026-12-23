#[allow(dead_code)]
#[path = "../../embedding/rust/ant-sys/src/lib.rs"]
mod sys;
#[path = "values.rs"]
mod values;

use sys::*;
use values::{Transfer, Text};
type Isolate = *mut ant_t;
type Value = ant_value_t;

use std::alloc::{GlobalAlloc, Layout};
use std::ptr::NonNull;
use wasm_bindgen::prelude::*;

extern "C" {
  fn malloc(size: usize) -> *mut u8;
  fn posix_memalign(out: *mut *mut u8, align: usize, size: usize) -> i32;
  fn free(ptr: *mut u8);
  fn ant_wasm_begin(js: Isolate, timeout: u32);
  fn ant_wasm_finish(js: Isolate) -> bool;
  fn ant_wasm_function(js: Isolate, id: u32) -> Value;
  fn ant_microtasks_discard(js: Isolate);
  fn Ant_Exception_Clear(js: Isolate);
}

struct Libc;

#[global_allocator]
static ALLOCATOR: Libc = Libc;

unsafe impl GlobalAlloc for Libc {
  unsafe fn alloc(&self, layout: Layout) -> *mut u8 {
    if layout.align() <= 8 {
      return malloc(layout.size());
    }
    let mut ptr = std::ptr::null_mut();
    if posix_memalign(&mut ptr, layout.align(), layout.size()) != 0 {
      return std::ptr::null_mut();
    }
    ptr
  }

  unsafe fn dealloc(&self, ptr: *mut u8, _: Layout) {
    free(ptr);
  }
}

#[wasm_bindgen]
pub struct Runtime {
  js: NonNull<ant_t>,
  timeout: u32,
}

#[wasm_bindgen]
impl Runtime {
  pub fn create(timeout: u32) -> Option<Runtime> {
    let mut base = 0u8;
    let options = ant_embed_options_t {
      stack_base: (&raw mut base).cast(),
      ..unsafe { std::mem::zeroed() }
    };
    let js = NonNull::new(unsafe { Ant_Embed_Create(&options) })?;
    Some(Runtime { js, timeout })
  }

  pub fn eval(&self, source: &JsValue) -> Result<JsValue, JsValue> {
    let mut base = 0u8;
    let js = self.js.as_ptr();
    unsafe { Ant_Embed_SetStackBase(js, (&raw mut base).cast()) };
    let mut text = Text::new(source)?;
    let mut result = unsafe { Ant_Embed_Undefined() };
    unsafe { ant_wasm_begin(js, self.timeout) };
    let ok = unsafe { Ant_Embed_Eval(js, text.ptr(), text.len, &mut result) };
    drop(text);
    let output = Transfer::new(js).complete(result, ok);
    if unsafe { ant_wasm_finish(js) } { Err(values::timeout_error()) } else { output }
  }

  pub fn set_global(&self, name: &JsValue, value: &JsValue, id: i32) -> Result<(), JsValue> {
    let mut base = 0u8;
    let js = self.js.as_ptr();
    unsafe { Ant_Embed_SetStackBase(js, (&raw mut base).cast()) };
    let mut name = Text::new(name)?;
    let mut transfer = Transfer::new(js);
    let v = if id >= 0 {
      unsafe { ant_wasm_function(js, id as u32) }
    } else {
      transfer.to_guest(value)?
    };
    transfer.define(unsafe { Ant_Embed_Global(js) }, &mut name, v)
  }
}

impl Drop for Runtime {
  fn drop(&mut self) {
    unsafe {
      ant_microtasks_discard(self.js.as_ptr());
      Ant_Embed_Destroy(self.js.as_ptr());
    }
  }
}

#[no_mangle]
unsafe extern "C" fn ant_invoke_host(js: Isolate, id: u32, args: *const Value, len: usize, result: *mut Value) -> bool {
  let args = if len == 0 { &[] } else { std::slice::from_raw_parts(args, len) };
  let mut transfer = Transfer::new(js);
  match transfer.invoke(id, args) {
    Ok(value) => {
      *result = value;
      true
    }
    Err(error) => {
      Ant_Exception_Clear(js);
      if let Ok(message) = values::host_message(&error) {
        if let Ok(mut text) = Text::new(&message) {
          *result = values::js_mkstr(js, text.ptr(), text.len);
        }
      }
      false
    }
  }
}
