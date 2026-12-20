use std::any::Any;
use std::cell::{Cell, RefCell};
use std::ffi::{c_char, c_void, CStr, CString};
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::ptr;
use std::rc::Rc;

use crate::error::{Error, ErrorKind, Result};
use crate::function::{self, Call};
use crate::interrupt::InterruptHandle;
use crate::module::{self, ModuleLoader};
use crate::sys;
use crate::value::{IntoValue, Value};

#[derive(Clone, Debug, Default)]
pub struct Options {
    pub bare: bool,
    pub interruptible: bool,
    pub heap_limit: usize,
    pub args: Vec<String>,
}

type UncaughtHandler = dyn for<'a> Fn(&'a Isolate, Option<Value<'a>>, Value<'a>);

pub(crate) struct State {
    pub(crate) raw: Cell<*mut sys::ant_t>,
    pub(crate) loader: RefCell<Option<Box<dyn ModuleLoader>>>,
    uncaught: RefCell<Option<Rc<UncaughtHandler>>>,
    interrupt: InterruptHandle,
    args: Vec<CString>,
    argv: RefCell<Vec<*mut c_char>>,
}

pub struct Isolate {
    state: Rc<State>,
    owner: bool,
}

pub(crate) static EXTERNAL_TAG: u8 = 0;

unsafe extern "C" fn finalize_external(data: *mut c_void) {
    drop(Box::from_raw(data as *mut Box<dyn Any>));
}

unsafe extern "C" fn uncaught(
    _js: *mut sys::ant_t,
    promise: sys::ant_value_t,
    reason: sys::ant_value_t,
    data: *mut c_void,
) {
    let state = data as *const State;
    Rc::increment_strong_count(state);
    let js = Isolate::view(Rc::from_raw(state));

    let _ = catch_unwind(AssertUnwindSafe(|| {
        let Some(handler) = js.state.uncaught.borrow().clone() else {
            return;
        };
        let promise = Value::from_raw(&js, promise);
        handler(&js, (!promise.is_undefined()).then_some(promise), Value::from_raw(&js, reason));
    }));
}

impl Isolate {
    pub fn new() -> Result<Isolate> {
        Isolate::with_options(Options::default())
    }

    pub fn bare() -> Result<Isolate> {
        Isolate::with_options(Options { bare: true, ..Options::default() })
    }

    pub fn interruptible() -> Result<Isolate> {
        Isolate::with_options(Options { interruptible: true, ..Options::default() })
    }

    pub fn with_options(options: Options) -> Result<Isolate> {
        let mut flags = 0;
        if options.bare {
            flags |= sys::ANT_EMBED_BARE;
        }
        if options.interruptible {
            flags |= sys::ANT_EMBED_INTERRUPTIBLE;
        }

        let args = options
            .args
            .iter()
            .map(|arg| CString::new(arg.as_str()))
            .collect::<std::result::Result<Vec<_>, _>>()
            .map_err(|_| Error::new("isolate arguments must not contain NUL bytes"))?;

        let state = Rc::new(State {
            raw: Cell::new(ptr::null_mut()),
            loader: RefCell::new(None),
            uncaught: RefCell::new(None),
            interrupt: InterruptHandle::new(),
            args,
            argv: RefCell::new(Vec::new()),
        });

        let mut argv = state.argv.borrow_mut();
        argv.extend(state.args.iter().map(|arg| arg.as_ptr() as *mut c_char));
        argv.push(ptr::null_mut());

        let raw = unsafe {
            sys::Ant_Embed_Create(&sys::ant_embed_options_t {
                flags,
                argc: state.args.len() as i32,
                argv: argv.as_mut_ptr(),
                stack_base: ptr::null_mut(),
                stack_limit: 0,
                heap_limit: options.heap_limit,
            })
        };

        drop(argv);
        if raw.is_null() {
            return Err(Error::new("failed to create an isolate"));
        }

        state.raw.set(raw);
        state.interrupt.attach(raw);
        Ok(Isolate { state, owner: true })
    }

