package ant

/*
#include "shim.h"
*/
import "C"

import (
	"fmt"
	"runtime"
	"runtime/cgo"
	"unsafe"
)

type Type int

const (
	TypeUndefined Type = C.ANT_EMBED_TYPE_UNDEFINED
	TypeNull      Type = C.ANT_EMBED_TYPE_NULL
	TypeBoolean   Type = C.ANT_EMBED_TYPE_BOOLEAN
	TypeNumber    Type = C.ANT_EMBED_TYPE_NUMBER
	TypeBigInt    Type = C.ANT_EMBED_TYPE_BIGINT
	TypeString    Type = C.ANT_EMBED_TYPE_STRING
	TypeSymbol    Type = C.ANT_EMBED_TYPE_SYMBOL
	TypeObject    Type = C.ANT_EMBED_TYPE_OBJECT
	TypeFunction  Type = C.ANT_EMBED_TYPE_FUNCTION
)

func (t Type) String() string {
	switch t {
	case TypeUndefined:
		return "undefined"
	case TypeNull:
		return "null"
	case TypeBoolean:
		return "boolean"
	case TypeNumber:
		return "number"
	case TypeBigInt:
		return "bigint"
	case TypeString:
		return "string"
	case TypeSymbol:
		return "symbol"
	case TypeObject:
		return "object"
	case TypeFunction:
		return "function"
	}
	return fmt.Sprintf("Type(%d)", int(t))
}

type PromiseState int

const (
	NotPromise PromiseState = C.ANT_EMBED_PROMISE_INVALID
	Pending    PromiseState = C.ANT_EMBED_PROMISE_PENDING
	Fulfilled  PromiseState = C.ANT_EMBED_PROMISE_FULFILLED
	Rejected   PromiseState = C.ANT_EMBED_PROMISE_REJECTED
)

func (state PromiseState) String() string {
	switch state {
	case Pending:
		return "pending"
	case Fulfilled:
		return "fulfilled"
	case Rejected:
		return "rejected"
	}
	return "not a promise"
}

type root struct {
	id      uint32
	cleanup runtime.Cleanup
}

type Value struct {
	js   *Isolate
	raw  C.ant_value_t
	root *root
}

func (js *Isolate) wrap(raw C.ant_value_t) Value {
	id := uint32(C.Ant_Embed_Retain(js.ptr, raw))
	if id == 0 {
		return Value{js: js, raw: raw}
	}

	held := &root{id: id}
	held.cleanup = runtime.AddCleanup(held, js.queue.push, id)
	return Value{js: js, raw: raw, root: held}
}

func (js *Isolate) rawOf(value Value) C.ant_value_t {
	if value.js == nil {
		return C.Ant_Embed_Undefined()
	}
	if value.js != js {
		panic("ant: value belongs to another isolate")
	}
	if value.root != nil && value.root.id == 0 {
		panic("ant: use of a released Value")
	}
	return value.raw
}

func (js *Isolate) stringData(raw C.ant_value_t) (string, bool) {
	if C.Ant_Embed_TypeOf(raw) != C.ANT_EMBED_TYPE_STRING {
		return "", false
	}
	var size C.size_t
	data := C.Ant_Embed_StringData(js.ptr, raw, &size)
	if data == nil {
		return "", false
	}
	return string(unsafe.Slice((*byte)(unsafe.Pointer(data)), int(size))), true
}

func (js *Isolate) ValueOf(value any) Value {
	js.enter()
	switch value := value.(type) {
	case nil:
		return Value{js: js, raw: C.Ant_Embed_Null()}
	case Value:
		return Value{js: js, raw: js.rawOf(value), root: value.root}
	case bool:
		return js.Bool(value)
	case string:
		return js.String(value)
	case float64:
		return js.Number(value)
	case float32:
		return js.Number(float64(value))
	case int:
		return js.Number(float64(value))
	case int8:
		return js.Number(float64(value))
	case int16:
		return js.Number(float64(value))
	case int32:
		return js.Number(float64(value))
	case int64:
		return js.Number(float64(value))
	case uint:
		return js.Number(float64(value))
	case uint8:
		return js.Number(float64(value))
	case uint16:
		return js.Number(float64(value))
	case uint32:
		return js.Number(float64(value))
	case uint64:
		return js.Number(float64(value))
	case Func:
		return js.Function("", 0, value)
	case func(*Call) (Value, error):
		return js.Function("", 0, value)
	case []any:
		array := js.Array()
		for _, item := range value {
			array.Push(item)
		}
		return array
	case []Value:
		array := js.Array()
		for _, item := range value {
			array.Push(item)
		}
		return array
	case map[string]any:
		object := js.Object()
		for key, item := range value {
			if err := object.Set(key, item); err != nil {
				panic(err)
			}
		}
		return object
	}
	panic(fmt.Sprintf("ant: ValueOf cannot convert %T", value))
}

