use super::*;

pub(super) struct Function {
  pub(super) owner: *const Instance,
  pub(super) index: usize,
  pub(super) value: Value,
}

pub struct Store {
  pub(super) world: RuntimeWorld,
  pub(super) access: WorldAccess,
  pub(super) functions: RefCell<HashMap<u64, Function>>,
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
pub extern "C" fn sf_view_epoch() -> usize {
  sf_nano_core::host::view_epoch()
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

#[no_mangle]
pub unsafe extern "C" fn sf_store_free(handle: *mut StoreHandle) {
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
