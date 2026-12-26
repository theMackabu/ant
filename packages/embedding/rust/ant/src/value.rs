use std::any::Any;
use std::fmt;
use std::rc::Rc;

use crate::error::{Error, Result};
use crate::isolate::{Isolate, State, EXTERNAL_TAG};
use crate::sys;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Type {
    Undefined,
    Null,
    Boolean,
    Number,
    BigInt,
    String,
    Symbol,
    Object,
    Function,
}

pub enum PromiseState<'js> {
    Pending,
    Fulfilled(Value<'js>),
    Rejected(Value<'js>),
}

pub struct Value<'js> {
    js: &'js Isolate,
    raw: sys::ant_value_t,
    handle: sys::ant_embed_handle_t,
}

pub struct Persistent {
    state: Rc<State>,
    raw: sys::ant_value_t,
    handle: sys::ant_embed_handle_t,
}

pub trait IntoValue<'js> {
    fn into_value(self, js: &'js Isolate) -> Value<'js>;
}

impl<'js> Value<'js> {
    pub(crate) fn from_raw(js: &'js Isolate, raw: sys::ant_value_t) -> Value<'js> {
        let handle = unsafe { sys::Ant_Embed_Retain(js.raw(), raw) };
        Value { js, raw, handle }
    }

    pub fn as_raw(&self) -> sys::ant_value_t {
        self.raw
    }

    pub fn isolate(&self) -> &'js Isolate {
        self.js
    }

    pub fn persist(&self) -> Persistent {
        let handle = unsafe { sys::Ant_Embed_Retain(self.js.raw(), self.raw) };
        Persistent { state: self.js.state().clone(), raw: self.raw, handle }
    }

    pub fn type_of(&self) -> Type {
        match unsafe { sys::Ant_Embed_TypeOf(self.raw) } {
            sys::ANT_EMBED_TYPE_NULL => Type::Null,
            sys::ANT_EMBED_TYPE_BOOLEAN => Type::Boolean,
            sys::ANT_EMBED_TYPE_NUMBER => Type::Number,
            sys::ANT_EMBED_TYPE_BIGINT => Type::BigInt,
            sys::ANT_EMBED_TYPE_STRING => Type::String,
            sys::ANT_EMBED_TYPE_SYMBOL => Type::Symbol,
            sys::ANT_EMBED_TYPE_OBJECT => Type::Object,
            sys::ANT_EMBED_TYPE_FUNCTION => Type::Function,
            _ => Type::Undefined,
        }
    }

    pub fn is_undefined(&self) -> bool {
        self.type_of() == Type::Undefined
    }

    pub fn is_null(&self) -> bool {
        self.type_of() == Type::Null
    }

    pub fn is_nullish(&self) -> bool {
        matches!(self.type_of(), Type::Undefined | Type::Null)
    }

    pub fn is_boolean(&self) -> bool {
        self.type_of() == Type::Boolean
    }

    pub fn is_number(&self) -> bool {
        self.type_of() == Type::Number
    }

    pub fn is_string(&self) -> bool {
        self.type_of() == Type::String
    }

    pub fn is_object(&self) -> bool {
        self.type_of() == Type::Object
    }

    pub fn is_function(&self) -> bool {
        self.type_of() == Type::Function
    }

    pub fn is_array(&self) -> bool {
        unsafe { sys::Ant_Embed_IsArray(self.raw) }
    }

    pub fn is_promise(&self) -> bool {
        unsafe { sys::Ant_Embed_IsPromise(self.raw) }
    }

    pub fn is_error(&self) -> bool {
        unsafe { sys::Ant_Embed_IsError(self.raw) }
    }

    pub fn is_proxy(&self) -> bool {
        unsafe { sys::Ant_Embed_IsProxy(self.raw) }
    }

    pub fn is_interrupt(&self) -> bool {
        unsafe { sys::Ant_Embed_IsInterrupt(self.raw) }
    }

    pub fn is_heap_limit(&self) -> bool {
        unsafe { sys::Ant_Embed_IsHeapLimit(self.js.raw(), self.raw) }
    }

    pub fn truthy(&self) -> bool {
        unsafe { sys::Ant_Embed_ToBoolean(self.js.raw(), self.raw) }
    }

