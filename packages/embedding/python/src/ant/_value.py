from __future__ import annotations

import math
from ctypes import byref, c_double, c_uint64
from typing import TYPE_CHECKING, Any, Iterator, List, Optional, Set

from ._types import UNDEFINED, PromiseState, Type

if TYPE_CHECKING:
    from ._isolate import Isolate

_MAX_INDEX = 0xFFFFFFFE
_MAX_SAFE_INTEGER = 2**53


def _is_index(key: Any) -> bool:
    return type(key) is int and 0 <= key <= _MAX_INDEX


class Attributes:
    __slots__ = ("_value",)

    def __init__(self, value: "Value") -> None:
        object.__setattr__(self, "_value", value)

    def __getattr__(self, name: str) -> "Value":
        if name.startswith("__") and name.endswith("__"):
            raise AttributeError(name)
        target: Value = object.__getattribute__(self, "_value")
        found = target.get(name)
        found._receiver = target
        return found

    def __setattr__(self, name: str, value: Any) -> None:
        target: Value = object.__getattribute__(self, "_value")
        target.set(name, value)

    def __delattr__(self, name: str) -> None:
        target: Value = object.__getattribute__(self, "_value")
        del target[name]

    def __dir__(self) -> List[str]:
        target: Value = object.__getattribute__(self, "_value")
        return target.keys()


