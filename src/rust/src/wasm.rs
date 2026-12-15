use std::rc::Rc;
use std::collections::HashMap;

use core::cell::{Cell, RefCell};
use core::ffi::c_char;
use core::ptr;
use core::slice;

use sf_nano_core::value_type::{RefType, ValueType};
use sf_nano_core::wasi::{wasi_imports, WasiContextBuilder};
use sf_nano_core::{Caller, Config, Engine, FunctionType, Import, InstanceId, Limits, Module, RefValue, RuntimeWorld, Tier, Value, WasmError, WorldAccess};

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

#[repr(C)]
#[derive(Clone, Copy)]
pub union Payload {
  i32: i32,
  i64: i64,
  f32: f32,
  f64: f64,
  bits: u64,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Val {
  kind: ValKind,
  of: Payload,
}

impl Val {
  fn new(kind: ValKind, bits: u64) -> Self {
    Self { kind, of: Payload { bits } }
  }

  fn is_ref(self) -> bool {
    matches!(self.kind, WASM_FUNCREF | WASM_EXTERNREF)
  }

  fn bits(self) -> u64 {
    unsafe {
      match self.kind {
        WASM_I32 => self.of.i32 as u32 as u64,
        WASM_F32 => self.of.f32.to_bits() as u64,
        _ => self.of.bits,
      }
    }
  }

  fn raw(self) -> u64 {
    if self.is_ref() {
      self.bits().wrapping_sub(1)
    } else {
      self.bits()
    }
  }

  fn from_value(value: Value) -> Self {
    let bits = match value {
      Value::I32(i) => i as u32 as u64,
      Value::I64(i) => i as u64,
      Value::F32(x) => x.to_bits() as u64,
      Value::F64(x) => x.to_bits(),
      Value::Ref(r, _) => r.host_slot().wrapping_add(1) as u64,
      _ => return Self::new(0, 0),
    };
    Self::new(kind(&value.value_type()), bits)
  }

  fn value(self, store: &Store) -> Result<Value, WasmError> {
    Ok(match self.kind {
      WASM_I32 => Value::I32(self.bits() as i32),
      WASM_I64 => Value::I64(self.bits() as i64),
      WASM_F32 => Value::F32(f32::from_bits(self.bits() as u32)),
      WASM_F64 => Value::F64(f64::from_bits(self.bits())),
      WASM_FUNCREF if self.bits() == 0 => Value::Ref(RefValue::null(), RefType::funcref()),
      WASM_EXTERNREF if self.bits() == 0 => Value::Ref(RefValue::null(), RefType::externref()),
      WASM_EXTERNREF => {
        let label = RefValue::host_label(self.raw() as usize).ok_or_else(|| WasmError::trap("invalid externref"))?;
        Value::Ref(RefValue::externref(label), RefType::externref())
      }
      WASM_FUNCREF => {
        let functions = store.functions.borrow();
        functions.get(&self.bits()).ok_or_else(|| WasmError::trap("unknown function reference"))?.value
      }
      _ => return Err(WasmError::trap("unsupported JavaScript value type")),
    })
  }

  fn global(self, store: &Store) -> Option<(ValueType, u64)> {
    let value = self.value(store).ok()?;
    let ty = if self.kind == WASM_FUNCREF { ValueType::funcref() } else { value.value_type() };
    Some((ty, self.raw()))
  }
}

#[repr(C)]
pub struct Error {
  message: [c_char; 256],
  trap: bool,
  exited: bool,
  code: i32,
}

impl Error {
  fn set(&mut self, e: WasmError) {
    let msg = e.message().as_bytes();
    let n = msg.len().min(self.message.len() - 1);
    for (dst, &byte) in self.message.iter_mut().zip(&msg[..n]) {
      *dst = byte as c_char;
    }
    self.message[n] = 0;
    self.trap = e.is_trap() || e.is_exception();
    self.exited = e.is_exit();
    self.code = e.exit_code().unwrap_or_default();
  }

