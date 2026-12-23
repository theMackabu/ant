use super::{sys::*, Isolate, Value};
use std::ffi::c_char;
use std::mem::MaybeUninit;
use wasm_bindgen::prelude::*;

const MAX_DEPTH: usize = 256;
const MAX_ENTRIES: usize = 1 << 20;
const MAX_BYTES: usize = 64 << 20;

extern "C" {
  fn gc_root_scope(js: Isolate) -> usize;
  fn gc_push_root(js: Isolate, slot: *const Value) -> bool;
  fn gc_pop_roots(js: Isolate, mark: usize);
  fn ant_wasm_should_interrupt(js: Isolate) -> bool;
  fn ant_wasm_object(v: Value) -> bool;
  fn ant_wasm_failed(v: Value) -> bool;
  fn ant_wasm_error(js: Isolate, thrown: Value, name: *mut Value, message: *mut Value, stack: *mut Value);
  fn ant_wasm_define(js: Isolate, obj: Value, key: *const c_char, len: usize, v: Value) -> bool;
  fn ant_wasm_utf16(input: *const c_char, len: usize, output: *mut u16) -> usize;
  fn ant_wasm_wtf8(input: *const u16, count: usize, output: *mut c_char) -> usize;
  pub(super) fn js_mkstr(js: Isolate, text: *const c_char, len: usize) -> Value;
  fn ant_wasm_bigint(js: Isolate, text: *const c_char, len: usize) -> Value;
  fn strbigint(js: Isolate, v: Value, buf: *mut u8, len: usize) -> usize;
  fn js_arr_reserve(js: Isolate, v: Value, len: u32);
}

#[wasm_bindgen]
extern "C" {
  #[wasm_bindgen(js_namespace = host)]
  fn memory_error() -> JsValue;
  #[wasm_bindgen(js_namespace = host)]
  pub(super) fn timeout_error() -> JsValue;
  #[wasm_bindgen(js_namespace = host)]
  fn guest_error(name: &JsValue, message: &JsValue, stack: &JsValue) -> JsValue;
  #[wasm_bindgen(js_namespace = host, catch)]
  pub(super) fn host_message(error: &JsValue) -> Result<JsValue, JsValue>;
  #[wasm_bindgen(js_namespace = host, catch)]
  fn invoke(id: u32, args: &JsValue) -> Result<JsValue, JsValue>;
  #[wasm_bindgen(js_namespace = host)]
  fn write_text(ptr: *mut u16, units: usize, text: &JsValue) -> bool;
  #[wasm_bindgen(js_namespace = host)]
  fn read_text(ptr: *const u16, len: usize) -> JsValue;
  #[wasm_bindgen(js_namespace = host, catch)]
  fn length(v: &JsValue) -> Result<usize, JsValue>;
  #[wasm_bindgen(js_namespace = host, catch)]
  fn at(v: &JsValue, index: usize) -> Result<JsValue, JsValue>;
  #[wasm_bindgen(js_namespace = host, catch)]
  fn put(obj: &JsValue, ptr: *const u16, len: usize, value: JsValue) -> Result<(), JsValue>;
  #[wasm_bindgen(js_namespace = host)]
  fn push(arr: &JsValue, v: JsValue) -> bool;
  #[wasm_bindgen(js_namespace = Object, catch)]
  fn keys(v: &JsValue) -> Result<JsValue, JsValue>;
  #[wasm_bindgen(js_namespace = Reflect, catch)]
  fn get(obj: &JsValue, key: &JsValue) -> Result<JsValue, JsValue>;
  #[wasm_bindgen(js_namespace = Array, js_name = isArray, catch)]
  fn is_array(v: &JsValue) -> Result<bool, JsValue>;
  #[wasm_bindgen(js_name = Array)]
  fn array() -> JsValue;
  #[wasm_bindgen(js_name = Object)]
  fn object() -> JsValue;
  #[wasm_bindgen(js_name = BigInt)]
  fn bigint(text: &str) -> JsValue;
  #[wasm_bindgen(js_name = String)]
  fn string(v: &JsValue) -> JsValue;
  #[wasm_bindgen(js_name = TypeError)]
  fn type_error(msg: &str) -> JsValue;
  #[wasm_bindgen(js_name = RangeError)]
  fn range_error(msg: &str) -> JsValue;
}