class Value:
    __slots__ = ("_isolate", "_raw", "_handle", "_receiver", "_closed", "__weakref__")

    _isolate: "Isolate"
    _raw: int
    _handle: int
    _receiver: Optional["Value"]
    _closed: bool

    def __init__(self, isolate: "Isolate", raw: int, handle: int) -> None:
        self._isolate = isolate
        self._raw = raw
        self._handle = handle
        self._receiver = None
        self._closed = False

    def __del__(self) -> None:
        try:
            handle = self._handle
            isolate = self._isolate
        except AttributeError:
            return
        if handle and isolate._ptr is not None:
            isolate._pending.append(handle)

    def close(self) -> None:
        if self._closed:
            return
        self._closed = True
        self._receiver = None
        handle, self._handle = self._handle, 0
        if handle and self._isolate._ptr is not None:
            self._isolate._pending.append(handle)

    @property
    def closed(self) -> bool:
        return self._closed or self._isolate._ptr is None

    @property
    def isolate(self) -> "Isolate":
        return self._isolate

    def _use(self) -> "Isolate":
        if self._closed:
            raise RuntimeError("value is closed")
        isolate = self._isolate
        isolate._enter()
        return isolate

    def _describe(self) -> str:
        isolate = self._isolate
        if self._closed or not isolate._usable():
            return "uncaught exception"
        return isolate._describe(self._raw)

    @property
    def type(self) -> Type:
        js = self._use()
        return Type(js._lib.Ant_Embed_TypeOf(self._raw))

    def _is(self, kind: Type) -> bool:
        js = self._use()
        return bool(js._lib.Ant_Embed_TypeOf(self._raw) == kind)

    def is_undefined(self) -> bool:
        return self._is(Type.UNDEFINED)

    def is_null(self) -> bool:
        return self._is(Type.NULL)

    def is_nullish(self) -> bool:
        js = self._use()
        return bool(js._lib.Ant_Embed_TypeOf(self._raw) <= Type.NULL)

    def is_boolean(self) -> bool:
        return self._is(Type.BOOLEAN)

    def is_number(self) -> bool:
        return self._is(Type.NUMBER)

    def is_bigint(self) -> bool:
        return self._is(Type.BIGINT)

    def is_string(self) -> bool:
        return self._is(Type.STRING)

    def is_symbol(self) -> bool:
        return self._is(Type.SYMBOL)

    def is_object(self) -> bool:
        return self._is(Type.OBJECT)

    def is_function(self) -> bool:
        return self._is(Type.FUNCTION)

    def is_array(self) -> bool:
        js = self._use()
        return bool(js._lib.Ant_Embed_IsArray(self._raw))

    def is_promise(self) -> bool:
        js = self._use()
        return bool(js._lib.Ant_Embed_IsPromise(self._raw))

    def is_error(self) -> bool:
        js = self._use()
        return bool(js._lib.Ant_Embed_IsError(self._raw))

    def is_proxy(self) -> bool:
        js = self._use()
        return bool(js._lib.Ant_Embed_IsProxy(self._raw))

    def is_external(self) -> bool:
        js = self._use()
        return js._external_id(self._raw) is not None

    def truthy(self) -> bool:
        js = self._use()
        return bool(js._lib.Ant_Embed_ToBoolean(js._ptr, self._raw))

    def as_bool(self) -> Optional[bool]:
        js = self._use()
        if js._lib.Ant_Embed_TypeOf(self._raw) != Type.BOOLEAN:
            return None
        return bool(js._lib.Ant_Embed_ToBoolean(js._ptr, self._raw))

    def as_number(self) -> Optional[float]:
        js = self._use()
        if js._lib.Ant_Embed_TypeOf(self._raw) != Type.NUMBER:
            return None
        return float(js._lib.Ant_Embed_AsNumber(self._raw))

    def as_string(self) -> Optional[str]:
        js = self._use()
        if js._lib.Ant_Embed_TypeOf(self._raw) != Type.STRING:
            return None
        return js._read_string(self._raw)

    def to_number(self) -> float:
        js = self._use()
        number = c_double()
        out = c_uint64()
        ok = js._lib.Ant_Embed_ToNumber(js._ptr, self._raw, byref(number), byref(out))
        js._check(ok, out)
        return float(number.value)

    def to_string(self) -> str:
        js = self._use()
        out = c_uint64()
        ok = js._lib.Ant_Embed_ToString(js._ptr, self._raw, byref(out))
        text = js._finish(ok, out)
        return js._read_string(text._raw) or ""

    def inspect(self) -> str:
        js = self._use()
        out = c_uint64()
        ok = js._lib.Ant_Embed_Inspect(js._ptr, self._raw, byref(out))
        text = js._finish(ok, out)
        return js._read_string(text._raw) or ""

    def strict_equals(self, other: Any) -> bool:
        js = self._use()
        right = js.value(other)
        return bool(js._lib.Ant_Embed_StrictEquals(js._ptr, self._raw, right._raw))

    def get(self, key: Any) -> "Value":
        js = self._use()
        out = c_uint64()
        if isinstance(key, str):
            name = js._encode(key)
            ok = js._lib.Ant_Embed_Get(js._ptr, self._raw, name, len(name), byref(out))
        elif _is_index(key):
            ok = js._lib.Ant_Embed_GetIndex(js._ptr, self._raw, key, byref(out))
        else:
            held = js.value(key)
            ok = js._lib.Ant_Embed_GetValue(js._ptr, self._raw, held._raw, byref(out))
        return js._finish(ok, out)

    def set(self, key: Any, value: Any) -> None:
        js = self._use()
        out = c_uint64()
        stored = js.value(value)
        if isinstance(key, str):
            name = js._encode(key)
            ok = js._lib.Ant_Embed_Set(js._ptr, self._raw, name, len(name), stored._raw, byref(out))
        elif _is_index(key):
            ok = js._lib.Ant_Embed_SetIndex(js._ptr, self._raw, key, stored._raw, byref(out))
        else:
            held = js.value(key)
            ok = js._lib.Ant_Embed_SetValue(js._ptr, self._raw, held._raw, stored._raw, byref(out))
        js._check(ok, out)

    def has(self, key: Any) -> bool:
        js = self._use()
        out = c_uint64()
        if isinstance(key, str):
            name = js._encode(key)
            ok = js._lib.Ant_Embed_Has(js._ptr, self._raw, name, len(name), byref(out))
        else:
            held = js.value(key)
            ok = js._lib.Ant_Embed_HasValue(js._ptr, self._raw, held._raw, byref(out))
        return js._truth(ok, out)

    def delete(self, key: Any) -> bool:
        js = self._use()
        out = c_uint64()
        if isinstance(key, str):
            name = js._encode(key)
            ok = js._lib.Ant_Embed_Delete(js._ptr, self._raw, name, len(name), byref(out))
        else:
            held = js.value(key)
            ok = js._lib.Ant_Embed_DeleteValue(js._ptr, self._raw, held._raw, byref(out))
        return js._truth(ok, out)

    def keys(self) -> List[str]:
        js = self._use()
        out = c_uint64()
        ok = js._lib.Ant_Embed_Keys(js._ptr, self._raw, byref(out))
        names = js._finish(ok, out)
        return [item.as_string() or "" for item in names._items()]

    def push(self, *values: Any) -> None:
        js = self._use()
        if not js._lib.Ant_Embed_IsArray(self._raw):
            raise TypeError("push() needs an array")
        for value in values:
            held = js.value(value)
            js._lib.Ant_Embed_ArrayPush(js._ptr, self._raw, held._raw)

    def to_list(self) -> List["Value"]:
        return list(self)

    def _items(self) -> Iterator["Value"]:
        index = 0
        while True:
            js = self._use()
            if index >= js._lib.Ant_Embed_ArrayLength(js._ptr, self._raw):
                return
            yield self.get(index)
            index += 1

    def _protocol(self, iterator: "Value") -> Iterator["Value"]:
        advance = iterator.get("next")
        while True:
            step = advance(this=iterator)
            if step.get("done").truthy():
                return
            yield step.get("value")

    def call(self, *args: Any, this: Any = UNDEFINED, timeout: Optional[float] = None) -> "Value":
        js = self._use()
        if this is UNDEFINED and self._receiver is not None:
            this = self._receiver
        receiver = js.value(this)
        held, array = js._arguments(args)
        out = c_uint64()
        with js._limit(timeout):
            ok = js._lib.Ant_Embed_Call(js._ptr, self._raw, receiver._raw, array, len(held), byref(out))
        return js._finish(ok, out)

    def call_method(self, name: Any, *args: Any, timeout: Optional[float] = None) -> "Value":
        return self.get(name).call(*args, this=self, timeout=timeout)

    def construct(self, *args: Any) -> "Value":
        js = self._use()
        held, array = js._arguments(args)
        out = c_uint64()
        ok = js._lib.Ant_Embed_Construct(js._ptr, self._raw, array, len(held), byref(out))
        return js._finish(ok, out)

    def new(self, *args: Any) -> "Value":
        return self.construct(*args)

    def external(self) -> Any:
        js = self._use()
        ident = js._external_id(self._raw)
        if ident is None:
            return None
        return js._bindings.get(ident)

    def resolve(self, value: Any = UNDEFINED) -> None:
        js = self._use()
        if not js._lib.Ant_Embed_IsPromise(self._raw):
            raise TypeError("resolve() needs a promise")
        held = js.value(value)
        js._lib.Ant_Embed_ResolvePromise(js._ptr, self._raw, held._raw)
        js._settle()

    def reject(self, value: Any = UNDEFINED) -> None:
        js = self._use()
        if not js._lib.Ant_Embed_IsPromise(self._raw):
            raise TypeError("reject() needs a promise")
        held = js.value(value)
        js._lib.Ant_Embed_RejectPromise(js._ptr, self._raw, held._raw)
        js._settle()

    def promise_state(self) -> Optional[PromiseState]:
        js = self._use()
        state = js._lib.Ant_Embed_PromiseState(js._ptr, self._raw, None)
        return PromiseState(state) if state else None

    def promise_result(self) -> Optional["Value"]:
        js = self._use()
        out = c_uint64()
        state = js._lib.Ant_Embed_PromiseState(js._ptr, self._raw, byref(out))
        if state in (PromiseState.FULFILLED, PromiseState.REJECTED):
            return js._wrap(out.value)
        return None

    def to_python(self) -> Any:
        self._use()
        return self._convert(set())

    def _convert(self, path: Set[int]) -> Any:
        js = self._use()
        kind = js._lib.Ant_Embed_TypeOf(self._raw)

        if kind <= Type.NULL:
            return None
        if kind == Type.BOOLEAN:
            return bool(js._lib.Ant_Embed_ToBoolean(js._ptr, self._raw))
        if kind == Type.NUMBER:
            number = float(js._lib.Ant_Embed_AsNumber(self._raw))
            if number.is_integer() and abs(number) <= _MAX_SAFE_INTEGER:
                if number != 0 or math.copysign(1.0, number) > 0:
                    return int(number)
            return number
        if kind == Type.STRING:
            return js._read_string(self._raw) or ""
        if kind == Type.BIGINT:
            return int(self.to_string())
        if kind != Type.OBJECT:
            return self

        ident = js._external_id(self._raw)
        if ident is not None:
            return js._bindings.get(ident)
        if js._lib.Ant_Embed_IsPromise(self._raw) or js._lib.Ant_Embed_IsError(self._raw):
            return self

        if self._raw in path:
            raise ValueError("cannot convert a cyclic JavaScript structure")
        path.add(self._raw)
        try:
            if js._lib.Ant_Embed_IsArray(self._raw):
                return [item._convert(path) for item in self._items()]
            return {key: self.get(key)._convert(path) for key in self.keys()}
        finally:
            path.discard(self._raw)

    @property
    def attrs(self) -> Attributes:
        return Attributes(self)

    def __call__(self, *args: Any, this: Any = UNDEFINED, timeout: Optional[float] = None) -> "Value":
        return self.call(*args, this=this, timeout=timeout)

    def __getitem__(self, key: Any) -> "Value":
        return self.get(key)

    def __setitem__(self, key: Any, value: Any) -> None:
        self.set(key, value)

    def __delitem__(self, key: Any) -> None:
        if not self.delete(key):
            raise TypeError(f"property {key!r} cannot be deleted")

    def __contains__(self, key: Any) -> bool:
        return self.has(key)

    def __len__(self) -> int:
        js = self._use()
        if js._lib.Ant_Embed_IsArray(self._raw):
            return int(js._lib.Ant_Embed_ArrayLength(js._ptr, self._raw))
        if js._lib.Ant_Embed_TypeOf(self._raw) > Type.NULL:
            length = self.get("length").as_number()
            if length is not None and length >= 0 and length.is_integer():
                return int(length)
        raise TypeError("JavaScript value has no length")

    def __iter__(self) -> Iterator["Value"]:
        js = self._use()
        if js._lib.Ant_Embed_IsArray(self._raw):
            return self._items()
        if js._lib.Ant_Embed_TypeOf(self._raw) > Type.NULL:
            method = self.get(js._iterator_symbol())
            if method.is_function():
                return self._protocol(method.call(this=self))
        raise TypeError("JavaScript value is not iterable")

    def __bool__(self) -> bool:
        return self.truthy()

    def __float__(self) -> float:
        return self.to_number()

    def __int__(self) -> int:
        return int(self.to_number())

    def __str__(self) -> str:
        js = self._use()
        if js._lib.Ant_Embed_TypeOf(self._raw) == Type.SYMBOL:
            return self.inspect()
        return self.to_string()

    def __repr__(self) -> str:
        isolate = self._isolate
        if self._closed or not isolate._usable():
            return "<ant.Value closed>" if self.closed else "<ant.Value>"
        try:
            return f"<ant.Value {self.inspect()}>"
        except Exception:
            return "<ant.Value>"
