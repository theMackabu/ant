package ant

/*
#cgo pkg-config: libant
#include <stdlib.h>
#include "shim.h"
*/
import "C"

import (
	"context"
	"errors"
	"fmt"
	"runtime"
	"runtime/cgo"
	"strings"
	"sync"
	"sync/atomic"
	"unsafe"
)

type Option func(*config)

type config struct {
	bare          bool
	web           bool
	interruptible bool
	args          []string
	heapLimit     uint64
}

func Bare() Option {
	return func(c *config) { c.bare = true }
}

func Web() Option {
	return func(c *config) { c.web = true }
}

func Interruptible() Option {
	return func(c *config) { c.interruptible = true }
}

func Args(args ...string) Option {
	return func(c *config) { c.args = append([]string(nil), args...) }
}

func HeapLimit(bytes uint64) Option {
	return func(c *config) { c.heapLimit = bytes }
}

type releaseQueue struct {
	mu      sync.Mutex
	ids     []uint32
	pending atomic.Int32
	closed  bool
}

func (q *releaseQueue) push(id uint32) {
	q.mu.Lock()
	if !q.closed {
		q.ids = append(q.ids, id)
		q.pending.Add(1)
	}
	q.mu.Unlock()
}

func (q *releaseQueue) take() []uint32 {
	q.mu.Lock()
	ids := q.ids
	q.ids = nil
	q.pending.Store(0)
	q.mu.Unlock()
	return ids
}

func (q *releaseQueue) close() {
	q.mu.Lock()
	q.closed = true
	q.ids = nil
	q.pending.Store(0)
	q.mu.Unlock()
}

type interrupter struct {
	mu  sync.Mutex
	ptr *C.ant_t
}

func (i *interrupter) open(ptr *C.ant_t) {
	i.mu.Lock()
	i.ptr = ptr
	i.mu.Unlock()
}

func (i *interrupter) close() {
	i.mu.Lock()
	i.ptr = nil
	i.mu.Unlock()
}

func (i *interrupter) interrupt() {
	i.mu.Lock()
	if i.ptr != nil {
		C.Ant_Embed_Interrupt(i.ptr)
	}
	i.mu.Unlock()
}

type Isolate struct {
	ptr           *C.ant_t
	thread        C.uintptr_t
	queue         *releaseQueue
	stop          *interrupter
	loader        cgo.Handle
	uncaught      cgo.Handle
	argv          **C.char
	argc          int
	depth         int
	bindings      int
	interruptible bool
}

var emptyText [1]byte

func text(s string) (*C.char, C.size_t) {
	if len(s) == 0 {
		return (*C.char)(unsafe.Pointer(&emptyText[0])), 0
	}
	return (*C.char)(unsafe.Pointer(unsafe.StringData(s))), C.size_t(len(s))
}

func Version() string {
	return C.GoString(C.Ant_Embed_Version())
}

func NewIsolate(options ...Option) (*Isolate, error) {
	var cfg config
	for _, option := range options {
		option(&cfg)
	}
	for _, arg := range cfg.args {
		if strings.IndexByte(arg, 0) >= 0 {
			return nil, errors.New("ant: isolate arguments must not contain NUL bytes")
		}
	}

	js := &Isolate{queue: &releaseQueue{}, stop: &interrupter{}, argc: len(cfg.args), interruptible: cfg.interruptible}
	raw := C.ant_embed_options_t{}
	if cfg.bare {
		raw.flags |= C.ANT_EMBED_BARE
	}
	if cfg.web {
		raw.flags |= C.ANT_EMBED_WEB
	}
	if cfg.interruptible {
		raw.flags |= C.ANT_EMBED_INTERRUPTIBLE
	}
	raw.heap_limit = C.size_t(cfg.heapLimit)

	if js.argc > 0 {
		js.argv = (**C.char)(C.calloc(C.size_t(js.argc+1), C.size_t(unsafe.Sizeof((*C.char)(nil)))))
		for index, arg := range cfg.args {
			unsafe.Slice(js.argv, js.argc)[index] = C.CString(arg)
		}
		raw.argc = C.int(js.argc)
		raw.argv = js.argv
	}

	runtime.LockOSThread()
	js.thread = C.ant_go_thread()
	js.ptr = C.Ant_Embed_Create(&raw)

	if js.ptr == nil {
		js.freeArgs()
		runtime.UnlockOSThread()
		return nil, errors.New("ant: failed to create an isolate")
	}
	js.stop.open(js.ptr)
	return js, nil
}

