from __future__ import annotations

import ctypes
import inspect
import sys
import threading
import warnings
import weakref
from collections import deque
from contextlib import contextmanager
from ctypes import byref, c_char, c_char_p, c_size_t, c_uint64
from types import TracebackType
from typing import Any, Callable, Deque, Dict, Iterable, Iterator, List, Mapping, Optional, Protocol, Sequence, Set, Tuple, Type as Class

from . import _lib
from ._types import UNDEFINED, Call, ErrorKind, HeapLimitExceeded, Interrupted, JSError, Type, Undefined
from ._value import Value

_EXTERNAL_TAG = c_char()
_MISSING = object()


class ModuleLoader(Protocol):
    def resolve(self, specifier: str, referrer: str) -> Any: ...

    def load(self, key: str) -> Any: ...


def _text(raw: Optional[bytes]) -> str:
    return raw.decode("utf-8", "replace") if raw else ""


def _arity(function: Callable[..., Any]) -> int:
    try:
        parameters = inspect.signature(function).parameters.values()
    except (TypeError, ValueError):
        return 0
    positional = (inspect.Parameter.POSITIONAL_ONLY, inspect.Parameter.POSITIONAL_OR_KEYWORD)
    return sum(1 for parameter in parameters if parameter.kind in positional and parameter.default is parameter.empty)


def _function_callback(owner: "weakref.ref[Isolate]") -> Any:
    def invoke(_js: Any, call: Any, result: Any) -> bool:
        isolate = owner()
        return isolate._dispatch(call, result) if isolate is not None else False

    return _lib.FunctionFn(invoke)


def _finalize_callback(owner: "weakref.ref[Isolate]") -> Any:
    def invoke(data: Optional[int]) -> None:
        isolate = owner()
        if isolate is not None:
            isolate._finalize(data)

    return _lib.FinalizeFn(invoke)


def _resolve_callback(owner: "weakref.ref[Isolate]") -> Any:
    def invoke(_js: Any, specifier: Optional[bytes], referrer: Optional[bytes], _data: Any, result: Any) -> bool:
        isolate = owner()
        return isolate._resolve(specifier, referrer, result) if isolate is not None else False

    return _lib.ResolveFn(invoke)


def _load_callback(owner: "weakref.ref[Isolate]") -> Any:
    def invoke(_js: Any, key: Optional[bytes], _data: Any, result: Any) -> bool:
        isolate = owner()
        return isolate._load(key, result) if isolate is not None else False

    return _lib.LoadFn(invoke)


def _uncaught_callback(owner: "weakref.ref[Isolate]") -> Any:
    def invoke(_js: Any, promise: int, reason: int, _data: Any) -> None:
        isolate = owner()
        if isolate is not None:
            isolate._uncaught(promise, reason)

    return _lib.UncaughtFn(invoke)