    pub fn as_bool(&self) -> Option<bool> {
        self.is_boolean().then(|| self.truthy())
    }

    pub fn as_number(&self) -> Option<f64> {
        self.is_number().then(|| unsafe { sys::Ant_Embed_AsNumber(self.raw) })
    }

    pub fn as_string(&self) -> Option<String> {
        let mut len = 0;
        let data = unsafe { sys::Ant_Embed_StringData(self.js.raw(), self.raw, &mut len) };
        if data.is_null() {
            return None;
        }
        let bytes = unsafe { std::slice::from_raw_parts(data.cast::<u8>(), len) };
        Some(String::from_utf8_lossy(bytes).into_owned())
    }

    pub fn to_number(&self) -> Result<f64> {
        let mut number = 0.0;
        let mut out = 0;
        if unsafe { sys::Ant_Embed_ToNumber(self.js.raw(), self.raw, &mut number, &mut out) } {
            Ok(number)
        } else {
            Err(Error::from_thrown(self.js, out))
        }
    }

    pub fn coerce_string(&self) -> Result<String> {
        let mut out = 0;
        let ok = unsafe { sys::Ant_Embed_ToString(self.js.raw(), self.raw, &mut out) };
        Ok(self.js.finish(ok, out)?.as_string().unwrap_or_default())
    }

    pub fn inspect(&self) -> Result<String> {
        let mut out = 0;
        let ok = unsafe { sys::Ant_Embed_Inspect(self.js.raw(), self.raw, &mut out) };
        Ok(self.js.finish(ok, out)?.as_string().unwrap_or_default())
    }

    pub fn strict_equals(&self, other: &Value<'js>) -> bool {
        unsafe { sys::Ant_Embed_StrictEquals(self.js.raw(), self.raw, self.js.check(other)) }
    }

