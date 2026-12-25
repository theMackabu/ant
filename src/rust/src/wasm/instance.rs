use super::*;

pub struct Instance {
  pub(super) store: Rc<Store>,
  pub(super) id: InstanceId,
  pub(super) guest: sf_nano_core::Instance,
  pub(super) refs: Vec<u64>,
  pub(super) numeric: Vec<Option<Vec<ValKind>>>,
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
pub unsafe extern "C" fn sf_instance_free(handle: *mut Instance) {
  release(handle);
}

#[no_mangle]
pub extern "C" fn sf_reference(instance: &Instance, index: usize) -> u64 {
  instance.refs[index]
}

fn instantiate(store: &Rc<Store>, m: &Compiled, b: &Bindings) -> Result<Box<Instance>, WasmError> {
  let mut parsed = match m.parsed.borrow_mut().take() {
    Some(parsed) => parsed,
    None => Module::new(MODULE_NAME, &m.bytes)?,
  };
  let slot = if cfg!(feature = "silverfir") { cache::Slot::find(&m.bytes) } else { None };
  let mut config = Config::new();
  if let Some(slot) = &slot {
    config = config.code_cache(true).code_cache_stamp(slot.stamp);
    if let Some(image) = slot.read() {
      parsed.set_code_cache(image);
    }
  }
  let engine = Engine::new(config).map_err(|_| WasmError::invalid("unsupported JIT configuration"))?;
  let (id, guest) = store.world.instantiate_owned(&engine, parsed, &b.imports)?;
  if let Some(slot) = &slot {
    if !guest.code_cache_loaded() {
      if let Some(image) = guest.code_cache() {
        slot.write(&image);
      }
    }
  }
  let numeric = m.functions.iter().map(|f| f.numeric().then(|| f.results.clone())).collect();
  let mut instance = Box::new(Instance { store: store.clone(), id, guest, refs: vec![0; m.functions.len()], numeric });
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
  if let Some(Some(kinds)) = instance.numeric.get(index) {
    if kinds.len() != nout {
      return Err(WasmError::trap("unexpected result count"));
    }
    return with_scratch(args.len() + nout, 0u64, |slots| {
      let (input, output) = slots.split_at_mut(args.len());
      for (slot, v) in input.iter_mut().zip(args) {
        *slot = v.bits();
      }
      instance.store.access.call_slots(instance.id, index, input, output)?;
      for (i, (&bits, &kind)) in output.iter().zip(kinds).enumerate() {
        out.add(i).write(Val::new(kind, bits));
      }
      Ok(())
    });
  }
  with_scratch(args.len() + nout, Value::Unknown, |values| {
    let (input, output) = values.split_at_mut(args.len());
    for (slot, v) in input.iter_mut().zip(args) {
      *slot = v.value(&instance.store)?;
    }
    instance.store.access.call(instance.id, index, input, output)?;
    for (i, v) in output.iter().enumerate() {
      out.add(i).write(Val::from_value(*v));
    }
    Ok(())
  })
}

#[no_mangle]
pub unsafe extern "C" fn sf_call(instance: &Instance, index: usize, args: *const Val, count: usize, out: *mut Val, nout: usize, err: &mut Error) -> bool {
  err.report(call(instance, index, view(args, count), out, nout)).is_some()
}
