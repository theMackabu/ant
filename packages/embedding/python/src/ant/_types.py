from __future__ import annotations

import enum
from typing import TYPE_CHECKING, Optional, Tuple, Union

if TYPE_CHECKING:
    from ._isolate import Isolate
    from ._value import Value


class Type(enum.IntEnum):
    UNDEFINED = 0
    NULL = 1
    BOOLEAN = 2
    NUMBER = 3
    BIGINT = 4
    STRING = 5
    SYMBOL = 6
    OBJECT = 7
    FUNCTION = 8


class ErrorKind(enum.IntEnum):
    ERROR = 0
    TYPE = 1
    SYNTAX = 2
    REFERENCE = 3
    RANGE = 4


class PromiseState(enum.IntEnum):
    PENDING = 1
    FULFILLED = 2
    REJECTED = 3


class Undefined:
    __slots__ = ()
    _instance: Optional["Undefined"] = None

    def __new__(cls) -> "Undefined":
        if cls._instance is None:
            cls._instance = super().__new__(cls)
        return cls._instance

    def __repr__(self) -> str:
        return "ant.UNDEFINED"

    def __bool__(self) -> bool:
        return False

    def __reduce__(self) -> str:
        return "UNDEFINED"


UNDEFINED = Undefined()


class JSError(Exception):
    value: Optional["Value"]
    message: str
    kind: ErrorKind

    def __init__(self, thrown: Union[str, "Value"], kind: ErrorKind = ErrorKind.ERROR) -> None:
        if isinstance(thrown, str):
            self.value = None
            self.message = thrown
        else:
            self.value = thrown
            self.message = thrown._describe()
        self.kind = ErrorKind(kind)
        super().__init__(self.message)

    def __str__(self) -> str:
        return self.message


class Interrupted(JSError):
    pass


class HeapLimitExceeded(Interrupted):
    pass


class Call:
    __slots__ = ("isolate", "this", "new_target", "args")

    isolate: "Isolate"
    this: "Value"
    new_target: "Value"
    args: Tuple["Value", ...]

    def __init__(self, isolate: "Isolate", this: "Value", new_target: "Value", args: Tuple["Value", ...]) -> None:
        self.isolate = isolate
        self.this = this
        self.new_target = new_target
        self.args = args

    @property
    def is_construct(self) -> bool:
        return not self.new_target.is_undefined()

    def __len__(self) -> int:
        return len(self.args)

    def arg(self, index: int) -> "Value":
        if 0 <= index < len(self.args):
            return self.args[index]
        return self.isolate.undefined