struct Root<'a> { js: Isolate, mark: usize, _value: &'a Value }

impl<'a> Root<'a> {
  fn pin(js: Isolate, v: &'a Value) -> Result<Self, JsValue> {
    let mark = unsafe { gc_root_scope(js) };
    if !unsafe { gc_push_root(js, v) } { return Err(memory_error()); }
    Ok(Self { js, mark, _value: v })
  }
}

impl Drop for Root<'_> {
  fn drop(&mut self) {
    unsafe { gc_pop_roots(self.js, self.mark) }
  }
}

struct Buffer<T, const N: usize> {
  small: MaybeUninit<[T; N]>,
  large: Vec<T>,
}

impl<T, const N: usize> Buffer<T, N> {
  fn new(count: usize) -> Result<Self, JsValue> {
    let mut large = Vec::new();
    if count > N {
      large.try_reserve_exact(count).map_err(|_| memory_error())?;
    }
    Ok(Self { small: MaybeUninit::uninit(), large })
  }

  fn ptr(&mut self) -> *mut T {
    if self.large.capacity() == 0 { self.small.as_mut_ptr().cast() } else { self.large.as_mut_ptr() }
  }
}

pub(super) struct Text {
  buf: Buffer<u8, 193>,
  pub len: usize,
}

impl Text {
  pub fn new(v: &JsValue) -> Result<Self, JsValue> {
    Self::copy(v, length(v)?)
  }

  fn copy(v: &JsValue, units: usize) -> Result<Self, JsValue> {
    let size = units.checked_mul(3).and_then(|n| n.checked_add(1)).ok_or_else(memory_error)?;
    let mut input = Buffer::<u16, 64>::new(units)?;
    let mut buf = Buffer::<u8, 193>::new(size)?;
    if !write_text(input.ptr(), units, v) { return Err(type_error("Invalid string input")); }
    let len = unsafe { ant_wasm_wtf8(input.ptr(), units, buf.ptr().cast()) };
    Ok(Self { buf, len })
  }

  pub fn ptr(&mut self) -> *const c_char {
    self.buf.ptr().cast()
  }
}

struct Path<'a, T> {
  parent: Option<&'a Path<'a, T>>,
  value: &'a T,
  depth: usize,
}

impl<'a, T: PartialEq> Path<'a, T> {
  fn enter(parent: Option<&'a Self>, value: &'a T) -> Result<Self, JsValue> {
    let depth = parent.map_or(1, |p| p.depth + 1);
    let mut cursor = parent;
    while let Some(node) = cursor {
      if node.value == value { return Err(type_error("Cannot transfer cyclic values")); }
      cursor = node.parent;
    }
    Ok(Self { parent, value, depth })
  }
}

pub(super) struct Transfer {
  js: Isolate,
  remaining: usize,
  depth_limit: usize,
}

fn invalid() -> JsValue {
  type_error("The value cannot be transferred from Ant")
}

impl Transfer {
  pub fn new(js: Isolate) -> Self {
    Self { js, remaining: MAX_BYTES - 2, depth_limit: MAX_DEPTH }
  }

  fn charge(&mut self, bytes: usize) -> Result<(), JsValue> {
    self.remaining = self.remaining.checked_sub(bytes).ok_or_else(|| range_error("Transferred value is too large"))?;
    Ok(())
  }

  fn count(&mut self, n: usize) -> Result<(), JsValue> {
    if n > MAX_ENTRIES { return Err(range_error("Too many entries")); }
    self.charge(4)
  }

  pub fn define(&self, obj: Value, name: &mut Text, value: Value) -> Result<(), JsValue> {
    if unsafe { ant_wasm_failed(value) || !ant_wasm_define(self.js, obj, name.ptr(), name.len, value) } {
      return Err(invalid());
    }
    Ok(())
  }

  fn units(&mut self, v: Value) -> Result<(Buffer<u16, 32>, usize), JsValue> {
    let mut len = 0;
    let ptr = unsafe { Ant_Embed_StringData(self.js, v, &mut len) };
    if ptr.is_null() { return Err(invalid()); }
    let mut output = Buffer::<u16, 32>::new(len)?;
    let units = unsafe { ant_wasm_utf16(ptr, len, output.ptr()) };
    self.charge(4 + units * 2)?;
    Ok((output, units))
  }

