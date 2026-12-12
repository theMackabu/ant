package ant

/*
#include "shim.h"
*/
import "C"

import (
	"fmt"
	"os"
	"runtime"
	"runtime/cgo"
	"unsafe"
)

type Func func(call *Call) (Value, error)

type binding struct {
	js   *Isolate
	fn   Func
	data any
}

type Call struct {
	js  *Isolate
	raw *C.ant_embed_call_t
}

func (c *Call) enter() *C.ant_embed_call_t {
	if c.raw == nil {
		panic("ant: Call used after its host function returned")
	}
	c.js.enter()
	return c.raw
}

func (c *Call) Isolate() *Isolate {
	return c.js
}

func (c *Call) This() Value {
	return c.js.wrap(c.enter().this_value)
}

func (c *Call) NewTarget() Value {
	return c.js.wrap(c.enter().new_target)
}

func (c *Call) IsConstruct() bool {
	return C.Ant_Embed_TypeOf(c.enter().new_target) != C.ANT_EMBED_TYPE_UNDEFINED
}

func (c *Call) Len() int {
	return int(c.enter().nargs)
}

func (c *Call) Arg(index int) Value {
	raw := c.enter()
	if index < 0 || index >= int(raw.nargs) {
		return Value{js: c.js, raw: C.Ant_Embed_Undefined()}
	}
	return c.js.wrap(unsafe.Slice(raw.args, int(raw.nargs))[index])
}

func (c *Call) Args() []Value {
	args := make([]Value, c.Len())
	for index := range args {
		args[index] = c.Arg(index)
	}
	return args
}

func (js *Isolate) settle(result *C.ant_value_t, run func() (Value, error)) (ok C.bool) {
	js.depth++
	defer func() {
		js.depth--
		if cause := recover(); cause != nil {
			*result = js.errorRaw(GenericError, fmt.Sprintf("host function panicked: %v", cause))
			ok = false
		}
	}()

	value, err := run()
	if err != nil {
		*result = js.throwable(err)
		runtime.KeepAlive(err)
		return false
	}

	*result = js.rawOf(value)
	runtime.KeepAlive(value.root)
	return true
}

//export antGoCall
func antGoCall(data C.uintptr_t, raw *C.ant_embed_call_t, result *C.ant_value_t) C.bool {
	bound := cgo.Handle(data).Value().(*binding)
	call := &Call{js: bound.js, raw: raw}
	defer func() { call.raw = nil }()
	return bound.js.settle(result, func() (Value, error) { return bound.fn(call) })
}

//export antGoFinalize
func antGoFinalize(data C.uintptr_t) {
	handle := cgo.Handle(data)
	handle.Value().(*binding).js.bindings--
	handle.Delete()
}

type UncaughtHandler func(js *Isolate, promise, reason Value)

type uncaughtBinding struct {
	js      *Isolate
	handler UncaughtHandler
}

//export antGoUncaught
func antGoUncaught(data C.uintptr_t, promise, reason C.ant_value_t) {
	bound := cgo.Handle(data).Value().(*uncaughtBinding)
	js := bound.js
	js.depth++
	defer func() {
		js.depth--
		if cause := recover(); cause != nil {
			fmt.Fprintf(os.Stderr, "ant: uncaught handler panicked: %v\n", cause)
		}
	}()

	var rejected Value
	if C.Ant_Embed_TypeOf(promise) != C.ANT_EMBED_TYPE_UNDEFINED {
		rejected = js.wrap(promise)
	}
	bound.handler(js, rejected, js.wrap(reason))
}