class Isolate:
    def __init__(
        self,
        *,
        bare: bool = False,
        web: bool = False,
        interruptible: bool = False,
        heap_limit: Optional[int] = None,
        args: Sequence[str] = (),
    ) -> None:
        self._ptr: Optional[int] = None
        self._lib = _lib.library()
        self._thread = threading.get_ident()
        self._bare = bare
        self._web = web
        self._interruptible = interruptible
        self._guard = threading.Lock()
        self._pending: Deque[int] = deque()
        self._bindings: Dict[int, Any] = {}
        self._dead: List[Any] = []
        self._next_id = 1
        self._depth = 0
        self._calls: List[Call] = []
        self._loader: Optional[ModuleLoader] = None
        self._uncaught_handler: Optional[Callable[[Optional[Value], Value], Any]] = None
        self._interrupt: Optional[BaseException] = None
        self._iterator: Optional[Value] = None

        encoded = [argument.encode("utf-8") for argument in args]
        if any(b"\0" in argument for argument in encoded):
            raise ValueError("isolate arguments must not contain NUL bytes")
        self._argv = (c_char_p * (len(encoded) + 1))(*encoded, None)

        owner = weakref.ref(self)
        self._on_call = _function_callback(owner)
        self._on_finalize = _finalize_callback(owner)
        self._on_resolve = _resolve_callback(owner)
        self._on_load = _load_callback(owner)
        self._on_uncaught = _uncaught_callback(owner)

        options = _lib.Options(
            flags=(_lib.BARE if bare else 0) | (_lib.WEB if web else 0) | (_lib.INTERRUPTIBLE if interruptible else 0),
            argc=len(encoded),
            argv=self._argv,
            stack_base=None,
            stack_limit=0,
            heap_limit=heap_limit or 0,
        )
        pointer = self._lib.Ant_Embed_Create(byref(options))
        if not pointer:
            raise RuntimeError(
                "failed to create an isolate; it must be created on the thread's own stack, "
                "not on a greenlet or another switched stack"
            )
        self._ptr = pointer

    def __enter__(self) -> "Isolate":
        self._enter()
        return self

    def __exit__(
        self,
        kind: Optional[Class[BaseException]],
        error: Optional[BaseException],
        traceback: Optional[TracebackType],
    ) -> None:
        self.close()

    def __del__(self) -> None:
        try:
            if self._ptr is None or sys.is_finalizing():
                return
            if threading.get_ident() == self._thread and self._depth == 0:
                self.close()
                return
            warnings.warn(
                "ant.Isolate was dropped away from its thread without close(); its memory is leaked",
                ResourceWarning,
                source=self,
            )
        except Exception:
            pass

    def __repr__(self) -> str:
        state = "closed" if self._ptr is None else "bare" if self._bare else "open"
        return f"<ant.Isolate {state}>"

    @property
    def closed(self) -> bool:
        return self._ptr is None

    @property
    def is_bare(self) -> bool:
        return self._bare

    @property
    def is_web(self) -> bool:
        return self._web

    @property
    def is_interruptible(self) -> bool:
        return self._interruptible

    def interrupt(self) -> None:
        with self._guard:
            pointer = self._ptr
            if pointer is not None:
                self._lib.Ant_Embed_Interrupt(pointer)

    def clear_interrupt(self) -> None:
        self._enter()
        self._lib.Ant_Embed_ClearInterrupt(self._ptr)

    @contextmanager
    def _limit(self, timeout: Optional[float]) -> Iterator[None]:
        if timeout is None:
            yield
            return
        if not self._interruptible:
            raise ValueError("a timeout needs an isolate created with interruptible=True")
        if not 0 < timeout <= threading.TIMEOUT_MAX:
            raise ValueError("timeout must be a positive number of seconds")

        fired = threading.Event()

        def expire() -> None:
            fired.set()
            self.interrupt()

        watchdog = threading.Timer(timeout, expire)
        watchdog.daemon = True
        watchdog.start()
        try:
            yield
        finally:
            watchdog.cancel()
            watchdog.join()
            if fired.is_set():
                self._lib.Ant_Embed_ClearInterrupt(self._ptr)

    def close(self) -> None:
        pointer = self._ptr
        if pointer is None:
            return
        if threading.get_ident() != self._thread:
            raise RuntimeError("an isolate must be closed on the thread that created it")
        if self._depth:
            raise RuntimeError("an isolate cannot be closed from inside a host callback")

        with self._guard:
            self._ptr = None
        self._iterator = None
        self._lib.Ant_Embed_Destroy(pointer)

        self._pending.clear()
        self._calls.clear()
        self._loader = None
        self._uncaught_handler = None
        self._interrupt = None
        released, self._bindings = self._bindings, {}
        dead, self._dead = self._dead, []
        del released, dead

    def _usable(self) -> bool:
        return self._ptr is not None and threading.get_ident() == self._thread

    def _enter(self) -> None:
        if self._ptr is None:
            raise RuntimeError("isolate is closed")
        if threading.get_ident() != self._thread:
            raise RuntimeError("an isolate can only be used on the thread that created it")
        if self._pending or self._dead:
            self._drain()

    def _drain(self) -> None:
        pending = self._pending
        release = self._lib.Ant_Embed_Release
        pointer = self._ptr
        while pending:
            try:
                handle = pending.popleft()
            except IndexError:
                break
            release(pointer, handle)
        if self._dead:
            dead, self._dead = self._dead, []
            del dead

    def _settle(self) -> None:
        if self._interrupt is not None and self._depth == 0:
            interrupt, self._interrupt = self._interrupt, None
            raise interrupt

    def _wrap(self, raw: int) -> Value:
        return Value(self, raw, self._lib.Ant_Embed_Retain(self._ptr, raw))

    def _finish(self, ok: bool, out: c_uint64) -> Value:
        value = self._wrap(out.value)
        self._settle()
        if ok:
            return value
        if self._lib.Ant_Embed_IsInterrupt(out.value):
            code = c_uint64()
            if self._lib.Ant_Embed_Get(self._ptr, out.value, b"code", 4, byref(code)):
                if self._read_string(code.value) == "ERR_HEAP_LIMIT_EXCEEDED":
                    raise HeapLimitExceeded(value)
            raise Interrupted(value)
        raise JSError(value)

    def _check(self, ok: bool, out: c_uint64) -> None:
        if ok:
            self._settle()
            return
        self._finish(False, out)

    def _truth(self, ok: bool, out: c_uint64) -> bool:
        if ok:
            self._settle()
            return bool(self._lib.Ant_Embed_ToBoolean(self._ptr, out.value))
        self._finish(False, out)
        return False

    def _encode(self, text: str) -> bytes:
        try:
            return text.encode("utf-8")
        except UnicodeEncodeError:
            paired = text.encode("utf-16-le", "surrogatepass").decode("utf-16-le", "replace")
            return paired.encode("utf-8")

    def _read_string(self, raw: int) -> Optional[str]:
        length = c_size_t()
        data = self._lib.Ant_Embed_StringData(self._ptr, raw, byref(length))
        if not data:
            return None
        encoded = ctypes.string_at(data, length.value)
        try:
            return encoded.decode("utf-8", "surrogatepass")
        except UnicodeDecodeError:
            return encoded.decode("utf-8", "replace")

    def _describe(self, raw: int) -> str:
        out = c_uint64()
        if self._lib.Ant_Embed_ToString(self._ptr, raw, byref(out)):
            if self._lib.Ant_Embed_TypeOf(out.value) == Type.STRING:
                text = self._read_string(out.value)
                if text is not None:
                    return text
        return "uncaught exception"

    def _external_id(self, raw: int) -> Optional[int]:
        ident = self._lib.Ant_Embed_ExternalData(raw, ctypes.addressof(_EXTERNAL_TAG))
        return ident if ident else None

    def _iterator_symbol(self) -> Value:
        if self._iterator is None:
            self._iterator = self.eval("Symbol.iterator")
        return self._iterator

    def _arguments(self, args: Iterable[Any]) -> Tuple[List[Value], Any]:
        held = [self.value(argument) for argument in args]
        array = (c_uint64 * len(held))(*[value._raw for value in held])
        return held, array

    def _register(self, payload: Any) -> int:
        ident = self._next_id
        self._next_id += 1
        self._bindings[ident] = payload
        return ident

    def _finalize(self, data: Optional[int]) -> None:
        try:
            payload = self._bindings.pop(data or 0, _MISSING)
            if payload is not _MISSING:
                self._dead.append(payload)
        except BaseException:
            pass

    def _throw(self, error: BaseException, result: Any) -> bool:
        try:
            if not isinstance(error, Exception):
                self._interrupt = error
            kind = ErrorKind.ERROR
            if isinstance(error, JSError):
                thrown = error.value
                if thrown is not None and thrown._isolate is self and not thrown._closed:
                    result[0] = thrown._raw
                    return False
                kind = error.kind
                message = error.message
            else:
                message = str(error) or type(error).__name__
            encoded = message.encode("utf-8", "replace")
            result[0] = self._lib.Ant_Embed_CreateError(self._ptr, int(kind), encoded, len(encoded))
        except BaseException:
            pass
        return False

    def _dispatch(self, call: Any, result: Any) -> bool:
        self._depth += 1
        try:
            info = call.contents
            function = self._bindings.get(info.data or 0)
            if function is None:
                raise RuntimeError("host function is no longer registered")
            args = tuple(self._wrap(info.args[index]) for index in range(info.nargs))
            frame = Call(self, self._wrap(info.this_value), self._wrap(info.new_target), args)
            self._calls.append(frame)
            try:
                returned = function(*args)
            finally:
                self._calls.pop()
            value = self.undefined if returned is None else self.value(returned)
            result[0] = value._raw
            return True
        except BaseException as error:
            return self._throw(error, result)
        finally:
            self._depth -= 1

    def _resolve(self, specifier: Optional[bytes], referrer: Optional[bytes], result: Any) -> bool:
        self._depth += 1
        try:
            loader = self._loader
            if loader is None:
                raise RuntimeError("no module loader is installed")
            resolved = loader.resolve(_text(specifier), _text(referrer))
            value = self.undefined if resolved is None else self.value(resolved)
            result[0] = value._raw
            return True
        except BaseException as error:
            return self._throw(error, result)
        finally:
            self._depth -= 1

    def _load(self, key: Optional[bytes], result: Any) -> bool:
        self._depth += 1
        try:
            loader = self._loader
            if loader is None:
                raise RuntimeError("no module loader is installed")
            loaded = loader.load(_text(key))
            if loaded is None:
                raise RuntimeError(f"Cannot load '{_text(key)}'")
            result[0] = self.value(loaded)._raw
            return True
        except BaseException as error:
            return self._throw(error, result)
        finally:
            self._depth -= 1

    def _uncaught(self, promise: int, reason: int) -> None:
        self._depth += 1
        try:
            handler = self._uncaught_handler
            if handler is not None:
                rejected = None if self._lib.Ant_Embed_TypeOf(promise) == Type.UNDEFINED else self._wrap(promise)
                handler(rejected, self._wrap(reason))
        except BaseException as error:
            if self._interrupt is None or not isinstance(error, Exception):
                self._interrupt = error
        finally:
            self._depth -= 1

    @property
    def globals(self) -> Value:
        self._enter()
        return self._wrap(self._lib.Ant_Embed_Global(self._ptr))

    @property
    def undefined(self) -> Value:
        self._enter()
        return Value(self, self._lib.Ant_Embed_Undefined(), 0)

    @property
    def null(self) -> Value:
        self._enter()
        return Value(self, self._lib.Ant_Embed_Null(), 0)

    @property
    def current_call(self) -> Optional[Call]:
        return self._calls[-1] if self._calls else None

    def value(self, source: Any) -> Value:
        self._enter()
        return self._convert(source, set())

    def _convert(self, source: Any, path: Set[int]) -> Value:
        lib = self._lib

        if isinstance(source, Value):
            if source._isolate is not self:
                raise ValueError("value belongs to another isolate")
            if source._closed:
                raise RuntimeError("value is closed")
            return source
        if source is None:
            return Value(self, lib.Ant_Embed_Null(), 0)
        if isinstance(source, Undefined):
            return Value(self, lib.Ant_Embed_Undefined(), 0)
        if isinstance(source, bool):
            return Value(self, lib.Ant_Embed_FromBoolean(source), 0)
        if isinstance(source, (int, float)):
            return self._wrap(lib.Ant_Embed_FromNumber(float(source)))
        if isinstance(source, str):
            encoded = self._encode(source)
            created = self._wrap(lib.Ant_Embed_CreateString(self._ptr, encoded, len(encoded)))
            if lib.Ant_Embed_TypeOf(created._raw) != Type.STRING:
                raise ValueError("string cannot be represented in JavaScript")
            return created

        if isinstance(source, (list, tuple, dict)):
            if id(source) in path:
                raise ValueError("cannot convert a cyclic Python structure")
            path.add(id(source))
            try:
                if isinstance(source, dict):
                    return self._convert_mapping(source, path)
                return self._convert_sequence(source, path)
            finally:
                path.discard(id(source))

        if callable(source):
            return self.function(source)
        raise TypeError(f"cannot convert {type(source).__name__} to a JavaScript value")

    def _convert_sequence(self, source: Iterable[Any], path: Set[int]) -> Value:
        lib = self._lib
        array = self._wrap(lib.Ant_Embed_CreateArray(self._ptr))
        if not lib.Ant_Embed_IsArray(array._raw):
            raise MemoryError("failed to create an array")
        for item in source:
            held = self._convert(item, path)
            lib.Ant_Embed_ArrayPush(self._ptr, array._raw, held._raw)
        return array

    def _convert_mapping(self, source: Mapping[Any, Any], path: Set[int]) -> Value:
        lib = self._lib
        target = self._wrap(lib.Ant_Embed_CreateObject(self._ptr))
        if lib.Ant_Embed_TypeOf(target._raw) != Type.OBJECT:
            raise MemoryError("failed to create an object")
        out = c_uint64()
        for key, item in source.items():
            if not isinstance(key, str):
                raise TypeError(f"dict keys must be str, not {type(key).__name__}")
            held = self._convert(item, path)
            name = self._encode(key)
            ok = lib.Ant_Embed_Set(self._ptr, target._raw, name, len(name), held._raw, byref(out))
            self._check(ok, out)
        return target

    def object(self, properties: Optional[Mapping[str, Any]] = None) -> Value:
        self._enter()
        return self._convert_mapping(properties or {}, set())

    def array(self, items: Iterable[Any] = ()) -> Value:
        self._enter()
        return self._convert_sequence(items, set())

    def promise(self) -> Value:
        self._enter()
        created = self._wrap(self._lib.Ant_Embed_CreatePromise(self._ptr))
        if not self._lib.Ant_Embed_IsPromise(created._raw):
            raise MemoryError("failed to create a promise")
        return created

    def error(self, message: str, kind: ErrorKind = ErrorKind.ERROR) -> Value:
        self._enter()
        encoded = message.encode("utf-8", "replace")
        return self._wrap(self._lib.Ant_Embed_CreateError(self._ptr, int(ErrorKind(kind)), encoded, len(encoded)))

    def function(self, function: Callable[..., Any], name: Optional[str] = None, arity: Optional[int] = None) -> Value:
        self._enter()
        if not callable(function):
            raise TypeError("function() needs a callable")
        if name is None:
            name = getattr(function, "__name__", "")
            if not isinstance(name, str) or name == "<lambda>":
                name = ""
        if arity is None:
            arity = _arity(function)

        encoded = self._encode(name)
        ident = self._register(function)
        raw = self._lib.Ant_Embed_CreateFunction(
            self._ptr, encoded, len(encoded), arity, self._on_call, ident, self._on_finalize
        )
        if self._lib.Ant_Embed_TypeOf(raw) != Type.FUNCTION:
            self._bindings.pop(ident, None)
            raise MemoryError("failed to create a host function")
        return self._wrap(raw)

    def external(self, payload: Any) -> Value:
        self._enter()
        ident = self._register(payload)
        raw = self._lib.Ant_Embed_CreateExternal(
            self._ptr, ctypes.addressof(_EXTERNAL_TAG), ident, self._on_finalize
        )
        if self._external_id(raw) != ident:
            self._bindings.pop(ident, None)
            raise MemoryError("failed to create an external")
        return self._wrap(raw)

    def eval(self, source: str, *, timeout: Optional[float] = None) -> Value:
        self._enter()
        encoded = self._encode(source)
        out = c_uint64()
        with self._limit(timeout):
            ok = self._lib.Ant_Embed_Eval(self._ptr, encoded, len(encoded), byref(out))
        return self._finish(ok, out)

    def eval_module(self, name: str, source: str, *, timeout: Optional[float] = None) -> Value:
        self._enter()
        label = self._encode(name)
        encoded = self._encode(source)
        out = c_uint64()
        with self._limit(timeout):
            ok = self._lib.Ant_Embed_EvalModule(self._ptr, label, len(label), encoded, len(encoded), byref(out))
        return self._finish(ok, out)

    def import_module(self, specifier: str, *, timeout: Optional[float] = None) -> Value:
        self._enter()
        encoded = self._encode(specifier)
        out = c_uint64()
        with self._limit(timeout):
            ok = self._lib.Ant_Embed_Import(self._ptr, encoded, len(encoded), byref(out))
        return self._finish(ok, out)

    def register_module(self, specifier: str, source: str) -> None:
        self._enter()
        name = self._encode(specifier)
        encoded = self._encode(source)
        if not self._lib.Ant_Embed_RegisterModule(self._ptr, name, len(name), encoded, len(encoded)):
            raise ValueError(f"module specifier {specifier!r} is invalid or already taken")

    def set_module_loader(self, loader: Optional[ModuleLoader]) -> None:
        self._enter()
        self._loader = loader
        if loader is None:
            self._lib.Ant_Embed_SetModuleLoader(self._ptr, _lib.ResolveFn(0), _lib.LoadFn(0), None)
        else:
            self._lib.Ant_Embed_SetModuleLoader(self._ptr, self._on_resolve, self._on_load, None)

    def set_uncaught_handler(self, handler: Optional[Callable[[Optional[Value], Value], Any]]) -> None:
        self._enter()
        self._uncaught_handler = handler
        if handler is None:
            self._lib.Ant_Embed_SetUncaughtHandler(self._ptr, _lib.UncaughtFn(0), None)
        else:
            self._lib.Ant_Embed_SetUncaughtHandler(self._ptr, self._on_uncaught, None)

    def wait(self, value: Any) -> Value:
        self._enter()
        held = self.value(value)
        out = c_uint64()
        ok = self._lib.Ant_Embed_Await(self._ptr, held._raw, byref(out))
        return self._finish(ok, out)

    def run_microtasks(self) -> None:
        self._enter()
        self._lib.Ant_Embed_RunMicrotasks(self._ptr)
        self._settle()

    def run_loop(self) -> None:
        self._enter()
        self._lib.Ant_Embed_RunLoop(self._ptr)
        self._settle()

    def poll(self) -> bool:
        self._enter()
        alive = bool(self._lib.Ant_Embed_Poll(self._ptr))
        self._settle()
        return alive

    def collect_garbage(self) -> None:
        self._enter()
        self._lib.Ant_Embed_CollectGarbage(self._ptr)
        self._drain()