  fn text(&mut self, v: Value) -> Result<JsValue, JsValue> {
    let _root = Root::pin(self.js, &v)?;
    let (mut output, units) = self.units(v)?;
    Ok(read_text(output.ptr(), units))
  }

  fn error(&mut self, v: Value) -> Result<JsValue, JsValue> {
    let [mut name, mut msg, mut stack] = [unsafe { Ant_Embed_Undefined() }; 3];
    unsafe { ant_wasm_error(self.js, v, &mut name, &mut msg, &mut stack) };
    let _name = Root::pin(self.js, &name)?;
    let _msg = Root::pin(self.js, &msg)?;
    let _stack = Root::pin(self.js, &stack)?;
    let mut field = |v| if unsafe { Ant_Embed_TypeOf(v) } == ANT_EMBED_TYPE_STRING {
      self.text(v)
    } else { Ok(JsValue::UNDEFINED) };
    Ok(guest_error(&field(name)?, &field(msg)?, &field(stack)?))
  }

  pub fn complete(&mut self, v: Value, ok: bool) -> Result<JsValue, JsValue> {
    let _root = Root::pin(self.js, &v)?;
    if unsafe { ant_wasm_should_interrupt(self.js) } { return Err(JsValue::UNDEFINED); }
    unsafe { Ant_Embed_RunMicrotasks(self.js) };
    if !ok { return Err(self.error(v)?); }
    self.export(v, None).map_err(|_| invalid())
  }

  fn index(&self, obj: Value, i: usize) -> Result<Value, JsValue> {
    let mut value = 0;
    if unsafe { Ant_Embed_GetIndex(self.js, obj, i as u32, &mut value) } { Ok(value) } else { Err(invalid()) }
  }

  fn export(&mut self, v: Value, path: Option<&Path<Value>>) -> Result<JsValue, JsValue> {
    if path.is_some_and(|p| p.depth > self.depth_limit) {
      return Err(type_error("Transferred value is too deeply nested"));
    }
    self.charge(1)?;
    let js = self.js;
    if unsafe { ant_wasm_should_interrupt(js) } { return Err(JsValue::UNDEFINED); }
    match unsafe { Ant_Embed_TypeOf(v) } {
      ANT_EMBED_TYPE_UNDEFINED => Ok(JsValue::UNDEFINED),
      ANT_EMBED_TYPE_NULL => Ok(JsValue::NULL),
      ANT_EMBED_TYPE_BOOLEAN => Ok(JsValue::from_bool(unsafe { Ant_Embed_ToBoolean(js, v) })),
      ANT_EMBED_TYPE_NUMBER => {
        self.charge(8)?;
        Ok(JsValue::from_f64(unsafe { Ant_Embed_AsNumber(v) }))
      }
      ANT_EMBED_TYPE_STRING => self.text(v),
      ANT_EMBED_TYPE_BIGINT => {
        let _root = Root::pin(js, &v)?;
        let n = unsafe { strbigint(js, v, std::ptr::null_mut(), 0) };
        self.charge(n * 2 + 4)?;
        let mut bytes = Vec::new();
        bytes.try_reserve_exact(n + 1).map_err(|_| memory_error())?;
        if unsafe { strbigint(js, v, bytes.as_mut_ptr(), n + 1) } != n { return Err(invalid()); }
        unsafe { bytes.set_len(n) };
        Ok(bigint(std::str::from_utf8(&bytes).map_err(|_| invalid())?))
      }
      ANT_EMBED_TYPE_OBJECT => {
        let path = Path::enter(path, &v)?;
        let _root = Root::pin(js, &v)?;
        if unsafe { Ant_Embed_IsArray(v) } {
          let n = unsafe { Ant_Embed_ArrayLength(js, v) };
          self.count(n)?;
          let result = array();
          for i in 0..n {
            let item = self.export(self.index(v, i)?, Some(&path))?;
            if !push(&result, item) { return Err(invalid()); }
          }
          return Ok(result);
        }
        let mut names = 0;
        if !unsafe { ant_wasm_object(v) && Ant_Embed_Keys(js, v, &mut names) } { return Err(invalid()); }
        let _keys = Root::pin(js, &names)?;
        let n = unsafe { Ant_Embed_ArrayLength(js, names) };
        self.count(n)?;
        let result = object();
        for i in 0..n {
          let key = self.index(names, i)?;
          let (mut name, units) = self.units(key)?;
          let mut item = 0;
          if !unsafe { Ant_Embed_GetValue(js, v, key, &mut item) } { return Err(invalid()); }
          put(&result, name.ptr(), units, self.export(item, Some(&path))?)?;
        }
        Ok(result)
      }
      _ => Err(invalid()),
    }
  }