    pub fn version() -> &'static str {
        unsafe { CStr::from_ptr(sys::Ant_Embed_Version()) }.to_str().unwrap_or("")
    }

    pub(crate) fn view(state: Rc<State>) -> Isolate {
        Isolate { state, owner: false }
    }

    pub(crate) fn state(&self) -> &Rc<State> {
        &self.state
    }

    pub(crate) fn same(&self, other: &Isolate) -> bool {
        Rc::ptr_eq(&self.state, &other.state)
    }

    pub(crate) fn finish(&self, ok: bool, out: sys::ant_value_t) -> Result<Value<'_>> {
        if ok {
            Ok(Value::from_raw(self, out))
        } else {
            Err(Error::from_thrown(self, out))
        }
    }

    pub fn raw(&self) -> *mut sys::ant_t {
        self.state.raw.get()
    }

    pub fn global(&self) -> Value<'_> {
        Value::from_raw(self, unsafe { sys::Ant_Embed_Global(self.raw()) })
    }

    pub fn undefined(&self) -> Value<'_> {
        Value::from_raw(self, unsafe { sys::Ant_Embed_Undefined() })
    }

    pub fn null(&self) -> Value<'_> {
        Value::from_raw(self, unsafe { sys::Ant_Embed_Null() })
    }

    pub fn boolean(&self, value: bool) -> Value<'_> {
        Value::from_raw(self, unsafe { sys::Ant_Embed_FromBoolean(value) })
    }

    pub fn number(&self, value: f64) -> Value<'_> {
        Value::from_raw(self, unsafe { sys::Ant_Embed_FromNumber(value) })
    }

    pub fn string(&self, text: &str) -> Value<'_> {
        Value::from_raw(self, unsafe { sys::Ant_Embed_CreateString(self.raw(), text.as_ptr().cast(), text.len()) })
    }

    pub fn object(&self) -> Value<'_> {
        Value::from_raw(self, unsafe { sys::Ant_Embed_CreateObject(self.raw()) })
    }

    pub fn array(&self) -> Value<'_> {
        Value::from_raw(self, unsafe { sys::Ant_Embed_CreateArray(self.raw()) })
    }

    pub fn promise(&self) -> Value<'_> {
        Value::from_raw(self, unsafe { sys::Ant_Embed_CreatePromise(self.raw()) })
    }

    pub fn error(&self, kind: ErrorKind, message: &str) -> Value<'_> {
        Value::from_raw(self, unsafe {
            sys::Ant_Embed_CreateError(self.raw(), kind.raw(), message.as_ptr().cast(), message.len())
        })
    }

    pub fn value<'js>(&'js self, value: impl IntoValue<'js>) -> Value<'js> {
        value.into_value(self)
    }

    pub fn function<F>(&self, name: &str, arity: u32, function: F) -> Value<'_>
    where
        F: for<'a> Fn(&Call<'a>) -> Result<Value<'a>> + 'static,
    {
        function::create(self, name, arity, function)
    }

    pub fn external<T: Any>(&self, data: T) -> Value<'_> {
        let boxed: *mut Box<dyn Any> = Box::into_raw(Box::new(Box::new(data)));
        let tag = ptr::addr_of!(EXTERNAL_TAG).cast();
        let raw = unsafe { sys::Ant_Embed_CreateExternal(self.raw(), tag, boxed.cast(), Some(finalize_external)) };
        Value::from_raw(self, raw)
    }

    pub fn eval(&self, source: &str) -> Result<Value<'_>> {
        let mut out = 0;
        let ok = unsafe { sys::Ant_Embed_Eval(self.raw(), source.as_ptr().cast(), source.len(), &mut out) };
        self.finish(ok, out)
    }

    pub fn eval_module(&self, name: &str, source: &str) -> Result<Value<'_>> {
        let mut out = 0;
        let ok = unsafe {
            sys::Ant_Embed_EvalModule(
                self.raw(),
                name.as_ptr().cast(),
                name.len(),
                source.as_ptr().cast(),
                source.len(),
                &mut out,
            )
        };
        self.finish(ok, out)
    }

    pub fn import(&self, specifier: &str) -> Result<Value<'_>> {
        let mut out = 0;
        let ok = unsafe { sys::Ant_Embed_Import(self.raw(), specifier.as_ptr().cast(), specifier.len(), &mut out) };
        self.finish(ok, out)
    }

    pub fn init_web_globals(&self) -> Result<()> {
        if unsafe { sys::Ant_Embed_InitWebGlobals(self.raw()) } {
            Ok(())
        } else {
            Err(Error::new("failed to initialize web globals"))
        }
    }

    pub fn get_builtin_module(&self, specifier: &str) -> Result<Value<'_>> {
        let mut out = 0;
        let ok = unsafe {
            sys::Ant_Embed_GetBuiltinModule(self.raw(), specifier.as_ptr().cast(), specifier.len(), &mut out)
        };
        self.finish(ok, out)
    }

    pub fn register_module(&self, specifier: &str, source: &str) -> Result<()> {
        let ok = unsafe {
            sys::Ant_Embed_RegisterModule(
                self.raw(),
                specifier.as_ptr().cast(),
                specifier.len(),
                source.as_ptr().cast(),
                source.len(),
            )
        };
        if ok {
            Ok(())
        } else {
            Err(Error::new(format!("module specifier '{specifier}' is invalid or already taken")))
        }
    }

    pub fn set_module_loader(&self, loader: impl ModuleLoader) {
        *self.state.loader.borrow_mut() = Some(Box::new(loader));
        let data = Rc::as_ptr(&self.state) as *mut c_void;
        unsafe { sys::Ant_Embed_SetModuleLoader(self.raw(), Some(module::resolve), Some(module::load), data) };
    }

    pub fn set_uncaught_handler<F>(&self, handler: F)
    where
        F: for<'a> Fn(&'a Isolate, Option<Value<'a>>, Value<'a>) + 'static,
    {
        let previous = self.state.uncaught.replace(Some(Rc::new(handler)));
        let data = Rc::as_ptr(&self.state) as *mut c_void;
        unsafe { sys::Ant_Embed_SetUncaughtHandler(self.raw(), Some(uncaught), data) };
        drop(previous);
    }

    pub fn clear_uncaught_handler(&self) {
        unsafe { sys::Ant_Embed_SetUncaughtHandler(self.raw(), None, ptr::null_mut()) };
        let previous = self.state.uncaught.take();
        drop(previous);
    }

    pub fn wait<'js>(&'js self, value: &Value<'js>) -> Result<Value<'js>> {
        let mut out = 0;
        let ok = unsafe { sys::Ant_Embed_Await(self.raw(), self.check(value), &mut out) };
        self.finish(ok, out)
    }

    pub fn run_microtasks(&self) {
        unsafe { sys::Ant_Embed_RunMicrotasks(self.raw()) }
    }

    pub fn run_loop(&self) {
        unsafe { sys::Ant_Embed_RunLoop(self.raw()) }
    }

    pub fn poll(&self) -> bool {
        unsafe { sys::Ant_Embed_Poll(self.raw()) }
    }

    pub fn collect_garbage(&self) {
        unsafe { sys::Ant_Embed_CollectGarbage(self.raw()) }
    }

    pub fn interrupt_handle(&self) -> InterruptHandle {
        self.state.interrupt.clone()
    }

    pub fn clear_interrupt(&self) {
        unsafe { sys::Ant_Embed_ClearInterrupt(self.raw()) }
    }

    pub(crate) fn check(&self, value: &Value<'_>) -> sys::ant_value_t {
        assert!(self.same(value.isolate()), "value belongs to another isolate");
        value.as_raw()
    }
}

impl Drop for Isolate {
    fn drop(&mut self) {
        if !self.owner {
            return;
        }
        self.state.interrupt.detach();
        unsafe { sys::Ant_Embed_Destroy(self.raw()) };
        self.state.raw.set(ptr::null_mut());
        self.state.loader.borrow_mut().take();
        self.state.uncaught.borrow_mut().take();
    }
}