func (js *Isolate) valuesOf(args []any) ([]Value, *C.ant_value_t, C.size_t) {
	if len(args) == 0 {
		return nil, nil, 0
	}
	values := make([]Value, len(args))
	raws := make([]C.ant_value_t, len(args))
	for index, arg := range args {
		values[index] = js.ValueOf(arg)
		raws[index] = values[index].raw
	}
	return values, unsafe.SliceData(raws), C.size_t(len(raws))
}

func (v Value) enter() *Isolate {
	if v.js == nil {
		panic("ant: use of the zero Value")
	}
	v.js.enter()
	if v.root != nil && v.root.id == 0 {
		panic("ant: use of a released Value")
	}
	return v.js
}

func (v Value) Isolate() *Isolate {
	return v.js
}

func (v Value) IsZero() bool {
	return v.js == nil
}

func (v Value) Release() {
	if v.js == nil || v.root == nil || v.root.id == 0 || v.js.ptr == nil {
		return
	}
	v.js.enter()
	v.root.cleanup.Stop()
	C.Ant_Embed_Release(v.js.ptr, C.ant_embed_handle_t(v.root.id))
	v.root.id = 0
}

func (v Value) Type() Type {
	v.enter()
	kind := Type(C.Ant_Embed_TypeOf(v.raw))
	runtime.KeepAlive(v.root)
	return kind
}

func (v Value) IsUndefined() bool {
	return v.Type() == TypeUndefined
}

func (v Value) IsNull() bool {
	return v.Type() == TypeNull
}

func (v Value) IsNullish() bool {
	kind := v.Type()
	return kind == TypeUndefined || kind == TypeNull
}

func (v Value) IsBool() bool {
	return v.Type() == TypeBoolean
}

func (v Value) IsNumber() bool {
	return v.Type() == TypeNumber
}

func (v Value) IsString() bool {
	return v.Type() == TypeString
}

func (v Value) IsObject() bool {
	return v.Type() == TypeObject
}

func (v Value) IsFunction() bool {
	return v.Type() == TypeFunction
}

func (v Value) IsArray() bool {
	v.enter()
	result := bool(C.Ant_Embed_IsArray(v.raw))
	runtime.KeepAlive(v.root)
	return result
}

func (v Value) IsPromise() bool {
	v.enter()
	result := bool(C.Ant_Embed_IsPromise(v.raw))
	runtime.KeepAlive(v.root)
	return result
}

func (v Value) IsError() bool {
	v.enter()
	result := bool(C.Ant_Embed_IsError(v.raw))
	runtime.KeepAlive(v.root)
	return result
}

func (v Value) IsProxy() bool {
	v.enter()
	result := bool(C.Ant_Embed_IsProxy(v.raw))
	runtime.KeepAlive(v.root)
	return result
}

func (v Value) Truthy() bool {
	js := v.enter()
	result := bool(C.Ant_Embed_ToBoolean(js.ptr, v.raw))
	runtime.KeepAlive(v.root)
	return result
}

func (v Value) AsBool() (bool, bool) {
	if !v.IsBool() {
		return false, false
	}
	return v.Truthy(), true
}

func (v Value) AsNumber() (float64, bool) {
	if !v.IsNumber() {
		return 0, false
	}
	return float64(C.Ant_Embed_AsNumber(v.raw)), true
}

func (v Value) AsString() (string, bool) {
	js := v.enter()
	result, ok := js.stringData(v.raw)
	runtime.KeepAlive(v.root)
	return result, ok
}

func (v Value) ToNumber() (float64, error) {
	js := v.enter()
	var number C.double
	var out C.ant_value_t
	ok := C.Ant_Embed_ToNumber(js.ptr, v.raw, &number, &out)
	runtime.KeepAlive(v.root)
	if err := js.check(ok, out); err != nil {
		return 0, err
	}
	return float64(number), nil
}

func (v Value) described(ok C.bool, out C.ant_value_t) (string, error) {
	if err := v.js.check(ok, out); err != nil {
		return "", err
	}
	result, _ := v.js.stringData(out)
	return result, nil
}