  fn report<T>(&mut self, result: Result<T, WasmError>) -> Option<T> {
    match result {
      Ok(value) => Some(value),
      Err(e) => {
        self.set(e);
        None
      }
    }
  }
}

struct Signature {
  params: Vec<ValKind>,
  results: Vec<ValKind>,
}

struct Entry {
  module: String,
  name: String,
  index: usize,
  kind: ExternKind,
  global: ValKind,
  mutable: bool,
}

impl Entry {
  fn new(parsed: &Module, module: &str, name: &str, kind: ExternKind, index: usize) -> Self {
    let (global, mutable) = if kind == WASM_EXTERN_GLOBAL {
      let (ty, mutable) = parsed.host_global(index);
      (self::kind(&ty), mutable)
    } else {
      (0, false)
    };
    Self { module: module.into(), name: name.into(), index, kind, global, mutable }
  }
}

pub struct Compiled {
  bytes: Vec<u8>,
  parsed: RefCell<Option<Module>>,
  imports: Vec<Entry>,
  exports: Vec<Entry>,
  functions: Vec<Signature>,
}

#[repr(C)]
pub struct Descriptor {
  module: *const c_char,
  module_len: usize,
  name: *const c_char,
  name_len: usize,
  index: usize,
  global: ValKind,
  kind: ExternKind,
  is_mutable: bool,
}

#[no_mangle]
pub unsafe extern "C" fn sf_compile(data: *const u8, size: usize, err: &mut Error) -> *mut Compiled {
  let bytes = view(data, size);
  let Some(parsed) = err.report(Module::new(MODULE_NAME, bytes)) else {
    return ptr::null_mut();
  };
  let functions = parsed
    .host_functions()
    .map(|ft| Signature { params: ft.params().iter().map(kind).collect(), results: ft.results().iter().map(kind).collect() })
    .collect();
  let imports = parsed.host_imports.iter().map(|(module, name, kind, index)| Entry::new(&parsed, module, name, *kind, *index)).collect();
  let exports = parsed.host_exports.iter().map(|(name, kind, index)| Entry::new(&parsed, "", name, *kind, *index)).collect();
  boxed(Compiled { bytes: bytes.into(), parsed: RefCell::new(Some(parsed)), imports, exports, functions })
}

#[no_mangle]
pub extern "C" fn sf_bytes(m: &Compiled) -> *const u8 {
  m.bytes.as_ptr()
}

#[no_mangle]
pub extern "C" fn sf_descriptor(m: &Compiled, import: bool, pos: usize, out: &mut Descriptor) -> bool {
  let entries = if import { &m.imports } else { &m.exports };
  let Some(e) = entries.get(pos) else {
    return false;
  };
  *out = Descriptor {
    module: e.module.as_ptr().cast(),
    module_len: e.module.len(),
    name: e.name.as_ptr().cast(),
    name_len: e.name.len(),
    index: e.index,
    global: e.global,
    kind: e.kind,
    is_mutable: e.mutable,
  };
  true
}

#[no_mangle]
pub extern "C" fn sf_signature(m: &Compiled, index: usize, params: &mut *const ValKind, count: &mut usize, results: &mut usize) {
  let f = &m.functions[index];
  *params = f.params.as_ptr();
  *count = f.params.len();
  *results = f.results.len();
}

struct Function {
  owner: *const Instance,
  index: usize,
  value: Value,
}

pub struct Store {
  world: RuntimeWorld,
  access: WorldAccess,
  functions: RefCell<HashMap<u64, Function>>,
  externs: RefCell<Externs>,
}

struct Slot {
  value: u64,
  seen: Cell<bool>,
}

#[derive(Default)]
struct Externs {
  slots: Vec<Option<Slot>>,
  labels: HashMap<u64, usize>,
  free: Vec<usize>,
}

impl Externs {
  fn intern(&mut self, value: u64) -> Option<usize> {
    if let Some(&label) = self.labels.get(&value) {
      return Some(label);
    }
    let label = match self.free.pop() {
      Some(label) => label,
      None if self.slots.len() >= MAX_EXTERN_LABELS => return None,
      None => {
        self.slots.push(None);
        self.slots.len() - 1
      }
    };
    self.slots[label] = Some(Slot { value, seen: Cell::new(false) });
    self.labels.insert(value, label);
    Some(label)
  }

  fn value(&self, label: usize) -> Option<u64> {
    Some(self.slots.get(label)?.as_ref()?.value)
  }

  fn trace(&self, label: usize, js: *mut AntIsolate, mark: Mark) {
    if let Some(Some(slot)) = self.slots.get(label) {
      if !slot.seen.replace(true) {
        unsafe { mark(js, slot.value) };
      }
    }
  }