    pub fn get(&self, key: &str) -> Result<Value<'js>> {
        let mut out = 0;
        let ok = unsafe { sys::Ant_Embed_Get(self.js.raw(), self.raw, key.as_ptr().cast(), key.len(), &mut out) };
        self.js.finish(ok, out)
    }

    pub fn set(&self, key: &str, value: impl IntoValue<'js>) -> Result<()> {
        let value = value.into_value(self.js);
        let mut out = 0;
        let ok = unsafe {
            sys::Ant_Embed_Set(self.js.raw(), self.raw, key.as_ptr().cast(), key.len(), value.raw, &mut out)
        };
        self.js.finish(ok, out).map(drop)
    }

    pub fn has(&self, key: &str) -> Result<bool> {
        let mut out = 0;
        let ok = unsafe { sys::Ant_Embed_Has(self.js.raw(), self.raw, key.as_ptr().cast(), key.len(), &mut out) };
        Ok(self.js.finish(ok, out)?.truthy())
    }

    pub fn delete(&self, key: &str) -> Result<bool> {
        let mut out = 0;
        let ok = unsafe { sys::Ant_Embed_Delete(self.js.raw(), self.raw, key.as_ptr().cast(), key.len(), &mut out) };
        Ok(self.js.finish(ok, out)?.truthy())
    }

    pub fn get_value(&self, key: &Value<'js>) -> Result<Value<'js>> {
        let mut out = 0;
        let ok = unsafe { sys::Ant_Embed_GetValue(self.js.raw(), self.raw, self.js.check(key), &mut out) };
        self.js.finish(ok, out)
    }

    pub fn set_value(&self, key: &Value<'js>, value: impl IntoValue<'js>) -> Result<()> {
        let value = value.into_value(self.js);
        let mut out = 0;
        let ok = unsafe { sys::Ant_Embed_SetValue(self.js.raw(), self.raw, self.js.check(key), value.raw, &mut out) };
        self.js.finish(ok, out).map(drop)
    }

    pub fn has_value(&self, key: &Value<'js>) -> Result<bool> {
        let mut out = 0;
        let ok = unsafe { sys::Ant_Embed_HasValue(self.js.raw(), self.raw, self.js.check(key), &mut out) };
        Ok(self.js.finish(ok, out)?.truthy())
    }

    pub fn delete_value(&self, key: &Value<'js>) -> Result<bool> {
        let mut out = 0;
        let ok = unsafe { sys::Ant_Embed_DeleteValue(self.js.raw(), self.raw, self.js.check(key), &mut out) };
        Ok(self.js.finish(ok, out)?.truthy())
    }

    pub fn get_index(&self, index: u32) -> Result<Value<'js>> {
        let mut out = 0;
        let ok = unsafe { sys::Ant_Embed_GetIndex(self.js.raw(), self.raw, index, &mut out) };
        self.js.finish(ok, out)
    }

    pub fn set_index(&self, index: u32, value: impl IntoValue<'js>) -> Result<()> {
        let value = value.into_value(self.js);
        let mut out = 0;
        let ok = unsafe { sys::Ant_Embed_SetIndex(self.js.raw(), self.raw, index, value.raw, &mut out) };
        self.js.finish(ok, out).map(drop)
    }

    pub fn keys(&self) -> Result<Vec<String>> {
        let mut out = 0;
        let ok = unsafe { sys::Ant_Embed_Keys(self.js.raw(), self.raw, &mut out) };
        let keys = self.js.finish(ok, out)?;
        (0..keys.len() as u32).map(|index| keys.get_index(index)?.coerce_string()).collect()
    }

    pub fn len(&self) -> usize {
        unsafe { sys::Ant_Embed_ArrayLength(self.js.raw(), self.raw) }
    }

    pub fn is_empty(&self) -> bool {
        self.len() == 0
    }

    pub fn push(&self, value: impl IntoValue<'js>) {
        let value = value.into_value(self.js);
        unsafe { sys::Ant_Embed_ArrayPush(self.js.raw(), self.raw, value.raw) }
    }

    pub fn to_vec(&self) -> Result<Vec<Value<'js>>> {
        (0..self.len() as u32).map(|index| self.get_index(index)).collect()
    }

    pub fn call(&self, this: Option<&Value<'js>>, args: &[&Value<'js>]) -> Result<Value<'js>> {
        let this = this.map_or_else(|| unsafe { sys::Ant_Embed_Undefined() }, |value| self.js.check(value));
        let raws: Vec<sys::ant_value_t> = args.iter().map(|arg| self.js.check(arg)).collect();
        let mut out = 0;
        let ok = unsafe { sys::Ant_Embed_Call(self.js.raw(), self.raw, this, raws.as_ptr(), raws.len(), &mut out) };
        self.js.finish(ok, out)
    }

    pub fn call_method(&self, name: &str, args: &[&Value<'js>]) -> Result<Value<'js>> {
        self.get(name)?.call(Some(self), args)
    }

    pub fn construct(&self, args: &[&Value<'js>]) -> Result<Value<'js>> {
        let raws: Vec<sys::ant_value_t> = args.iter().map(|arg| self.js.check(arg)).collect();
        let mut out = 0;
        let ok = unsafe { sys::Ant_Embed_Construct(self.js.raw(), self.raw, raws.as_ptr(), raws.len(), &mut out) };
        self.js.finish(ok, out)
    }

    pub fn external<T: Any>(&self) -> Option<&T> {
        let tag = std::ptr::addr_of!(EXTERNAL_TAG).cast();
        let data = unsafe { sys::Ant_Embed_ExternalData(self.raw, tag) } as *const Box<dyn Any>;
        unsafe { data.as_ref() }?.downcast_ref::<T>()
    }

    pub fn resolve(&self, value: impl IntoValue<'js>) {
        let value = value.into_value(self.js);
        unsafe { sys::Ant_Embed_ResolvePromise(self.js.raw(), self.raw, value.raw) }
    }

    pub fn reject(&self, value: impl IntoValue<'js>) {
        let value = value.into_value(self.js);
        unsafe { sys::Ant_Embed_RejectPromise(self.js.raw(), self.raw, value.raw) }
    }

    pub fn promise_state(&self) -> Option<PromiseState<'js>> {
        let mut out = 0;
        match unsafe { sys::Ant_Embed_PromiseState(self.js.raw(), self.raw, &mut out) } {
            sys::ANT_EMBED_PROMISE_PENDING => Some(PromiseState::Pending),
            sys::ANT_EMBED_PROMISE_FULFILLED => Some(PromiseState::Fulfilled(Value::from_raw(self.js, out))),
            sys::ANT_EMBED_PROMISE_REJECTED => Some(PromiseState::Rejected(Value::from_raw(self.js, out))),
            _ => None,
        }
    }

    /// Rejection diagnostics, preserving a saved exception record when available.
    /// No stack is invented for ordinary values passed to `Promise.reject`.
    pub fn rejection_error(&self) -> Option<Error> {
        let state = unsafe { sys::Ant_Embed_PromiseState(self.js.raw(), self.raw, std::ptr::null_mut()) };
        if state != sys::ANT_EMBED_PROMISE_REJECTED {
            return None;
        }
        Some(Error::from_thrown(self.js, unsafe { sys::Ant_Embed_PromiseException(self.js.raw(), self.raw) }))
    }
}

impl Clone for Value<'_> {
    fn clone(&self) -> Self {
        Value::from_raw(self.js, self.raw)
    }
}

impl Drop for Value<'_> {
    fn drop(&mut self) {
        if self.handle != 0 {
            unsafe { sys::Ant_Embed_Release(self.js.raw(), self.handle) }
        }
    }
}