func (v Value) ToString() (string, error) {
	js := v.enter()
	var out C.ant_value_t
	ok := C.Ant_Embed_ToString(js.ptr, v.raw, &out)
	runtime.KeepAlive(v.root)
	return v.described(ok, out)
}

func (v Value) Inspect() (string, error) {
	js := v.enter()
	var out C.ant_value_t
	ok := C.Ant_Embed_Inspect(js.ptr, v.raw, &out)
	runtime.KeepAlive(v.root)
	return v.described(ok, out)
}

func (v Value) String() string {
	if v.js == nil {
		return "<zero Value>"
	}
	result, err := v.ToString()
	if err != nil {
		return "<" + err.Error() + ">"
	}
	return result
}

func (v Value) StrictEquals(other Value) bool {
	js := v.enter()
	result := bool(C.Ant_Embed_StrictEquals(js.ptr, v.raw, js.rawOf(other)))
	runtime.KeepAlive(v.root)
	runtime.KeepAlive(other.root)
	return result
}

func (v Value) Get(key string) (Value, error) {
	js := v.enter()
	var out C.ant_value_t
	data, size := text(key)
	ok := C.Ant_Embed_Get(js.ptr, v.raw, data, size, &out)
	runtime.KeepAlive(v.root)
	return js.finish(ok, out)
}

func (v Value) Set(key string, value any) error {
	js := v.enter()
	item := js.ValueOf(value)
	var out C.ant_value_t
	data, size := text(key)
	ok := C.Ant_Embed_Set(js.ptr, v.raw, data, size, item.raw, &out)
	runtime.KeepAlive(v.root)
	runtime.KeepAlive(item.root)
	return js.check(ok, out)
}

func (v Value) Has(key string) (bool, error) {
	js := v.enter()
	var out C.ant_value_t
	data, size := text(key)
	ok := C.Ant_Embed_Has(js.ptr, v.raw, data, size, &out)
	runtime.KeepAlive(v.root)
	return v.flag(ok, out)
}

func (v Value) Delete(key string) (bool, error) {
	js := v.enter()
	var out C.ant_value_t
	data, size := text(key)
	ok := C.Ant_Embed_Delete(js.ptr, v.raw, data, size, &out)
	runtime.KeepAlive(v.root)
	return v.flag(ok, out)
}

func (v Value) flag(ok C.bool, out C.ant_value_t) (bool, error) {
	if err := v.js.check(ok, out); err != nil {
		return false, err
	}
	return bool(C.Ant_Embed_ToBoolean(v.js.ptr, out)), nil
}

func (v Value) GetValue(key Value) (Value, error) {
	js := v.enter()
	var out C.ant_value_t
	ok := C.Ant_Embed_GetValue(js.ptr, v.raw, js.rawOf(key), &out)
	runtime.KeepAlive(v.root)
	runtime.KeepAlive(key.root)
	return js.finish(ok, out)
}

func (v Value) SetValue(key Value, value any) error {
	js := v.enter()
	item := js.ValueOf(value)
	name := js.rawOf(key)
	var out C.ant_value_t

	if kind := C.Ant_Embed_TypeOf(name); kind != C.ANT_EMBED_TYPE_STRING && kind != C.ANT_EMBED_TYPE_SYMBOL {
		if err := js.check(C.Ant_Embed_ToString(js.ptr, name, &out), out); err != nil {
			return err
		}
		name = out
	}

	ok := C.Ant_Embed_SetValue(js.ptr, v.raw, name, item.raw, &out)
	runtime.KeepAlive(v.root)
	runtime.KeepAlive(key.root)
	runtime.KeepAlive(item.root)
	return js.check(ok, out)
}

func (v Value) HasValue(key Value) (bool, error) {
	js := v.enter()
	var out C.ant_value_t
	ok := C.Ant_Embed_HasValue(js.ptr, v.raw, js.rawOf(key), &out)
	runtime.KeepAlive(v.root)
	runtime.KeepAlive(key.root)
	return v.flag(ok, out)
}

func (v Value) DeleteValue(key Value) (bool, error) {
	js := v.enter()
	var out C.ant_value_t
	ok := C.Ant_Embed_DeleteValue(js.ptr, v.raw, js.rawOf(key), &out)
	runtime.KeepAlive(v.root)
	runtime.KeepAlive(key.root)
	return v.flag(ok, out)
}

func (v Value) Index(index int) (Value, error) {
	js := v.enter()
	if index < 0 {
		return Value{}, Errorf(RangeError, "index %d is out of range", index)
	}
	var out C.ant_value_t
	ok := C.Ant_Embed_GetIndex(js.ptr, v.raw, C.uint32_t(index), &out)
	runtime.KeepAlive(v.root)
	return js.finish(ok, out)
}

