from __future__ import annotations

import ctypes
import json
import os
import threading
from ctypes import (
    CFUNCTYPE,
    POINTER,
    Structure,
    c_bool,
    c_char_p,
    c_double,
    c_int,
    c_size_t,
    c_uint32,
    c_uint64,
    c_void_p,
)
from typing import Any, Dict, Optional, Sequence, Tuple, Union

PathLike = Union[str, "os.PathLike[str]"]


class LibraryError(RuntimeError):
    pass


class CallInfo(Structure):
    _fields_ = [
        ("this_value", c_uint64),
        ("new_target", c_uint64),
        ("args", POINTER(c_uint64)),
        ("nargs", c_size_t),
        ("data", c_void_p),
    ]


class StackFrame(Structure):
    _fields_ = [
        ("function_name", c_void_p),
        ("function_name_len", c_size_t),
        ("file_name", c_void_p),
        ("file_name_len", c_size_t),
        ("line", c_uint32),
        ("column", c_uint32),
        ("is_constructor", c_bool),
    ]


class Diagnostics(Structure):
    _fields_ = [
        ("message", c_void_p),
        ("message_len", c_size_t),
        ("frames", POINTER(StackFrame)),
        ("frame_count", c_size_t),
        ("truncated", c_bool),
    ]


class Options(Structure):
    _fields_ = [
        ("flags", c_uint32),
        ("argc", c_int),
        ("argv", POINTER(c_char_p)),
        ("stack_base", c_void_p),
        ("stack_limit", c_size_t),
        ("heap_limit", c_size_t),
    ]


BARE = 1
INTERRUPTIBLE = 2
WEB = 4
EXCEPTION_RECORDS = 8

FunctionFn = CFUNCTYPE(c_bool, c_void_p, POINTER(CallInfo), POINTER(c_uint64))
ResolveFn = CFUNCTYPE(c_bool, c_void_p, c_char_p, c_char_p, c_void_p, POINTER(c_uint64))
LoadFn = CFUNCTYPE(c_bool, c_void_p, c_char_p, c_void_p, POINTER(c_uint64))
FinalizeFn = CFUNCTYPE(None, c_void_p)
UncaughtFn = CFUNCTYPE(None, c_void_p, c_uint64, c_uint64, c_void_p)

_js = c_void_p
_value = c_uint64
_out = POINTER(c_uint64)
_text = (c_char_p, c_size_t)

_PROTOTYPES: Dict[str, Tuple[Any, Sequence[Any]]] = {
    "Ant_Embed_Version": (c_char_p, ()),
    "Ant_Embed_Create": (_js, (POINTER(Options),)),
    "Ant_Embed_Destroy": (None, (_js,)),
    "Ant_Embed_CollectGarbage": (None, (_js,)),
    "Ant_Embed_Interrupt": (None, (_js,)),
    "Ant_Embed_ClearInterrupt": (None, (_js,)),
    "Ant_Embed_IsInterrupt": (c_bool, (_value,)),
    "Ant_Embed_IsHeapLimit": (c_bool, (_js, _value)),
    "Ant_Embed_Undefined": (_value, ()),
    "Ant_Embed_Null": (_value, ()),
    "Ant_Embed_FromBoolean": (_value, (c_bool,)),
    "Ant_Embed_FromNumber": (_value, (c_double,)),
    "Ant_Embed_Global": (_value, (_js,)),
    "Ant_Embed_CreateString": (_value, (_js, *_text)),
    "Ant_Embed_CreateObject": (_value, (_js,)),
    "Ant_Embed_CreateArray": (_value, (_js,)),
    "Ant_Embed_CreatePromise": (_value, (_js,)),
    "Ant_Embed_CreateError": (_value, (_js, c_int, *_text)),
    "Ant_Embed_CreateExternal": (_value, (_js, c_void_p, c_void_p, FinalizeFn)),
    "Ant_Embed_CreateFunction": (_value, (_js, *_text, c_uint32, FunctionFn, c_void_p, FinalizeFn)),
    "Ant_Embed_TypeOf": (c_int, (_value,)),
    "Ant_Embed_IsArray": (c_bool, (_value,)),
    "Ant_Embed_IsPromise": (c_bool, (_value,)),
    "Ant_Embed_IsError": (c_bool, (_value,)),
    "Ant_Embed_IsProxy": (c_bool, (_value,)),
    "Ant_Embed_StrictEquals": (c_bool, (_js, _value, _value)),
    "Ant_Embed_ExceptionValue": (_value, (_js, _value)),
    "Ant_Embed_CaptureDiagnostics": (POINTER(Diagnostics), (_js, _value)),
    "Ant_Embed_FreeDiagnostics": (None, (POINTER(Diagnostics),)),
    "Ant_Embed_ToBoolean": (c_bool, (_js, _value)),
    "Ant_Embed_AsNumber": (c_double, (_value,)),
    "Ant_Embed_ExternalData": (c_void_p, (_value, c_void_p)),
    "Ant_Embed_StringData": (c_void_p, (_js, _value, POINTER(c_size_t))),
    "Ant_Embed_ToNumber": (c_bool, (_js, _value, POINTER(c_double), _out)),
    "Ant_Embed_ToString": (c_bool, (_js, _value, _out)),
    "Ant_Embed_Inspect": (c_bool, (_js, _value, _out)),
    "Ant_Embed_Get": (c_bool, (_js, _value, *_text, _out)),
    "Ant_Embed_Set": (c_bool, (_js, _value, *_text, _value, _out)),
    "Ant_Embed_Has": (c_bool, (_js, _value, *_text, _out)),
    "Ant_Embed_Delete": (c_bool, (_js, _value, *_text, _out)),
    "Ant_Embed_GetValue": (c_bool, (_js, _value, _value, _out)),
    "Ant_Embed_SetValue": (c_bool, (_js, _value, _value, _value, _out)),
    "Ant_Embed_HasValue": (c_bool, (_js, _value, _value, _out)),
    "Ant_Embed_DeleteValue": (c_bool, (_js, _value, _value, _out)),
    "Ant_Embed_GetIndex": (c_bool, (_js, _value, c_uint32, _out)),
    "Ant_Embed_SetIndex": (c_bool, (_js, _value, c_uint32, _value, _out)),
    "Ant_Embed_Keys": (c_bool, (_js, _value, _out)),
    "Ant_Embed_ArrayLength": (c_size_t, (_js, _value)),
    "Ant_Embed_ArrayPush": (None, (_js, _value, _value)),
    "Ant_Embed_Eval": (c_bool, (_js, *_text, _out)),
    "Ant_Embed_EvalModule": (c_bool, (_js, *_text, *_text, _out)),
    "Ant_Embed_Import": (c_bool, (_js, *_text, _out)),
    "Ant_Embed_Construct": (c_bool, (_js, _value, POINTER(c_uint64), c_size_t, _out)),
    "Ant_Embed_Call": (c_bool, (_js, _value, _value, POINTER(c_uint64), c_size_t, _out)),
    "Ant_Embed_RegisterModule": (c_bool, (_js, *_text, *_text)),
    "Ant_Embed_SetModuleLoader": (None, (_js, ResolveFn, LoadFn, c_void_p)),
    "Ant_Embed_SetUncaughtHandler": (None, (_js, UncaughtFn, c_void_p)),
    "Ant_Embed_ResolvePromise": (None, (_js, _value, _value)),
    "Ant_Embed_RejectPromise": (None, (_js, _value, _value)),
    "Ant_Embed_PromiseState": (c_int, (_js, _value, _out)),
    "Ant_Embed_PromiseException": (_value, (_js, _value)),
    "Ant_Embed_Await": (c_bool, (_js, _value, _out)),
    "Ant_Embed_RunMicrotasks": (None, (_js,)),
    "Ant_Embed_RunLoop": (None, (_js,)),
    "Ant_Embed_Poll": (c_bool, (_js,)),
    "Ant_Embed_Retain": (c_uint32, (_js, _value)),
    "Ant_Embed_Release": (None, (_js, c_uint32)),
}

