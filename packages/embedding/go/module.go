package ant

/*
#include "shim.h"
*/
import "C"

import "runtime/cgo"

type ModuleLoader interface {
	Resolve(js *Isolate, specifier, referrer string) (Value, error)
	Load(js *Isolate, key string) (Value, error)
}

type loaderBinding struct {
	js     *Isolate
	loader ModuleLoader
}

//export antGoResolve
func antGoResolve(data C.uintptr_t, specifier, referrer *C.char, result *C.ant_value_t) C.bool {
	bound := cgo.Handle(data).Value().(*loaderBinding)
	from, to := C.GoString(specifier), C.GoString(referrer)
	return bound.js.settle(result, func() (Value, error) { return bound.loader.Resolve(bound.js, from, to) })
}

//export antGoLoad
func antGoLoad(data C.uintptr_t, key *C.char, result *C.ant_value_t) C.bool {
	bound := cgo.Handle(data).Value().(*loaderBinding)
	name := C.GoString(key)
	return bound.js.settle(result, func() (Value, error) { return bound.loader.Load(bound.js, name) })
}
