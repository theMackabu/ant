use std::fmt;

use crate::isolate::Isolate;
use crate::sys;
use crate::value::{Persistent, Value};

pub type Result<T> = std::result::Result<T, Error>;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ErrorKind {
    Error,
    Type,
    Syntax,
    Reference,
    Range,
}

impl ErrorKind {
    pub(crate) fn raw(self) -> sys::ant_embed_error_t {
        match self {
            ErrorKind::Error => sys::ANT_EMBED_ERROR_GENERIC,
            ErrorKind::Type => sys::ANT_EMBED_ERROR_TYPE,
            ErrorKind::Syntax => sys::ANT_EMBED_ERROR_SYNTAX,
            ErrorKind::Reference => sys::ANT_EMBED_ERROR_REFERENCE,
            ErrorKind::Range => sys::ANT_EMBED_ERROR_RANGE,
        }
    }
}

pub struct Error {
    kind: ErrorKind,
    message: String,
    thrown: Option<Persistent>,
    interrupt: bool,
    heap_limit: bool,
}

impl Error {
    pub fn new(message: impl Into<String>) -> Error {
        Error::with_kind(ErrorKind::Error, message)
    }

    pub fn type_error(message: impl Into<String>) -> Error {
        Error::with_kind(ErrorKind::Type, message)
    }

    pub fn range_error(message: impl Into<String>) -> Error {
        Error::with_kind(ErrorKind::Range, message)
    }

    pub fn with_kind(kind: ErrorKind, message: impl Into<String>) -> Error {
        Error { kind, message: message.into(), thrown: None, interrupt: false, heap_limit: false }
    }

    pub fn throw(value: &Value<'_>) -> Error {
        Error {
            kind: ErrorKind::Error,
            message: describe(value),
            thrown: Some(value.persist()),
            interrupt: value.is_interrupt(),
            heap_limit: value.is_heap_limit(),
        }
    }

    pub fn kind(&self) -> ErrorKind {
        self.kind
    }

    pub fn message(&self) -> &str {
        &self.message
    }

    pub fn is_thrown(&self) -> bool {
        self.thrown.is_some()
    }

    pub fn is_interrupt(&self) -> bool {
        self.interrupt
    }

    pub fn is_heap_limit(&self) -> bool {
        self.heap_limit
    }

    pub fn value<'js>(&self, js: &'js Isolate) -> Option<Value<'js>> {
        self.thrown.as_ref()?.get(js)
    }

    pub(crate) fn from_thrown(js: &Isolate, raw: sys::ant_value_t) -> Error {
        Error::throw(&Value::from_raw(js, raw))
    }

    pub(crate) fn into_raw(self, js: &Isolate) -> sys::ant_value_t {
        if let Some(value) = self.value(js) {
            return value.as_raw();
        }
        unsafe { sys::Ant_Embed_CreateError(js.raw(), self.kind.raw(), self.message.as_ptr().cast(), self.message.len()) }
    }
}

fn describe(value: &Value<'_>) -> String {
    let js = value.isolate();
    let mut out = 0;
    if unsafe { sys::Ant_Embed_ToString(js.raw(), value.as_raw(), &mut out) } {
        if let Some(text) = Value::from_raw(js, out).as_string() {
            return text;
        }
    }
    String::from("uncaught exception")
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(&self.message)
    }
}

impl fmt::Debug for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.debug_struct("Error")
            .field("kind", &self.kind)
            .field("message", &self.message)
            .field("thrown", &self.thrown.is_some())
            .field("interrupt", &self.interrupt)
            .field("heap_limit", &self.heap_limit)
            .finish()
    }
}

impl std::error::Error for Error {}