  fn sweep(&mut self) {
    let Self { slots, labels, free } = self;
    labels.retain(|_, label| {
      if slots[*label].as_ref().is_some_and(|slot| slot.seen.replace(false)) {
        return true;
      }
      slots[*label] = None;
      free.push(*label);
      false
    });
  }
}

#[no_mangle]
pub extern "C" fn sf_externref(store: &StoreHandle, value: u64) -> u64 {
  let label = store.0.externs.borrow_mut().intern(value);
  label.map_or(0, |label| RefValue::externref(label).host_slot() as u64 + 1)
}

#[no_mangle]
pub extern "C" fn sf_externref_value(store: &StoreHandle, bits: u64, fallback: u64) -> u64 {
  let refs = store.0.externs.borrow();
  RefValue::host_label(bits.wrapping_sub(1) as usize).and_then(|label| refs.value(label)).unwrap_or(fallback)
}

#[no_mangle]
pub unsafe extern "C" fn sf_trace_refs(store: &StoreHandle, instance: *const Instance, external: *const External, js: *mut AntIsolate, mark: Mark) {
  let refs = store.0.externs.borrow();
  if refs.labels.is_empty() {
    return;
  }
  let trace = |label| refs.trace(label, js, mark);
  if let Some(instance) = instance.as_ref() {
    instance.guest.visit_host_refs(trace);
  } else if let Some(external) = external.as_ref() {
    external.0.visit_host_refs(trace);
  } else {
    refs.labels.values().copied().for_each(trace);
  }
}

#[no_mangle]
pub extern "C" fn sf_sweep_refs(store: &StoreHandle) {
  store.0.externs.borrow_mut().sweep();
}

#[no_mangle]
pub extern "C" fn sf_store_new() -> *mut StoreHandle {
  let world = RuntimeWorld::new();
  let access = world.handle();
  boxed(StoreHandle(Rc::new(Store { world, access, functions: RefCell::default(), externs: RefCell::default() })))
}

pub struct Instance {
  store: Rc<Store>,
  id: InstanceId,
  guest: sf_nano_core::Instance,
  refs: Vec<u64>,
}

impl Drop for Instance {
  fn drop(&mut self) {
    let mut functions = self.store.functions.borrow_mut();
    for key in &self.refs {
      if functions.get(key).is_some_and(|f| ptr::eq(f.owner, self)) {
        functions.remove(key);
      }
    }
  }
}

#[no_mangle]
pub unsafe extern "C" fn sf_store_free(handle: *mut StoreHandle) {
  release(handle);
}

#[no_mangle]
pub unsafe extern "C" fn sf_module_free(handle: *mut Compiled) {
  release(handle);
}

#[no_mangle]
pub unsafe extern "C" fn sf_instance_free(handle: *mut Instance) {
  release(handle);
}

#[no_mangle]
pub unsafe extern "C" fn sf_extern_free(handle: *mut External) {
  release(handle);
}

#[no_mangle]
pub unsafe extern "C" fn sf_bindings_free(handle: *mut Bindings) {
  release(handle);
}

#[no_mangle]
pub extern "C" fn sf_resolve(store: &StoreHandle, key: u64, index: &mut usize) -> *const Instance {
  let functions = store.0.functions.borrow();
  let Some(f) = functions.get(&key) else {
    return ptr::null();
  };
  *index = f.index;
  f.owner
}

#[no_mangle]
pub extern "C" fn sf_reference(instance: &Instance, index: usize) -> u64 {
  instance.refs[index]
}

#[derive(Default)]
pub struct Bindings {
  imports: Vec<Import>,
  args: Vec<String>,
  dirs: Vec<String>,
}

#[no_mangle]
pub extern "C" fn sf_bindings_new() -> *mut Bindings {
  boxed(Bindings::default())
}

#[no_mangle]
pub unsafe extern "C" fn sf_wasi_option(b: &mut Bindings, dir: bool, data: *const c_char, len: usize) {
  let value = String::from_utf8_lossy(view(data.cast(), len)).into_owned();
  if dir {
    b.dirs.push(value);
  } else {
    b.args.push(value);
  }
}

fn random_get(caller: &mut Caller<'_>, args: &[Value], results: &mut [Value]) -> Result<(), WasmError> {
  let signature = || WasmError::trap("invalid random_get signature");
  let [Value::I32(start), Value::I32(len)] = args else {
    return Err(signature());
  };
  let start = *start as u32 as usize;
  let end = start + *len as u32 as usize;
  let status = match caller.memory_mut().and_then(|mem| mem.get_mut(start..end)) {
    Some(buf) => getrandom::fill(buf).map_or(WASI_ERRNO_IO, |_| 0),
    None => WASI_ERRNO_FAULT,
  };
  *results.first_mut().ok_or_else(signature)? = Value::I32(status);
  Ok(())
}

#[no_mangle]
pub extern "C" fn sf_wasi_enable(b: &mut Bindings) {
  let mut builder = WasiContextBuilder::new().args(&b.args);
  for dir in &b.dirs {
    builder = builder.preopen_dir(dir, dir);
  }
  let mut imports = wasi_imports(builder.build());
  for import in &mut imports {
    if import.name() == "random_get" {
      let ty = FunctionType::new(vec![ValueType::I32, ValueType::I32], vec![ValueType::I32]);
      *import = Import::func_typed(import.module(), import.name(), random_get, ty);
    }
  }
  b.imports.extend(imports);
}

#[no_mangle]
pub extern "C" fn sf_bind_callback(b: &mut Bindings, store: &StoreHandle, m: &Compiled, pos: usize, js: *mut AntIsolate, func: u64, call: Callback) {
  let e = &m.imports[pos];
  let kinds = m.functions[e.index].results.clone();
  let weak = Rc::downgrade(&store.0);
  let import = Import::func(&e.module, &e.name, move |_, args, results| {
    let store = weak.upgrade().ok_or_else(|| WasmError::trap("expired runtime"))?;
    if results.len() != kinds.len() {
      return Err(WasmError::trap("import result count mismatch"));
    }
    let input: Vec<_> = args.iter().copied().map(Val::from_value).collect();
    let mut output: Vec<_> = kinds.iter().map(|&kind| Val::new(kind, 0)).collect();
    if !unsafe { call(js, func, input.as_ptr(), input.len(), output.as_mut_ptr(), output.len()) } {
      return Err(WasmError::trap("JavaScript import failed"));
    }
    for (slot, v) in results.iter_mut().zip(output) {
      *slot = v.value(&store)?;
    }
    Ok(())
  });
  b.imports.push(import);
}

#[no_mangle]
pub extern "C" fn sf_bind_extern(b: &mut Bindings, m: &Compiled, pos: usize, external: &External) {
  let e = &m.imports[pos];
  b.imports.push(external.0.alias(&e.module, &e.name));
}

#[no_mangle]
pub extern "C" fn sf_bind_function(b: &mut Bindings, m: &Compiled, pos: usize, provider: &Instance, source: &Compiled, index: usize) -> bool {
  let Some(export) = source.exports.iter().find(|e| e.kind == WASM_EXTERN_FUNC && e.index == index) else {
    return false;
  };
  let Ok(Some(value)) = provider.guest.get_export(&export.name) else {
    return false;
  };
  let e = &m.imports[pos];
  b.imports.push(Import::new(&e.module, &e.name, value));
  true
}

fn instantiate(store: &Rc<Store>, m: &Compiled, b: &Bindings) -> Result<Box<Instance>, WasmError> {
  let parsed = match m.parsed.borrow_mut().take() {
    Some(parsed) => parsed,
    None => Module::new(MODULE_NAME, &m.bytes)?,
  };
  let engine = Engine::new(Config::new().tier(Tier::Jit)).map_err(|_| WasmError::invalid("unsupported JIT configuration"))?;
  let (id, guest) = store.world.instantiate_owned(&engine, parsed, &b.imports)?;
  let mut instance = Box::new(Instance { store: store.clone(), id, guest, refs: vec![0; m.functions.len()] });
  let owner = &*instance as *const Instance;
  let mut functions = store.functions.borrow_mut();
  for (index, key) in instance.refs.iter_mut().enumerate() {
    if let Some(f) = instance.guest.get_func_by_index(index) {
      let value = f.to_value();
      *key = Val::from_value(value).bits();
      functions.entry(*key).or_insert(Function { owner, index, value });
    }
  }
  Ok(instance)
}

#[no_mangle]
pub extern "C" fn sf_instantiate(store: &StoreHandle, m: &Compiled, b: &Bindings, err: &mut Error) -> *mut Instance {
  err.report(instantiate(&store.0, m, b)).map_or(ptr::null_mut(), Box::into_raw)
}

#[no_mangle]
pub extern "C" fn sf_export(instance: &Instance, m: &Compiled, pos: usize) -> *mut External {
  let Ok(Some(value)) = instance.guest.get_export(&m.exports[pos].name) else {
    return ptr::null_mut();
  };
  External::new(Import::new("", "", value))
}

unsafe fn call(instance: &Instance, index: usize, args: &[Val], out: *mut Val, nout: usize) -> Result<(), WasmError> {
  let input = args.iter().map(|v| v.value(&instance.store)).collect::<Result<Vec<_>, _>>()?;
  let values = instance.store.access.invoke(instance.id, index, &input)?;
  if values.len() != nout {
    return Err(WasmError::trap("unexpected result count"));
  }
  for (i, v) in values.into_iter().enumerate() {
    out.add(i).write(Val::from_value(v));
  }
  Ok(())
}

#[no_mangle]
pub unsafe extern "C" fn sf_call(instance: &Instance, index: usize, args: *const Val, count: usize, out: *mut Val, nout: usize, err: &mut Error) -> bool {
  err.report(call(instance, index, view(args, count), out, nout)).is_some()
}

#[no_mangle]
pub extern "C" fn sf_memory_new(min: u32, max: u32) -> *mut External {
  if min > MAX_PAGES || (max != u32::MAX && max > MAX_PAGES) {
    return ptr::null_mut();
  }
  limits(min, max).and_then(|l| Import::host_memory(l).ok()).map_or(ptr::null_mut(), External::new)
}

#[no_mangle]
pub extern "C" fn sf_buffer(mem: &External, len: &mut usize) -> *mut u8 {
  let (data, size) = mem.0.host_buffer().unwrap_or((ptr::null_mut(), 0));
  *len = size;
  data
}

#[no_mangle]
pub extern "C" fn sf_memory_grow(mem: &External, delta: u32) -> i64 {
  mem.0.host_memory_grow(delta as usize).map_or(-1, |v| v as i64)
}

#[no_mangle]
pub extern "C" fn sf_global_new(store: &StoreHandle, val: Val, mutable: bool) -> *mut External {
  let Some((ty, raw)) = val.global(&store.0) else {
    return ptr::null_mut();
  };
  External::new(unsafe { Import::host_global(ty, mutable, raw) })
}

#[no_mangle]
pub extern "C" fn sf_global_get(global: &External, val: &mut Val) -> bool {
  let Some((ty, mutable, raw)) = global.0.host_global_get() else {
    return false;
  };
  val.kind = kind(&ty);
  val.of.bits = if ty.is_ref() { raw.wrapping_add(1) } else { raw };
  mutable
}

#[no_mangle]
pub extern "C" fn sf_global_set(store: &StoreHandle, global: &External, val: Val) -> bool {
  let Some((ty, raw)) = val.global(&store.0) else {
    return false;
  };
  unsafe { global.0.host_global_set(ty, raw) }
}

#[no_mangle]
pub extern "C" fn sf_table_new(min: u32, max: u32, element: ValKind) -> *mut External {
  let Some(limits) = limits(min, max) else {
    return ptr::null_mut();
  };
  let ty = if element == WASM_FUNCREF { ValueType::funcref() } else { ValueType::externref() };
  External::new(Import::host_table(limits, ty))
}

#[no_mangle]
pub extern "C" fn sf_table_size(table: &External, element: &mut ValKind) -> usize {
  let Some((ty, size)) = table.0.host_table_info() else {
    return 0;
  };
  *element = kind(&ty);
  size
}

#[no_mangle]
pub extern "C" fn sf_table_get(table: &External, index: u32) -> u64 {
  table.0.host_table_get(index as usize).unwrap_or(usize::MAX).wrapping_add(1) as u64
}

#[no_mangle]
pub extern "C" fn sf_table_write(store: &StoreHandle, table: &External, grow: bool, index: u32, val: Val) -> bool {
  let Some((ty, _)) = table.0.host_table_info() else {
    return false;
  };
  let untyped = ty == ValueType::funcref() || ty == ValueType::externref();
  if !untyped || kind(&ty) != val.kind || val.value(&store.0).is_err() {
    return false;
  }
  let at = (!grow).then_some(index as usize);
  unsafe { table.0.host_table_write(at, index as usize, val.raw() as usize).is_some() }
}

#[no_mangle]
pub unsafe extern "C" fn sf_tag_new(kinds: *const ValKind, count: usize) -> *mut External {
  let Some(params) = view(kinds, count).iter().map(|&kind| value_type(kind)).collect::<Option<Vec<_>>>() else {
    return ptr::null_mut();
  };
  External::new(Import::tag_typed("", "", FunctionType::new(params, vec![])))
}

#[no_mangle]
pub extern "C" fn sf_tag_param(tag: &External, index: usize, out: &mut ValKind) -> bool {
  let Some(ty) = tag.0.host_tag_type().and_then(|ft| ft.params().get(index)) else {
    return false;
  };
  *out = kind(ty);
  true
}