func (v Value) SetIndex(index int, value any) error {
	js := v.enter()
	if index < 0 {
		return Errorf(RangeError, "index %d is out of range", index)
	}
	item := js.ValueOf(value)
	var out C.ant_value_t
	ok := C.Ant_Embed_SetIndex(js.ptr, v.raw, C.uint32_t(index), item.raw, &out)
	runtime.KeepAlive(v.root)
	runtime.KeepAlive(item.root)
	return js.check(ok, out)
}

func (v Value) Keys() ([]string, error) {
	js := v.enter()
	var out C.ant_value_t
	ok := C.Ant_Embed_Keys(js.ptr, v.raw, &out)
	runtime.KeepAlive(v.root)

	keys, err := js.finish(ok, out)
	if err != nil {
		return nil, err
	}
	defer keys.Release()

	names := make([]string, keys.Len())
	for index := range names {
		var item C.ant_value_t
		if err := js.check(C.Ant_Embed_GetIndex(js.ptr, keys.raw, C.uint32_t(index), &item), item); err != nil {
			return nil, err
		}
		names[index], _ = js.stringData(item)
	}
	return names, nil
}

func (v Value) Len() int {
	js := v.enter()
	length := int(C.Ant_Embed_ArrayLength(js.ptr, v.raw))
	runtime.KeepAlive(v.root)
	return length
}

func (v Value) Push(value any) {
	js := v.enter()
	item := js.ValueOf(value)
	C.Ant_Embed_ArrayPush(js.ptr, v.raw, item.raw)
	runtime.KeepAlive(v.root)
	runtime.KeepAlive(item.root)
}

func (v Value) Slice() ([]Value, error) {
	items := make([]Value, v.Len())
	for index := range items {
		item, err := v.Index(index)
		if err != nil {
			return nil, err
		}
		items[index] = item
	}
	return items, nil
}

func (v Value) Call(this Value, args ...any) (Value, error) {
	js := v.enter()
	receiver := js.rawOf(this)
	values, raws, count := js.valuesOf(args)

	var out C.ant_value_t
	ok := C.Ant_Embed_Call(js.ptr, v.raw, receiver, raws, count, &out)
	runtime.KeepAlive(v.root)
	runtime.KeepAlive(this.root)
	runtime.KeepAlive(values)
	return js.finish(ok, out)
}

func (v Value) CallMethod(name string, args ...any) (Value, error) {
	method, err := v.Get(name)
	if err != nil {
		return Value{}, err
	}
	defer method.Release()
	return method.Call(v, args...)
}

func (v Value) Construct(args ...any) (Value, error) {
	js := v.enter()
	values, raws, count := js.valuesOf(args)

	var out C.ant_value_t
	ok := C.Ant_Embed_Construct(js.ptr, v.raw, raws, count, &out)
	runtime.KeepAlive(v.root)
	runtime.KeepAlive(values)
	return js.finish(ok, out)
}

func (v Value) Resolve(value any) {
	js := v.enter()
	item := js.ValueOf(value)
	C.Ant_Embed_ResolvePromise(js.ptr, v.raw, item.raw)
	runtime.KeepAlive(v.root)
	runtime.KeepAlive(item.root)
}

func (v Value) Reject(value any) {
	js := v.enter()
	item := js.ValueOf(value)
	C.Ant_Embed_RejectPromise(js.ptr, v.raw, item.raw)
	runtime.KeepAlive(v.root)
	runtime.KeepAlive(item.root)
}

func (v Value) PromiseState() (PromiseState, Value) {
	js := v.enter()
	if !bool(C.Ant_Embed_IsPromise(v.raw)) {
		return NotPromise, Value{}
	}

	var out C.ant_value_t
	state := PromiseState(C.Ant_Embed_PromiseState(js.ptr, v.raw, &out))
	runtime.KeepAlive(v.root)

	if state != Fulfilled && state != Rejected {
		return state, Value{}
	}
	return state, js.wrap(out)
}

func (v Value) External() (any, bool) {
	v.enter()
	data := C.ant_go_external_data(v.raw)
	runtime.KeepAlive(v.root)
	if data == 0 {
		return nil, false
	}
	return cgo.Handle(data).Value().(*binding).data, true
}

func ExternalOf[T any](v Value) (T, bool) {
	data, ok := v.External()
	if !ok {
		var zero T
		return zero, false
	}
	typed, ok := data.(T)
	return typed, ok
}
