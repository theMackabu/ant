use super::*;

#[repr(C)]
#[derive(Clone, Copy)]
pub union Payload {
  pub(super) i32: i32,
  pub(super) i64: i64,
  pub(super) f32: f32,
  pub(super) f64: f64,
  pub(super) bits: u64,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Val {
  pub(super) kind: ValKind,
  pub(super) of: Payload,
}

impl Val {
  pub(super) fn new(kind: ValKind, bits: u64) -> Self {
    Self { kind, of: Payload { bits } }
  }

  pub(super) fn is_ref(self) -> bool {
    matches!(self.kind, WASM_FUNCREF | WASM_EXTERNREF)
  }

  pub(super) fn bits(self) -> u64 {
    unsafe {
      match self.kind {
        WASM_I32 => self.of.i32 as u32 as u64,
        WASM_F32 => self.of.f32.to_bits() as u64,
        _ => self.of.bits,
      }
    }
  }

  pub(super) fn raw(self) -> u64 {
    if self.is_ref() {
      self.bits().wrapping_sub(1)
    } else {
      self.bits()
    }
  }

  pub(super) fn from_value(value: Value) -> Self {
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

  pub(super) fn value(self, store: &Store) -> Result<Value, WasmError> {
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

  pub(super) fn global(self, store: &Store) -> Option<(ValueType, u64)> {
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

  pub(super) fn report<T>(&mut self, result: Result<T, WasmError>) -> Option<T> {
    match result {
      Ok(value) => Some(value),
      Err(e) => {
        self.set(e);
        None
      }
    }
  }
}

const INLINE_VALUES: usize = 8;

pub(super) fn with_scratch<T: Copy, R>(len: usize, fill: T, run: impl FnOnce(&mut [T]) -> R) -> R {
  if len <= INLINE_VALUES {
    let mut inline = [MaybeUninit::<T>::uninit(); INLINE_VALUES];
    for slot in &mut inline[..len] {
      slot.write(fill);
    }
    run(unsafe { slice::from_raw_parts_mut(inline.as_mut_ptr().cast::<T>(), len) })
  } else {
    run(&mut vec![fill; len])
  }
}
