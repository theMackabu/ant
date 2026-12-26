use std::fmt;

use crate::isolate::Isolate;
use crate::sys;
use crate::value::{Persistent, Value};

pub type Result<T> = std::result::Result<T, Error>;

/// A saved JavaScript frame. Coordinates are one-based; zero means unavailable.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct StackFrame {
    pub function_name: String,
    pub file_name: String,
    pub line: u32,
    /// UTF-16 column, suitable for source-map lookup after subtracting one.
    pub column: u32,
    pub is_constructor: bool,
}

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
    frames: Vec<StackFrame>,
    diagnostics_truncated: bool,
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
        Error {
            kind,
            message: message.into(),
            thrown: None,
            interrupt: false,
            heap_limit: false,
            frames: Vec::new(),
            diagnostics_truncated: false,
        }
    }

    pub fn throw(value: &Value<'_>) -> Error {
        Error::from_thrown(value.isolate(), value.as_raw())
    }

    pub fn kind(&self) -> ErrorKind {
        self.kind
    }

    pub fn message(&self) -> &str {
        &self.message
    }

    /// Saved frames, newest first. Extraction never reads JavaScript's `.stack`.
    pub fn frames(&self) -> &[StackFrame] {
        &self.frames
    }

    /// True when the native snapshot exceeded its limits or could not allocate.
    pub fn diagnostics_truncated(&self) -> bool {
        self.diagnostics_truncated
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
        let exception = self.thrown.as_ref()?.get(js)?;
        Some(Value::from_raw(js, unsafe { sys::Ant_Embed_ExceptionValue(js.raw(), exception.as_raw()) }))
    }

    pub(crate) fn from_thrown(js: &Isolate, raw: sys::ant_value_t) -> Error {
        let exception = Value::from_raw(js, raw);
        let value = Value::from_raw(js, unsafe { sys::Ant_Embed_ExceptionValue(js.raw(), raw) });
        let mut error = Error::new("uncaught exception");
        error.thrown = Some(exception.persist());
        error.interrupt = value.is_interrupt();
        error.heap_limit = value.is_heap_limit();
        let snapshot = unsafe { sys::Ant_Embed_CaptureDiagnostics(js.raw(), raw) };
        if let Some(diagnostics) = unsafe { snapshot.as_ref() } {
            error.message = copy_text(diagnostics.message, diagnostics.message_len);
            for frame in unsafe { std::slice::from_raw_parts(diagnostics.frames, diagnostics.frame_count) } {
                error.frames.push(StackFrame {
                    function_name: copy_text(frame.function_name, frame.function_name_len),
                    file_name: copy_text(frame.file_name, frame.file_name_len),
                    line: frame.line,
                    column: frame.column,
                    is_constructor: frame.is_constructor,
                });
            }
            error.diagnostics_truncated = diagnostics.truncated;
            unsafe { sys::Ant_Embed_FreeDiagnostics(snapshot) };
        } else {
            error.diagnostics_truncated = true;
        }
        error
    }

    pub(crate) fn into_raw(self, js: &Isolate) -> sys::ant_value_t {
        if let Some(value) = self.thrown.as_ref().and_then(|value| value.get(js)) {
            return value.as_raw();
        }
        unsafe { sys::Ant_Embed_CreateError(js.raw(), self.kind.raw(), self.message.as_ptr().cast(), self.message.len()) }
    }
}

fn copy_text(data: *const std::ffi::c_char, len: usize) -> String {
    let bytes = unsafe { std::slice::from_raw_parts(data.cast::<u8>(), len) };
    String::from_utf8_lossy(bytes).into_owned()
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
            .field("frames", &self.frames)
            .field("diagnostics_truncated", &self.diagnostics_truncated)
            .finish()
    }
}

impl std::error::Error for Error {}
