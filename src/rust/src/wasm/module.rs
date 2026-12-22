use super::*;

pub(super) struct Signature {
  pub(super) params: Vec<ValKind>,
  pub(super) results: Vec<ValKind>,
}

impl Signature {
  pub(super) fn numeric(&self) -> bool {
    self.params.iter().chain(&self.results).all(|&kind| matches!(kind, WASM_I32 | WASM_I64 | WASM_F32 | WASM_F64))
  }
}

pub(super) struct Entry {
  pub(super) module: String,
  pub(super) name: String,
  pub(super) index: usize,
  pub(super) kind: ExternKind,
  pub(super) global: ValKind,
  pub(super) mutable: bool,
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
  pub(super) bytes: Vec<u8>,
  pub(super) parsed: RefCell<Option<Module>>,
  pub(super) imports: Vec<Entry>,
  pub(super) exports: Vec<Entry>,
  pub(super) functions: Vec<Signature>,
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

#[no_mangle]
pub unsafe extern "C" fn sf_module_free(handle: *mut Compiled) {
  release(handle);
}