func NewBareIsolate() (*Isolate, error) {
	return NewIsolate(Bare())
}

func Run(fn func(js *Isolate) error, options ...Option) error {
	js, err := NewIsolate(options...)
	if err != nil {
		return err
	}
	defer js.Close()
	return fn(js)
}

func (js *Isolate) freeArgs() {
	if js.argv == nil {
		return
	}
	for _, arg := range unsafe.Slice(js.argv, js.argc) {
		C.free(unsafe.Pointer(arg))
	}
	C.free(unsafe.Pointer(js.argv))
	js.argv = nil
}

func (js *Isolate) Closed() bool {
	return js.ptr == nil
}

func (js *Isolate) Close() {
	if js.ptr == nil {
		return
	}
	if C.ant_go_thread() != js.thread {
		panic("ant: Close called from a thread other than the one that created the isolate")
	}
	if js.depth > 0 {
		panic("ant: Close called from inside a host function or module loader")
	}

	js.queue.close()
	js.stop.close()
	C.Ant_Embed_Destroy(js.ptr)
	js.ptr = nil

	if js.loader != 0 {
		js.loader.Delete()
		js.loader = 0
	}
	if js.uncaught != 0 {
		js.uncaught.Delete()
		js.uncaught = 0
	}
	js.freeArgs()
	runtime.UnlockOSThread()
}

func (js *Isolate) enter() {
	if js.ptr == nil {
		panic("ant: isolate is closed")
	}
	if C.ant_go_thread() != js.thread {
		panic("ant: isolate used from a thread other than the one that created it")
	}
	if js.queue.pending.Load() != 0 {
		for _, id := range js.queue.take() {
			C.Ant_Embed_Release(js.ptr, C.ant_embed_handle_t(id))
		}
	}
}

func (js *Isolate) finish(ok C.bool, out C.ant_value_t) (Value, error) {
	value := js.wrap(out)
	if ok {
		return value, nil
	}
	return Value{}, js.thrown(value)
}

func (js *Isolate) check(ok C.bool, out C.ant_value_t) error {
	if ok {
		return nil
	}
	return js.thrown(js.wrap(out))
}

func (js *Isolate) Global() Value {
	js.enter()
	return js.wrap(C.Ant_Embed_Global(js.ptr))
}

func (js *Isolate) Undefined() Value {
	js.enter()
	return Value{js: js, raw: C.Ant_Embed_Undefined()}
}

func (js *Isolate) Null() Value {
	js.enter()
	return Value{js: js, raw: C.Ant_Embed_Null()}
}

func (js *Isolate) Bool(value bool) Value {
	js.enter()
	return Value{js: js, raw: C.Ant_Embed_FromBoolean(C.bool(value))}
}

func (js *Isolate) Number(value float64) Value {
	js.enter()
	return Value{js: js, raw: C.Ant_Embed_FromNumber(C.double(value))}
}

func (js *Isolate) String(value string) Value {
	js.enter()
	data, size := text(value)
	return js.wrap(C.Ant_Embed_CreateString(js.ptr, data, size))
}

func (js *Isolate) Object() Value {
	js.enter()
	return js.wrap(C.Ant_Embed_CreateObject(js.ptr))
}

func (js *Isolate) Array() Value {
	js.enter()
	return js.wrap(C.Ant_Embed_CreateArray(js.ptr))
}

func (js *Isolate) Promise() Value {
	js.enter()
	return js.wrap(C.Ant_Embed_CreatePromise(js.ptr))
}

func (js *Isolate) Error(kind ErrorKind, message string) Value {
	js.enter()
	return js.wrap(js.errorRaw(kind, message))
}

func (js *Isolate) Function(name string, arity int, fn Func) Value {
	js.enter()
	if fn == nil {
		panic("ant: Function called with a nil Func")
	}
	if arity < 0 {
		arity = 0
	}

	handle := cgo.NewHandle(&binding{js: js, fn: fn})
	js.bindings++
	data, size := text(name)
	return js.wrap(C.ant_go_create_function(js.ptr, data, size, C.uint32_t(arity), C.uintptr_t(handle)))
}

