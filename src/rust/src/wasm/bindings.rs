use super::*;

#[derive(Default)]
pub struct Bindings {
  pub(super) imports: Vec<Import>,
  pub(super) args: Vec<String>,
  pub(super) dirs: Vec<String>,
}

#[no_mangle]
pub extern "C" fn sf_bindings_new() -> *mut Bindings {
  boxed(Bindings::default())
}

#[no_mangle]
pub unsafe extern "C" fn sf_bindings_free(handle: *mut Bindings) {
  release(handle);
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
  let signature = &m.functions[e.index];
  if signature.numeric() {
    let params = signature.params.clone();
    let results = signature.results.clone();
    let ty = FunctionType::new(
      params.iter().filter_map(|&kind| value_type(kind)).collect::<Vec<_>>(),
      results.iter().filter_map(|&kind| value_type(kind)).collect::<Vec<_>>(),
    );
    let bound = Import::func_slots(
      &e.module,
      &e.name,
      move |args, out| {
        with_scratch(args.len() + results.len(), Val::new(0, 0), |vals| {
          let (input, output) = vals.split_at_mut(args.len());
          for ((slot, &bits), &kind) in input.iter_mut().zip(args).zip(&params) {
            *slot = Val::new(kind, bits);
          }
          for (slot, &kind) in output.iter_mut().zip(&results) {
            *slot = Val::new(kind, 0);
          }
          if !unsafe { call(js, func, input.as_ptr(), input.len(), output.as_mut_ptr(), output.len()) } {
            return Err(WasmError::trap("JavaScript import failed"));
          }
          for (slot, v) in out.iter_mut().zip(output.iter()) {
            *slot = v.bits();
          }
          Ok(())
        })
      },
      ty,
    );
    if let Ok(import) = bound {
      b.imports.push(import);
      return;
    }
  }
  let kinds = signature.results.clone();
  let weak = Rc::downgrade(&store.0);
  let import = Import::func(&e.module, &e.name, move |_, args, results| {
    let store = weak.upgrade().ok_or_else(|| WasmError::trap("expired runtime"))?;
    if results.len() != kinds.len() {
      return Err(WasmError::trap("import result count mismatch"));
    }
    with_scratch(args.len() + kinds.len(), Val::new(0, 0), |vals| {
      let (input, output) = vals.split_at_mut(args.len());
      for (slot, &arg) in input.iter_mut().zip(args) {
        *slot = Val::from_value(arg);
      }
      for (slot, &kind) in output.iter_mut().zip(&kinds) {
        *slot = Val::new(kind, 0);
      }
      if !unsafe { call(js, func, input.as_ptr(), input.len(), output.as_mut_ptr(), output.len()) } {
        return Err(WasmError::trap("JavaScript import failed"));
      }
      for (slot, v) in results.iter_mut().zip(output.iter()) {
        *slot = v.value(&store)?;
      }
      Ok(())
    })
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