  fn input_text(&mut self, value: &JsValue) -> Result<Text, JsValue> {
    let units = length(value)?;
    if units > MAX_BYTES / 2 { return Err(range_error("Transferred value is too large")); }
    self.charge(4 + units * 2)?;
    Text::copy(value, units)
  }

  pub fn to_guest(&mut self, value: &JsValue) -> Result<Value, JsValue> {
    self.import(value, None)
  }

  fn import(&mut self, value: &JsValue, path: Option<&Path<JsValue>>) -> Result<Value, JsValue> {
    if path.is_some_and(|p| p.depth > self.depth_limit) {
      return Err(type_error("Transferred value is too deeply nested"));
    }
    self.charge(1)?;
    let js = self.js;
    if let Some(n) = value.as_f64() {
      self.charge(8)?;
      return Ok(unsafe { Ant_Embed_FromNumber(n) });
    }
    if value.is_string() {
      let mut text = self.input_text(value)?;
      let result = unsafe { js_mkstr(js, text.ptr(), text.len) };
      return if unsafe { ant_wasm_failed(result) } { Err(memory_error()) } else { Ok(result) };
    }
    if !value.is_object() {
      if value.is_undefined() { return Ok(unsafe { Ant_Embed_Undefined() }); }
      if value.is_null() { return Ok(unsafe { Ant_Embed_Null() }); }
      if let Some(b) = value.as_bool() { return Ok(unsafe { Ant_Embed_FromBoolean(b) }); }
      if value.is_bigint() {
        let mut text = self.input_text(&string(value))?;
        let result = unsafe { ant_wasm_bigint(js, text.ptr(), text.len) };
        return if unsafe { ant_wasm_failed(result) } { Err(memory_error()) } else { Ok(result) };
      }
      return Err(type_error(if value.is_symbol() { "Cannot transfer symbol" } else { "Cannot transfer function" }));
    }
    let path = Path::enter(path, value)?;
    if is_array(value)? {
      let n = length(value)?;
      self.count(n)?;
      let result = unsafe { Ant_Embed_CreateArray(js) };
      if !unsafe { Ant_Embed_IsArray(result) } { return Err(memory_error()); }
      let _root = Root::pin(js, &result)?;
      unsafe { js_arr_reserve(js, result, n as u32) };
      for i in 0..n {
        let item = self.import(&at(value, i)?, Some(&path))?;
        let _item = Root::pin(js, &item)?;
        unsafe { Ant_Embed_ArrayPush(js, result, item) };
      }
      if unsafe { Ant_Embed_ArrayLength(js, result) } != n { return Err(memory_error()); }
      Ok(result)
    } else {
      let names = keys(value)?;
      let n = length(&names)?;
      self.count(n)?;
      let result = unsafe { Ant_Embed_CreateObject(js) };
      if unsafe { Ant_Embed_TypeOf(result) } != ANT_EMBED_TYPE_OBJECT { return Err(memory_error()); }
      let _root = Root::pin(js, &result)?;
      for i in 0..n {
        let key = at(&names, i)?;
        let mut name = self.input_text(&key)?;
        let item = self.import(&get(value, &key)?, Some(&path))?;
        self.define(result, &mut name, item)?;
      }
      Ok(result)
    }
  }

  pub fn invoke(&mut self, id: u32, args: &[Value]) -> Result<Value, JsValue> {
    self.depth_limit = MAX_DEPTH - 1;
    self.count(args.len())?;
    let values = array();
    for &arg in args {
      let item = self.export(arg, None).map_err(|_| type_error("Host function arguments cannot be transferred"))?;
      if !push(&values, item) { return Err(invalid()); }
    }
    let value = invoke(id, &values)?;
    self.depth_limit = MAX_DEPTH;
    self.remaining = MAX_BYTES - 2;
    self.to_guest(&value)
  }
}