func (js *Isolate) External(data any) Value {
	js.enter()
	handle := cgo.NewHandle(&binding{js: js, data: data})
	js.bindings++
	return js.wrap(C.ant_go_create_external(js.ptr, C.uintptr_t(handle)))
}

func (js *Isolate) Eval(source string) (Value, error) {
	js.enter()
	var out C.ant_value_t
	data, size := text(source)
	ok := C.Ant_Embed_Eval(js.ptr, data, size, &out)
	return js.finish(ok, out)
}

func (js *Isolate) EvalContext(ctx context.Context, source string) (Value, error) {
	js.enter()
	if !js.interruptible {
		return Value{}, errors.New("ant: EvalContext needs an isolate created with Interruptible()")
	}
	if err := ctx.Err(); err != nil {
		return Value{}, err
	}

	fired := make(chan struct{})
	cancel := context.AfterFunc(ctx, func() {
		js.stop.interrupt()
		close(fired)
	})

	value, err := js.Eval(source)
	if cancel() {
		return value, err
	}
	<-fired

	var failure *Error
	if errors.As(err, &failure) && failure.Interrupted() {
		return Value{}, fmt.Errorf("%w: %w", ctx.Err(), err)
	}
	C.Ant_Embed_ClearInterrupt(js.ptr)
	return value, err
}

func (js *Isolate) Interruptible() bool {
	return js.interruptible
}

func (js *Isolate) Interrupt() {
	js.stop.interrupt()
}

func (js *Isolate) ClearInterrupt() {
	js.enter()
	C.Ant_Embed_ClearInterrupt(js.ptr)
}

func (js *Isolate) EvalModule(name, source string) (Value, error) {
	js.enter()
	var out C.ant_value_t
	nameData, nameSize := text(name)
	data, size := text(source)
	ok := C.Ant_Embed_EvalModule(js.ptr, nameData, nameSize, data, size, &out)
	return js.finish(ok, out)
}

func (js *Isolate) Import(specifier string) (Value, error) {
	js.enter()
	var out C.ant_value_t
	data, size := text(specifier)
	ok := C.Ant_Embed_Import(js.ptr, data, size, &out)
	return js.finish(ok, out)
}

func (js *Isolate) RegisterModule(specifier, source string) error {
	js.enter()
	nameData, nameSize := text(specifier)
	data, size := text(source)
	if C.Ant_Embed_RegisterModule(js.ptr, nameData, nameSize, data, size) {
		return nil
	}
	return &Error{Message: "module specifier '" + specifier + "' is invalid or already taken"}
}

func (js *Isolate) SetModuleLoader(loader ModuleLoader) {
	js.enter()
	previous := js.loader
	js.loader = 0

	if loader != nil {
		js.loader = cgo.NewHandle(&loaderBinding{js: js, loader: loader})
	}
	C.ant_go_set_module_loader(js.ptr, C.uintptr_t(js.loader))

	if previous != 0 {
		previous.Delete()
	}
}

func (js *Isolate) SetUncaughtHandler(handler UncaughtHandler) {
	js.enter()
	previous := js.uncaught
	js.uncaught = 0

	if handler != nil {
		js.uncaught = cgo.NewHandle(&uncaughtBinding{js: js, handler: handler})
	}
	C.ant_go_set_uncaught_handler(js.ptr, C.uintptr_t(js.uncaught))

	if previous != 0 {
		previous.Delete()
	}
}

func (js *Isolate) Wait(value Value) (Value, error) {
	js.enter()
	var out C.ant_value_t
	ok := C.Ant_Embed_Await(js.ptr, js.rawOf(value), &out)
	runtime.KeepAlive(value.root)
	return js.finish(ok, out)
}

func (js *Isolate) RunMicrotasks() {
	js.enter()
	C.Ant_Embed_RunMicrotasks(js.ptr)
}

func (js *Isolate) RunLoop() {
	js.enter()
	C.Ant_Embed_RunLoop(js.ptr)
}

func (js *Isolate) Poll() bool {
	js.enter()
	return bool(C.Ant_Embed_Poll(js.ptr))
}

func (js *Isolate) CollectGarbage() {
	js.enter()
	C.Ant_Embed_CollectGarbage(js.ptr)
}
