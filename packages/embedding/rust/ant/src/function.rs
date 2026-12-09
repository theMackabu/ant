use std::any::Any;
use std::ffi::c_void;
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::rc::Rc;

use crate::error::{Error, Result};
use crate::isolate::{Isolate, State};
use crate::sys;
use crate::value::Value;

pub struct Call<'a> {
    js: &'a Isolate,
    raw: &'a sys::ant_embed_call_t,
}

impl<'a> Call<'a> {
    pub fn isolate(&self) -> &'a Isolate {
        self.js
    }

    pub fn this(&self) -> Value<'a> {
        Value::from_raw(self.js, self.raw.this_value)
    }

    pub fn new_target(&self) -> Value<'a> {
        Value::from_raw(self.js, self.raw.new_target)
    }

    pub fn is_construct(&self) -> bool {
        !self.new_target().is_undefined()
    }

    pub fn len(&self) -> usize {
        self.raw.nargs
    }

    pub fn is_empty(&self) -> bool {
        self.raw.nargs == 0
    }

    pub fn arg(&self, index: usize) -> Value<'a> {
        if index >= self.raw.nargs {
            return self.js.undefined();
        }
        Value::from_raw(self.js, unsafe { *self.raw.args.add(index) })
    }

    pub fn args(&self) -> Vec<Value<'a>> {
        (0..self.raw.nargs).map(|index| self.arg(index)).collect()
    }
}

pub(crate) struct Binding<F> {
    state: Rc<State>,
    function: F,
}

pub(crate) fn panic_message(payload: &(dyn Any + Send)) -> String {
    if let Some(text) = payload.downcast_ref::<&str>() {
        return format!("host function panicked: {text}");
    }
    if let Some(text) = payload.downcast_ref::<String>() {
        return format!("host function panicked: {text}");
    }
    String::from("host function panicked")
}

pub(crate) unsafe fn settle(
    js: &Isolate,
    outcome: std::thread::Result<Result<sys::ant_value_t>>,
    result: *mut sys::ant_value_t,
) -> bool {
    let (ok, raw) = match outcome {
        Ok(Ok(raw)) => (true, raw),
        Ok(Err(error)) => (false, error.into_raw(js)),
        Err(payload) => (false, Error::new(panic_message(payload.as_ref())).into_raw(js)),
    };
    *result = raw;
    ok
}

unsafe extern "C" fn trampoline<F>(
    _js: *mut sys::ant_t,
    call: *const sys::ant_embed_call_t,
    result: *mut sys::ant_value_t,
) -> bool
where
    F: for<'a> Fn(&Call<'a>) -> Result<Value<'a>> + 'static,
{
    let call = &*call;
    let binding = &*(call.data as *const Binding<F>);
    let view = Isolate::view(binding.state.clone());

    let outcome = catch_unwind(AssertUnwindSafe(|| {
        let info = Call { js: &view, raw: call };
        (binding.function)(&info).map(|value| value.as_raw())
    }));

    settle(&view, outcome, result)
}

unsafe extern "C" fn finalize<F>(data: *mut c_void) {
    drop(Box::from_raw(data as *mut Binding<F>));
}

pub(crate) fn create<'js, F>(js: &'js Isolate, name: &str, arity: u32, function: F) -> Value<'js>
where
    F: for<'a> Fn(&Call<'a>) -> Result<Value<'a>> + 'static,
{
    let binding = Box::into_raw(Box::new(Binding { state: js.state().clone(), function }));

    let raw = unsafe {
        sys::Ant_Embed_CreateFunction(
            js.raw(),
            name.as_ptr().cast(),
            name.len(),
            arity,
            Some(trampoline::<F>),
            binding.cast(),
            Some(finalize::<F>),
        )
    };

    Value::from_raw(js, raw)
}
