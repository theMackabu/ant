package ant

/*
#include "shim.h"
*/
import "C"

import (
	"errors"
	"fmt"
)

var (
	ErrInterrupted       = errors.New("ant: script execution interrupted")
	ErrHeapLimitExceeded = errors.New("ant: heap limit exceeded")
)

type ErrorKind int

const (
	GenericError   ErrorKind = C.ANT_EMBED_ERROR_GENERIC
	TypeError      ErrorKind = C.ANT_EMBED_ERROR_TYPE
	SyntaxError    ErrorKind = C.ANT_EMBED_ERROR_SYNTAX
	ReferenceError ErrorKind = C.ANT_EMBED_ERROR_REFERENCE
	RangeError     ErrorKind = C.ANT_EMBED_ERROR_RANGE
)

func (kind ErrorKind) String() string {
	switch kind {
	case TypeError:
		return "TypeError"
	case SyntaxError:
		return "SyntaxError"
	case ReferenceError:
		return "ReferenceError"
	case RangeError:
		return "RangeError"
	}
	return "Error"
}

type Error struct {
	Kind    ErrorKind
	Message string
	Value   Value

	interrupted bool
	heapLimit   bool
}

func (e *Error) Error() string {
	return e.Message
}

func (e *Error) Thrown() bool {
	return e.Value.js != nil
}

func (e *Error) Interrupted() bool {
	return e.interrupted
}

func (e *Error) HeapLimitExceeded() bool {
	return e.heapLimit
}

func (e *Error) Is(target error) bool {
	return target == ErrInterrupted && e.interrupted || target == ErrHeapLimitExceeded && e.heapLimit
}

func Errorf(kind ErrorKind, format string, args ...any) *Error {
	return &Error{Kind: kind, Message: fmt.Sprintf(format, args...)}
}

func Throw(value Value) *Error {
	js := value.enter()
	return js.thrown(value)
}

func (js *Isolate) thrown(value Value) *Error {
	message := "uncaught exception"
	var out C.ant_value_t
	if C.Ant_Embed_ToString(js.ptr, value.raw, &out) {
		if described, ok := js.stringData(out); ok {
			message = described
		}
	}
	failure := &Error{Message: message, Value: value, interrupted: bool(C.Ant_Embed_IsInterrupt(value.raw))}
	if failure.interrupted {
		data, size := text("code")
		if C.Ant_Embed_Get(js.ptr, value.raw, data, size, &out) {
			code, _ := js.stringData(out)
			failure.heapLimit = code == "ERR_HEAP_LIMIT_EXCEEDED"
		}
	}
	return failure
}

func (js *Isolate) errorRaw(kind ErrorKind, message string) C.ant_value_t {
	data, size := text(message)
	return C.Ant_Embed_CreateError(js.ptr, C.ant_embed_error_t(kind), data, size)
}

func (js *Isolate) throwable(err error) C.ant_value_t {
	failure, ok := err.(*Error)
	if !ok || failure == nil {
		return js.errorRaw(GenericError, err.Error())
	}

	thrown := failure.Value
	if thrown.js == js && (thrown.root == nil || thrown.root.id != 0) {
		return thrown.raw
	}
	return js.errorRaw(failure.Kind, failure.Message)
}