_lock = threading.Lock()
_library: Optional[ctypes.CDLL] = None
_library_path: Optional[str] = None


def _shared_in(directory: str) -> str:
    manifest = os.path.join(directory, "lib", "libant.json")
    try:
        with open(manifest, encoding="utf-8") as handle:
            description = json.load(handle)
    except OSError as error:
        raise LibraryError(f"cannot read {manifest}: {error.strerror or error}") from None
    except ValueError as error:
        raise LibraryError(f"{manifest} is not valid JSON: {error}") from None

    shared = description.get("shared") if isinstance(description, dict) else None
    if not isinstance(shared, str) or not shared:
        raise LibraryError(
            f"{manifest} names no shared library; build libant with its shared library "
            "or call ant.load(path) with the path of one"
        )
    return os.path.join(directory, shared)


def _locate(path: Optional[PathLike]) -> str:
    if path is not None:
        explicit = os.fspath(path)
        return _shared_in(explicit) if os.path.isdir(explicit) else explicit

    directory = os.environ.get("ANT_EMBED_DIR")
    if not directory:
        raise LibraryError(
            "libant was not found: set ANT_EMBED_DIR to the libant package directory "
            "or call ant.load(path) before creating an isolate"
        )
    return _shared_in(directory)


def _open(path: str) -> ctypes.CDLL:
    try:
        library = ctypes.CDLL(path)
    except OSError as error:
        raise LibraryError(f"cannot load libant from {path}: {error}") from None

    for name, (restype, argtypes) in _PROTOTYPES.items():
        try:
            function = getattr(library, name)
        except AttributeError:
            raise LibraryError(f"{path} does not export {name}; it is not a compatible libant") from None
        function.restype = restype
        function.argtypes = list(argtypes)
    return library


def load(path: Optional[PathLike] = None) -> str:
    global _library, _library_path

    with _lock:
        if _library is not None and _library_path is not None:
            if path is not None and os.path.realpath(_locate(path)) != _library_path:
                raise LibraryError(f"libant is already loaded from {_library_path}")
            return _library_path

        located = os.path.realpath(_locate(path))
        _library = _open(located)
        _library_path = located
        return located


def library() -> ctypes.CDLL:
    loaded = _library
    if loaded is None:
        load()
        loaded = _library
    assert loaded is not None
    return loaded


def version() -> str:
    raw = library().Ant_Embed_Version()
    return raw.decode("utf-8", "replace") if raw else ""