impl fmt::Display for Value<'_> {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self.coerce_string() {
            Ok(text) => f.write_str(&text),
            Err(error) => write!(f, "<{error}>"),
        }
    }
}

impl fmt::Debug for Value<'_> {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self.inspect() {
            Ok(text) => f.write_str(&text),
            Err(error) => write!(f, "<{error}>"),
        }
    }
}

impl Persistent {
    pub fn get<'js>(&self, js: &'js Isolate) -> Option<Value<'js>> {
        let alive = !self.state.raw.get().is_null() && Rc::ptr_eq(&self.state, js.state());
        alive.then(|| Value::from_raw(js, self.raw))
    }
}

impl Clone for Persistent {
    fn clone(&self) -> Self {
        let raw = self.state.raw.get();
        let handle = if raw.is_null() { 0 } else { unsafe { sys::Ant_Embed_Retain(raw, self.raw) } };
        Persistent { state: self.state.clone(), raw: self.raw, handle }
    }
}

impl Drop for Persistent {
    fn drop(&mut self) {
        let raw = self.state.raw.get();
        if self.handle != 0 && !raw.is_null() {
            unsafe { sys::Ant_Embed_Release(raw, self.handle) }
        }
    }
}

impl<'js> IntoValue<'js> for Value<'js> {
    fn into_value(self, js: &'js Isolate) -> Value<'js> {
        js.check(&self);
        self
    }
}

impl<'js> IntoValue<'js> for &Value<'js> {
    fn into_value(self, js: &'js Isolate) -> Value<'js> {
        js.check(self);
        self.clone()
    }
}

impl<'js> IntoValue<'js> for () {
    fn into_value(self, js: &'js Isolate) -> Value<'js> {
        js.undefined()
    }
}

impl<'js> IntoValue<'js> for bool {
    fn into_value(self, js: &'js Isolate) -> Value<'js> {
        js.boolean(self)
    }
}

impl<'js> IntoValue<'js> for f64 {
    fn into_value(self, js: &'js Isolate) -> Value<'js> {
        js.number(self)
    }
}

impl<'js> IntoValue<'js> for f32 {
    fn into_value(self, js: &'js Isolate) -> Value<'js> {
        js.number(self.into())
    }
}

impl<'js> IntoValue<'js> for i32 {
    fn into_value(self, js: &'js Isolate) -> Value<'js> {
        js.number(self.into())
    }
}

impl<'js> IntoValue<'js> for u32 {
    fn into_value(self, js: &'js Isolate) -> Value<'js> {
        js.number(self.into())
    }
}

impl<'js> IntoValue<'js> for &str {
    fn into_value(self, js: &'js Isolate) -> Value<'js> {
        js.string(self)
    }
}

impl<'js> IntoValue<'js> for String {
    fn into_value(self, js: &'js Isolate) -> Value<'js> {
        js.string(&self)
    }
}

impl<'js> IntoValue<'js> for &String {
    fn into_value(self, js: &'js Isolate) -> Value<'js> {
        js.string(self)
    }
}

impl<'js, T: IntoValue<'js>> IntoValue<'js> for Option<T> {
    fn into_value(self, js: &'js Isolate) -> Value<'js> {
        match self {
            Some(value) => value.into_value(js),
            None => js.null(),
        }
    }
}
