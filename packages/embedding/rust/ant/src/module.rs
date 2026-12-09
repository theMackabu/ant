use std::ffi::{c_char, c_void, CStr};
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::rc::Rc;

use crate::error::{Error, Result};
use crate::function::settle;
use crate::isolate::{Isolate, State};
use crate::sys;
use crate::value::Value;

pub trait ModuleLoader: 'static {
    fn resolve<'js>(&self, js: &'js Isolate, specifier: &str, referrer: &str) -> Result<Option<Value<'js>>>;
    fn load<'js>(&self, js: &'js Isolate, key: &str) -> Result<Value<'js>>;
}

unsafe fn view(data: *mut c_void) -> Isolate {
    let state = data as *const State;
    Rc::increment_strong_count(state);
    Isolate::view(Rc::from_raw(state))
}

unsafe fn text<'a>(pointer: *const c_char) -> std::borrow::Cow<'a, str> {
    if pointer.is_null() {
        return std::borrow::Cow::Borrowed("");
    }
    CStr::from_ptr(pointer).to_string_lossy()
}

fn with_loader<T>(js: &Isolate, run: impl FnOnce(&dyn ModuleLoader) -> Result<T>) -> Result<T> {
    let loader = js.state().loader.try_borrow().map_err(|_| Error::new("module loader is being replaced"))?;
    match loader.as_deref() {
        Some(loader) => run(loader),
        None => Err(Error::new("no module loader is installed")),
    }
}

pub(crate) unsafe extern "C" fn resolve(
    _js: *mut sys::ant_t,
    specifier: *const c_char,
    referrer: *const c_char,
    data: *mut c_void,
    result: *mut sys::ant_value_t,
) -> bool {
    let js = view(data);
    let specifier = text(specifier);
    let referrer = text(referrer);

    let outcome = catch_unwind(AssertUnwindSafe(|| {
        with_loader(&js, |loader| {
            let resolved = loader.resolve(&js, &specifier, &referrer)?;
            Ok(resolved.map_or_else(|| js.undefined().as_raw(), |value| value.as_raw()))
        })
    }));

    settle(&js, outcome, result)
}

pub(crate) unsafe extern "C" fn load(
    _js: *mut sys::ant_t,
    key: *const c_char,
    data: *mut c_void,
    result: *mut sys::ant_value_t,
) -> bool {
    let js = view(data);
    let key = text(key);

    let outcome = catch_unwind(AssertUnwindSafe(|| {
        with_loader(&js, |loader| loader.load(&js, &key).map(|value| value.as_raw()))
    }));

    settle(&js, outcome, result)
}
