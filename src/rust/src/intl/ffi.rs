use std::borrow::Cow;

pub(crate) unsafe fn bytes<'a>(ptr: *const u8, len: usize) -> &'a [u8] {
  if ptr.is_null() || len == 0 {
    &[]
  } else {
    core::slice::from_raw_parts(ptr, len)
  }
}

pub(crate) fn lossy(bytes: &[u8]) -> Cow<'_, str> {
  String::from_utf8_lossy(bytes)
}

macro_rules! export {
  ($(fn $name:ident($($args:tt)*) -> $ret:ty $body:block)+) => {
    $(export!(@arg $name, $ret, $body, [], [], $($args)*,);)+
  };
  (@arg $name:ident, $ret:ty, $body:block, [$($params:tt)*], [$($binds:tt)*], $arg:ident: &[u8], $($rest:tt)*) => {
    export!(@arg $name, $ret, $body,
      [$($params)* $arg: *const u8, len: usize,],
      [$($binds)* let $arg: &[u8] = $crate::intl::ffi::bytes($arg, len);],
      $($rest)*);
  };
  (@arg $name:ident, $ret:ty, $body:block, [$($params:tt)*], [$($binds:tt)*], $arg:ident: $ty:ty, $($rest:tt)*) => {
    export!(@arg $name, $ret, $body, [$($params)* $arg: $ty,], [$($binds)*], $($rest)*);
  };
  (@arg $name:ident, $ret:ty, $body:block, [$($params:tt)*], [$($binds:tt)*], $(,)*) => {
    #[no_mangle]
    pub unsafe extern "C" fn $name($($params)*) -> $ret {
      $($binds)*
      $body
    }
  };
}

pub(crate) use export;
