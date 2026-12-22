use super::*;

#[no_mangle]
pub unsafe extern "C" fn sf_extern_free(handle: *mut External) {
  release(handle);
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
