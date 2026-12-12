package ant

import (
	"context"
	"errors"
	"fmt"
	"runtime"
	"strings"
	"sync"
	"testing"
	"time"
	"weak"
)

func run(t *testing.T, body func(js *Isolate), options ...Option) {
	t.Helper()
	err := Run(func(js *Isolate) error {
		body(js)
		return nil
	}, options...)
	if err != nil {
		t.Fatal(err)
	}
}

func eval(t *testing.T, js *Isolate, source string) Value {
	t.Helper()
	value, err := js.Eval(source)
	if err != nil {
		t.Fatalf("eval %q: %v", source, err)
	}
	return value
}

func must[T any](value T, err error) func(t *testing.T) T {
	return func(t *testing.T) T {
		t.Helper()
		if err != nil {
			t.Fatal(err)
		}
		return value
	}
}

func check(t *testing.T, err error) {
	t.Helper()
	if err != nil {
		t.Fatal(err)
	}
}

func wantNumber(t *testing.T, value Value, want float64) {
	t.Helper()
	if got, ok := value.AsNumber(); !ok || got != want {
		t.Fatalf("got %v (number %v), want %v", value, ok, want)
	}
}

func wantString(t *testing.T, value Value, want string) {
	t.Helper()
	if got, ok := value.AsString(); !ok || got != want {
		t.Fatalf("got %q (string %v), want %q", got, ok, want)
	}
}

func wantError(t *testing.T, err error, message string) *Error {
	t.Helper()
	var failure *Error
	if !errors.As(err, &failure) {
		t.Fatalf("got %v, want an *ant.Error saying %q", err, message)
	}
	if failure.Message != message {
		t.Fatalf("got error %q, want %q", failure.Message, message)
	}
	return failure
}

func panicMessage(body func()) (message string) {
	defer func() {
		if cause := recover(); cause != nil {
			message = fmt.Sprint(cause)
		}
	}()
	body()
	return ""
}

func churn(t *testing.T, js *Isolate) {
	t.Helper()
	for range 3 {
		eval(t, js, "for (let i = 0; i < 20000; i++) ({ junk: [i, 'x' + i] })")
		js.CollectGarbage()
	}
}

func settle(condition func() bool) bool {
	deadline := time.Now().Add(10 * time.Second)
	for time.Now().Before(deadline) {
		runtime.GC()
		if condition() {
			return true
		}
		time.Sleep(time.Millisecond)
	}
	return condition()
}

func TestVersion(t *testing.T) {
	if Version() == "" {
		t.Fatal("empty version")
	}
}

func TestValuesRoundTrip(t *testing.T) {
	run(t, func(js *Isolate) {
		wantNumber(t, eval(t, js, "1 + 2 * 3"), 7)
		wantString(t, eval(t, js, "'a' + 'b'"), "ab")

		if flag, ok := eval(t, js, "true").AsBool(); !ok || !flag {
			t.Fatal("true did not round trip")
		}
		if _, ok := eval(t, js, "'x'").AsNumber(); ok {
			t.Fatal("a string is not a number")
		}
		if _, ok := eval(t, js, "1").AsString(); ok {
			t.Fatal("a number is not a string")
		}
		if _, ok := eval(t, js, "1").AsBool(); ok {
			t.Fatal("a number is not a boolean")
		}

		types := map[string]Type{
			"undefined":  TypeUndefined,
			"null":       TypeNull,
			"false":      TypeBoolean,
			"1.5":        TypeNumber,
			"10n":        TypeBigInt,
			"'text'":     TypeString,
			"Symbol()":   TypeSymbol,
			"new Map()":  TypeObject,
			"Math.max":   TypeFunction,
			"(class {})": TypeFunction,
		}
		for source, want := range types {
			if got := eval(t, js, source).Type(); got != want {
				t.Fatalf("typeof %s: got %v, want %v", source, got, want)
			}
		}

		if js.Undefined().Type() != TypeUndefined || !js.Undefined().IsNullish() || !js.Null().IsNull() {
			t.Fatal("undefined and null constructors")
		}
		if !eval(t, js, "[1]").IsArray() || !eval(t, js, "Promise.resolve()").IsPromise() {
			t.Fatal("array and promise inspection")
		}
		if !eval(t, js, "new TypeError('x')").IsError() || js.Object().IsError() {
			t.Fatal("error inspection")
		}

		unicode := js.String("héllo \U0001f41c")
		wantString(t, unicode, "héllo \U0001f41c")
		wantNumber(t, must(unicode.Get("length"))(t), 8)
		wantString(t, js.String(""), "")
		wantString(t, js.String("nul\x00byte"), "nul\x00byte")

		if number := must(eval(t, js, "'42'").ToNumber())(t); number != 42 {
			t.Fatalf("ToNumber gave %v", number)
		}
		if _, err := eval(t, js, "Symbol()").ToNumber(); err == nil {
			t.Fatal("ToNumber of a symbol must throw")
		}
		if joined := must(eval(t, js, "[1, [2, 3]]").ToString())(t); joined != "1,2,3" {
			t.Fatalf("ToString gave %q", joined)
		}
		if custom := fmt.Sprint(eval(t, js, "({ toString() { return 'custom' } })")); custom != "custom" {
			t.Fatalf("String gave %q", custom)
		}
		if failed := eval(t, js, "({ toString() { throw new Error('no text') } })").String(); failed != "<Error: no text>" {
			t.Fatalf("String of a throwing value gave %q", failed)
		}

		if eval(t, js, "0").Truthy() || eval(t, js, "''").Truthy() || !eval(t, js, "({})").Truthy() {
			t.Fatal("truthiness")
		}
		if !js.String("same").StrictEquals(eval(t, js, "'sa' + 'me'")) || js.Number(1).StrictEquals(js.String("1")) {
			t.Fatal("strict equality")
		}

		if !js.ValueOf(3).StrictEquals(js.Number(3)) || !js.ValueOf(uint8(3)).StrictEquals(js.Number(3)) {
			t.Fatal("ValueOf integers")
		}
		if !js.ValueOf(nil).IsNull() || !js.ValueOf(Value{}).IsUndefined() || !js.ValueOf(true).Truthy() {
			t.Fatal("ValueOf nil, zero Value and bool")
		}
		nested := js.ValueOf(map[string]any{"list": []any{1, "two", nil}, "flag": false})
		check(t, js.Global().Set("nested", nested))
		wantString(t, eval(t, js, "JSON.stringify(nested.list) + nested.flag"), `[1,"two",null]false`)

		if message := panicMessage(func() { js.ValueOf(struct{}{}) }); !strings.Contains(message, "cannot convert struct {}") {
			t.Fatalf("ValueOf of an unsupported type: %q", message)
		}
	})
}

func TestObjectsAndArrays(t *testing.T) {
	run(t, func(js *Isolate) {
		object := js.Object()
		check(t, object.Set("name", "ant"))
		check(t, object.Set("count", 3))
		check(t, object.Set("nested", eval(t, js, "({ deep: [1, 2, 3] })")))

		wantString(t, must(object.Get("name"))(t), "ant")
		if !must(object.Get("missing"))(t).IsUndefined() {
			t.Fatal("missing property must be undefined")
		}
		if !must(object.Has("count"))(t) || !must(object.Delete("count"))(t) || must(object.Has("count"))(t) {
			t.Fatal("has and delete by name")
		}
		if keys := must(object.Keys())(t); strings.Join(keys, ",") != "name,nested" {
			t.Fatalf("keys: %v", keys)
		}
		if deep := must(must(object.Get("nested"))(t).Get("deep"))(t); deep.Len() != 3 {
			t.Fatalf("nested array length %d", deep.Len())
		}

		symbol := eval(t, js, "Symbol.for('key')")
		if must(object.HasValue(symbol))(t) {
			t.Fatal("symbol key present before it is set")
		}
		check(t, object.SetValue(symbol, 9))
		wantNumber(t, must(object.GetValue(symbol))(t), 9)
		if !must(object.HasValue(symbol))(t) || !must(object.DeleteValue(symbol))(t) || must(object.HasValue(symbol))(t) {
			t.Fatal("has and delete by value")
		}
		if _, err := js.Number(1).HasValue(symbol); err == nil {
			t.Fatal("'in' on a number must throw")
		}
		check(t, object.SetValue(js.Number(7), "seven"))
		wantString(t, must(object.Get("7"))(t), "seven")
		wantString(t, must(object.GetValue(js.Number(7)))(t), "seven")
		if !must(object.HasValue(js.Number(7)))(t) || !must(object.DeleteValue(js.Number(7)))(t) || must(object.Has("7"))(t) {
			t.Fatal("has and delete by a number key")
		}

		if text := must(js.String("quoted").Inspect())(t); text != "'quoted'" {
			t.Fatalf("inspect string: %s", text)
		}
		if text := must(eval(t, js, "[1, 'two']").Inspect())(t); text != "[ 1, 'two' ]" {
			t.Fatalf("inspect array: %s", text)
		}

		array := js.Array()
		for n := range 4 {
			array.Push(n * 10)
		}
		check(t, array.SetIndex(5, "tail"))
		if array.Len() != 6 || object.Len() != 0 {
			t.Fatalf("lengths %d and %d", array.Len(), object.Len())
		}
		wantNumber(t, must(array.Index(2))(t), 20)
		if !must(array.Index(4))(t).IsUndefined() {
			t.Fatal("hole must read as undefined")
		}
		if _, err := array.Index(-1); err == nil {
			t.Fatal("negative index must fail")
		}

		items := must(array.Slice())(t)
		if len(items) != 6 {
			t.Fatalf("slice length %d", len(items))
		}
		wantString(t, items[5], "tail")

		check(t, js.Global().Set("hostArray", array))
		wantNumber(t, eval(t, js, "hostArray.filter(x => typeof x === 'number').length"), 4)
	})
}

func TestErrorsCarryTheThrownValue(t *testing.T) {
	run(t, func(js *Isolate) {
		_, err := js.Eval("let x = {")
		var syntax *Error
		if !errors.As(err, &syntax) || !syntax.Thrown() || !strings.HasPrefix(syntax.Message, "SyntaxError") {
			t.Fatalf("syntax error: %v", err)
		}
		wantString(t, must(syntax.Value.Get("name"))(t), "SyntaxError")

		_, err = js.Eval("throw 42")
		wantNumber(t, wantError(t, err, "42").Value, 42)

		marker := eval(t, js, "globalThis.marker = { tag: 'thrown' }; marker")
		_, err = js.Eval("throw marker")
		if thrown := wantError(t, err, "[object Object]"); !thrown.Value.StrictEquals(marker) {
			t.Fatal("the error must carry the very value that was thrown")
		}

		_, err = eval(t, js, "({ get boom() { throw new RangeError('getter failed') } })").Get("boom")
		wantError(t, err, "RangeError: getter failed")

		err = eval(t, js, "({ set boom(v) { throw new Error('setter failed') } })").Set("boom", 1)
		wantError(t, err, "Error: setter failed")

		_, err = js.Null().Get("x")
		wantError(t, err, "TypeError: Cannot read properties of null")
		if js.Undefined().Set("x", 1) == nil {
			t.Fatal("setting on undefined must fail")
		}
		if _, err := js.Number(1).Call(Value{}); err == nil {
			t.Fatal("calling a number must fail")
		}
		if _, err := eval(t, js, "(() => 1)").Construct(); err == nil {
			t.Fatal("constructing an arrow function must fail")
		}
		if _, err := js.Object().CallMethod("missing"); err == nil {
			t.Fatal("calling a missing method must fail")
		}
		wantNumber(t, eval(t, js, "2 + 2"), 4)

		host := js.Error(RangeError, "out of range")
		if !host.IsError() {
			t.Fatal("host error is not an error object")
		}
		if text := must(host.ToString())(t); text != "RangeError: out of range" {
			t.Fatalf("host error: %s", text)
		}
		for kind, name := range map[ErrorKind]string{
			GenericError: "Error", TypeError: "TypeError", SyntaxError: "SyntaxError",
			ReferenceError: "ReferenceError", RangeError: "RangeError",
		} {
			wantString(t, must(js.Error(kind, "x").Get("name"))(t), name)
			if kind.String() != name {
				t.Fatalf("kind %d is named %s", kind, kind)
			}
		}

		rethrown := Throw(marker)
		if !rethrown.Thrown() || rethrown.Error() != "[object Object]" {
			t.Fatalf("Throw built %v", rethrown)
		}
	})
}

func TestHostFunctions(t *testing.T) {
	run(t, func(js *Isolate) {
		global := js.Global()
		calls := 0

		add := js.Function("add", 2, func(call *Call) (Value, error) {
			calls++
			a, okA := call.Arg(0).AsNumber()
			b, okB := call.Arg(1).AsNumber()
			if !okA || !okB {
				return Value{}, Errorf(TypeError, "add() expects two numbers, got %d", call.Len())
			}
			return call.Isolate().Number(a + b), nil
		})

		check(t, global.Set("add", add))
		wantNumber(t, eval(t, js, "add(10, 32)"), 42)
		wantString(t, eval(t, js, "add.name + ':' + add.length"), "add:2")
		wantNumber(t, must(add.Call(Value{}, 1, 2))(t), 3)
		if calls != 2 {
			t.Fatalf("add ran %d times", calls)
		}

		wantString(t, eval(t, js, "try { add(1) } catch (e) { e.constructor.name + ': ' + e.message }"),
			"TypeError: add() expects two numbers, got 1")
		_, err := add.Call(Value{})
		wantError(t, err, "TypeError: add() expects two numbers, got 0")

		check(t, global.Set("plain", func(call *Call) (Value, error) {
			return Value{}, errors.New("plain failure")
		}))
		wantString(t, eval(t, js, "try { plain() } catch (e) { e.constructor.name + ': ' + e.message }"), "Error: plain failure")

		check(t, global.Set("nothing", func(call *Call) (Value, error) { return Value{}, nil }))
		wantString(t, eval(t, js, "typeof nothing()"), "undefined")

		var escaped *Call
		check(t, global.Set("readThis", js.Function("readThis", 0, func(call *Call) (Value, error) {
			escaped = call
			if call.IsConstruct() || !call.Arg(7).IsUndefined() || !call.NewTarget().IsUndefined() {
				return Value{}, errors.New("unexpected call shape")
			}
			if args := call.Args(); len(args) != 2 || !args[1].Truthy() {
				return Value{}, errors.New("unexpected arguments")
			}
			return call.This().Get("name")
		})))
		wantString(t, eval(t, js, "readThis.call({ name: 'receiver' }, 0, 1)"), "receiver")
		if message := panicMessage(func() { escaped.Arg(0) }); !strings.Contains(message, "after its host function returned") {
			t.Fatalf("a Call kept past its function: %q", message)
		}

		check(t, global.Set("Point", js.Function("Point", 1, func(call *Call) (Value, error) {
			if !call.IsConstruct() {
				return Value{}, Errorf(TypeError, "Point must be called with new")
			}
			return Value{}, call.This().Set("x", call.Arg(0))
		})))
		wantNumber(t, eval(t, js, "const p = new Point(5); p instanceof Point ? p.x : -1"), 5)

		check(t, global.Set("relay", js.Function("relay", 1, func(call *Call) (Value, error) {
			return call.Arg(0).Call(Value{})
		})))
		identity := eval(t, js, `
			const original = { tag: 'original' };
			let same = false;
			try { relay(() => { throw original }) } catch (e) { same = e === original }
			same`)
		if !identity.Truthy() {
			t.Fatal("a JavaScript exception relayed through Go must keep its identity")
		}
		wantNumber(t, eval(t, js, "try { relay(() => { throw 7 }) } catch (e) { e }"), 7)

		check(t, global.Set("explode", js.Function("explode", 0, func(call *Call) (Value, error) {
			panic("kaboom")
		})))
		wantString(t, eval(t, js, "try { explode() } catch (e) { e.message }"), "host function panicked: kaboom")

		check(t, global.Set("nilMap", func(call *Call) (Value, error) {
			var table map[string]int
			table["x"] = 1
			return Value{}, nil
		}))
		if text := eval(t, js, "try { nilMap() } catch (e) { e.message }").String(); !strings.Contains(text, "nil map") {
			t.Fatalf("runtime panic became %q", text)
		}

		check(t, global.Set("nested", func(call *Call) (Value, error) {
			return call.Isolate().Eval("try { explode() } catch (e) { 'inner:' + e.message }")
		}))
		wantString(t, eval(t, js, "nested()"), "inner:host function panicked: kaboom")
		wantNumber(t, eval(t, js, "add(1, 1)"), 2)

		check(t, global.Set("closer", func(call *Call) (Value, error) {
			call.Isolate().Close()
			return Value{}, nil
		}))
		if text := eval(t, js, "try { closer() } catch (e) { e.message }").String(); !strings.Contains(text, "Close called from inside") {
			t.Fatalf("Close inside a host function gave %q", text)
		}
		wantNumber(t, eval(t, js, "add(20, 1)"), 21)
	})
}

type token struct{ label string }

//go:noinline
func temporaries(js *Isolate, count int) []weak.Pointer[token] {
	held := make([]weak.Pointer[token], count)
	for index := range held {
		captured := &token{label: fmt.Sprint(index)}
		held[index] = weak.Make(captured)
		js.Function("temporary", 0, func(call *Call) (Value, error) {
			return call.Isolate().String(captured.label), nil
		}).Release()
	}
	return held
}

//go:noinline
func keep(t *testing.T, js *Isolate) weak.Pointer[token] {
	captured := &token{label: "kept"}
	check(t, js.Global().Set("kept", js.Function("kept", 0, func(call *Call) (Value, error) {
		return call.Isolate().String(captured.label), nil
	})))
	return weak.Make(captured)
}

func released(held []weak.Pointer[token]) int {
	count := 0
	for _, pointer := range held {
		if pointer.Value() == nil {
			count++
		}
	}
	return count
}

func TestClosuresAreReleasedWithTheirFunction(t *testing.T) {
	var temporary []weak.Pointer[token]
	var kept weak.Pointer[token]

	run(t, func(js *Isolate) {
		temporary = temporaries(js, 8)
		if js.bindings != 8 {
			t.Fatalf("%d live bindings, want 8", js.bindings)
		}

		churn(t, js)
		afterCollection := js.bindings
		if afterCollection >= 8 {
			t.Fatalf("collected functions must release their closures, %d still bound", afterCollection)
		}
		if !settle(func() bool { return released(temporary) == 8-afterCollection }) {
			t.Fatalf("%d closures freed by Go, want %d", released(temporary), 8-afterCollection)
		}

		kept = keep(t, js)
		churn(t, js)
		runtime.GC()
		if js.bindings != afterCollection+1 || kept.Value() == nil {
			t.Fatalf("a reachable function lost its closure (%d bound)", js.bindings)
		}
		wantString(t, eval(t, js, "kept()"), "kept")
	})

	if !settle(func() bool { return released(temporary) == 8 && kept.Value() == nil }) {
		t.Fatalf("closing the isolate must release every closure, %d of 8 freed", released(temporary))
	}
}

//go:noinline
func buildGraph(t *testing.T, js *Isolate, count int) []Value {
	kept := make([]Value, count)
	for index := range kept {
		kept[index] = eval(t, js, fmt.Sprintf("({ index: %d, label: 'item-' + %d, items: [%d] })", index, index, index))
	}
	return kept
}

func TestHeapStoredValuesSurviveCollection(t *testing.T) {
	run(t, func(js *Isolate) {
		kept := buildGraph(t, js, 256)
		text := js.String("a string held only by Go")

		for range 100000 {
			js.Object()
		}
		churn(t, js)

		for index, value := range kept {
			wantString(t, must(value.Get("label"))(t), fmt.Sprintf("item-%d", index))
			wantNumber(t, must(must(value.Get("items"))(t).Index(0))(t), float64(index))
		}
		wantString(t, text, "a string held only by Go")

		copies := append([]Value(nil), kept...)
		kept = nil
		runtime.GC()
		churn(t, js)
		wantNumber(t, must(copies[255].Get("index"))(t), 255)
	})
}

func TestValuesHeldByClosures(t *testing.T) {
	run(t, func(js *Isolate) {
		for round := range 16 {
			held := eval(t, js, fmt.Sprintf("({ round: %d })", round))
			reader := js.Function("reader", 0, func(call *Call) (Value, error) { return held.Get("round") })
			wantNumber(t, must(reader.Call(Value{}))(t), float64(round))
			if round == 15 {
				check(t, js.Global().Set("lastReader", reader))
			}
		}

		runtime.GC()
		churn(t, js)
		wantNumber(t, eval(t, js, "lastReader()"), 15)
	})
}

//go:noinline
func dropExternals(js *Isolate, count int) {
	for index := range count {
		js.External(index)
	}
}

func TestQueuedReleasesAreDrained(t *testing.T) {
	run(t, func(js *Isolate) {
		held := make([]Value, 64)
		for index := range held {
			held[index] = js.External(index)
		}
		churn(t, js)
		if js.bindings != 64 {
			t.Fatalf("rooted externals were collected, %d of 64 left", js.bindings)
		}

		clear(held)
		if !settle(func() bool { return js.queue.pending.Load() >= 64 }) {
			t.Fatalf("%d releases queued by Go finalizers, want at least 64", js.queue.pending.Load())
		}
		if js.bindings != 64 {
			t.Fatal("a finalizer touched the isolate from another thread")
		}

		churn(t, js)
		if pending := js.queue.pending.Load(); pending != 0 {
			t.Fatalf("%d releases still queued after a call on the isolate", pending)
		}
		if js.bindings >= 64 {
			t.Fatalf("drained roots must let the collector free externals, %d of 64 left", js.bindings)
		}

		before := js.bindings
		dropExternals(js, 32)
		if !settle(func() bool { return js.queue.pending.Load() >= 32 }) {
			t.Fatalf("%d releases queued, want 32", js.queue.pending.Load())
		}
		churn(t, js)
		if js.bindings >= before+32 {
			t.Fatalf("no dropped external was collected (%d bound, %d before)", js.bindings, before)
		}
	})
}

func TestExplicitRelease(t *testing.T) {
	run(t, func(js *Isolate) {
		value := eval(t, js, "({ temporary: true })")
		alias := value
		value.Release()
		value.Release()

		if message := panicMessage(func() { alias.Get("temporary") }); !strings.Contains(message, "released Value") {
			t.Fatalf("use after Release: %q", message)
		}
		if message := panicMessage(func() { js.Global().Set("gone", alias) }); !strings.Contains(message, "released Value") {
			t.Fatalf("passing a released Value: %q", message)
		}
		if message := panicMessage(func() { Value{}.Get("x") }); !strings.Contains(message, "zero Value") {
			t.Fatalf("use of the zero Value: %q", message)
		}

		number := js.Number(4)
		number.Release()
		wantNumber(t, number, 4)
		Value{}.Release()

		if pending := js.queue.pending.Load(); pending != 0 {
			runtime.GC()
			t.Fatalf("an explicit release must not queue a second one (%d pending)", pending)
		}
	})
}

func TestPromisesAndEventLoop(t *testing.T) {
	run(t, func(js *Isolate) {
		promise := js.Promise()
		if state, _ := promise.PromiseState(); state != Pending {
			t.Fatalf("new promise is %v", state)
		}
		if state, _ := js.Number(1).PromiseState(); state != NotPromise {
			t.Fatalf("a number is %v", state)
		}

		check(t, js.Global().Set("hostPromise", promise))
		eval(t, js, "globalThis.seen = []; hostPromise.then(v => seen.push(v))")
		promise.Resolve("resolved")
		js.RunMicrotasks()
		wantString(t, eval(t, js, "seen.join()"), "resolved")

		state, settled := promise.PromiseState()
		if state != Fulfilled {
			t.Fatalf("resolved promise is %v", state)
		}
		wantString(t, settled, "resolved")

		rejected := js.Promise()
		rejected.Reject(7)
		if state, reason := rejected.PromiseState(); state != Rejected {
			t.Fatalf("rejected promise is %v", state)
		} else {
			wantNumber(t, reason, 7)
		}
		_, err := js.Wait(rejected)
		wantNumber(t, wantError(t, err, "7").Value, 7)

		wantNumber(t, must(js.Wait(js.Number(5)))(t), 5)

		delayed := eval(t, js, "new Promise(resolve => setTimeout(() => resolve('later'), 10))")
		wantString(t, must(js.Wait(delayed))(t), "later")

		_, err = js.Wait(eval(t, js, "(async () => { await null; throw new Error('async failure') })()"))
		wantError(t, err, "Error: async failure")

		check(t, js.Global().Set("hostAsync", func(call *Call) (Value, error) {
			pending := call.Isolate().Promise()
			pending.Resolve(call.Arg(0))
			return pending, nil
		}))
		wantString(t, must(js.Wait(eval(t, js, "(async () => 'got ' + await hostAsync('it'))()")))(t), "got it")

		eval(t, js, `
			globalThis.order = [];
			setTimeout(() => order.push('b'), 20);
			setTimeout(() => order.push('a'), 5);
			queueMicrotask(() => order.push('micro'));
			order.push('sync')`)
		js.RunLoop()
		wantString(t, eval(t, js, "order.join()"), "sync,micro,a,b")

		eval(t, js, "globalThis.polled = false; setTimeout(() => { polled = true }, 5)")
		for js.Poll() {
		}
		if !eval(t, js, "polled").Truthy() {
			t.Fatal("Poll did not run the timer")
		}
	})
}

func TestModules(t *testing.T) {
	run(t, func(js *Isolate) {
		counter := must(js.EvalModule(
			"embed/counter.mjs",
			"let count = 0; export function increment() { return ++count } export const label = 'module';",
		))(t)
		wantString(t, must(counter.Get("label"))(t), "module")
		for range 3 {
			must(counter.CallMethod("increment"))(t)
		}
		wantNumber(t, must(counter.CallMethod("increment"))(t), 4)

		traced := must(js.EvalModule("embed/traced.mjs", "export function trace() {\n  return new Error('here').stack\n}"))(t)
		stack := must(traced.CallMethod("trace"))(t).String()
		if !strings.Contains(stack, "at trace (embed/traced.mjs:2:") {
			t.Fatalf("stack does not name the module:\n%s", stack)
		}

		if _, err := js.EvalModule("embed/broken.mjs", "export const = 1"); err == nil {
			t.Fatal("a syntax error in a module must fail")
		}
		if _, err := js.EvalModule("bad\x00name.mjs", "export {}"); err == nil {
			t.Fatal("a module name with a NUL byte must fail")
		}

		check(t, js.RegisterModule("host:library", "export const answer = 42; export default 'host library';"))
		if js.RegisterModule("host:library", "export {}") == nil {
			t.Fatal("registering a specifier twice must fail")
		}

		consumer := must(js.EvalModule(
			"embed/consumer.mjs",
			"import text, { answer } from 'host:library'; export const seen = text + ':' + answer;",
		))(t)
		wantString(t, must(consumer.Get("seen"))(t), "host library:42")

		wantNumber(t, must(must(js.Import("host:library"))(t).Get("answer"))(t), 42)
		if !must(must(js.Import("node:path"))(t).Get("join"))(t).IsFunction() {
			t.Fatal("node:path.join is not a function")
		}
		if _, err := js.Import("host:missing"); err == nil {
			t.Fatal("importing an unknown module must fail")
		}
	})
}

type sandboxLoader struct {
	t        *testing.T
	resolved int
	loaded   int
}

func (s *sandboxLoader) Resolve(js *Isolate, specifier, referrer string) (Value, error) {
	s.resolved++
	if !strings.HasPrefix(referrer, "sandbox/") {
		s.t.Errorf("unexpected referrer %q for %q", referrer, specifier)
	}
	switch specifier {
	case "./math":
		return js.String("app:math"), nil
	case "host:config":
		return js.String("app:config"), nil
	case "host:direct":
		return js.ValueOf(map[string]any{"direct": true}), nil
	case "host:denied":
		return Value{}, errors.New("denied by host")
	case "host:panic":
		panic("loader exploded")
	}
	return Value{}, nil
}

func (s *sandboxLoader) Load(js *Isolate, key string) (Value, error) {
	s.loaded++
	switch key {
	case "app:math":
		return js.String("export const square = x => x * x;"), nil
	case "app:config":
		return js.ValueOf(map[string]any{"limit": 3}), nil
	}
	return Value{}, fmt.Errorf("unknown key %s", key)
}

func TestBareIsolateWithLoader(t *testing.T) {
	run(t, func(js *Isolate) {
		wantNumber(t, eval(t, js, "[1, 2, 3].map(x => x * 2).at(-1)"), 6)
		wantString(t, eval(t, js, "typeof process"), "undefined")

		_, err := js.EvalModule("sandbox/untrusted.mjs", "import fs from 'node:fs'; export const leaked = fs.readFileSync('/etc/passwd', 'utf8');")
		var denied *Error
		if !errors.As(err, &denied) || !denied.Value.IsError() {
			t.Fatalf("a bare isolate loaded node:fs: %v", err)
		}

		loader := &sandboxLoader{t: t}
		js.SetModuleLoader(loader)

		main := must(js.EvalModule("sandbox/main.mjs", `
			import { square } from './math';
			import config from 'host:config';
			export const area = square(config.limit);`))(t)
		wantNumber(t, must(main.Get("area"))(t), 9)
		if loader.resolved != 2 || loader.loaded != 2 {
			t.Fatalf("static imports: %d resolved, %d loaded", loader.resolved, loader.loaded)
		}

		direct := must(js.EvalModule("sandbox/direct.mjs", "import host from 'host:direct'; export const direct = host.direct;"))(t)
		if !must(direct.Get("direct"))(t).Truthy() {
			t.Fatal("an exports object returned by Resolve was not used")
		}

		_, err = js.EvalModule("sandbox/denied.mjs", "import 'host:denied';")
		wantError(t, err, "Error: denied by host")
		_, err = js.EvalModule("sandbox/panic.mjs", "import 'host:panic';")
		wantError(t, err, "Error: host function panicked: loader exploded")

		*loader = sandboxLoader{t: t}
		dynamic := must(js.EvalModule("sandbox/dynamic.mjs", `
			export let seen = [];
			import('./math').then(m => seen.push(m.square(4)));
			import('host:unknown').catch(e => seen.push(e.constructor.name));`))(t)
		for range 8 {
			js.RunMicrotasks()
		}
		if seen := must(dynamic.Get("seen"))(t); seen.Len() != 2 {
			t.Fatalf("dynamic imports settled %d of 2: %v", seen.Len(), seen)
		}
		if loader.resolved != 2 || loader.loaded != 0 {
			t.Fatalf("dynamic imports: %d resolved (want one each), %d loaded", loader.resolved, loader.loaded)
		}

		if _, err := js.EvalModule("sandbox/missing.mjs", "import 'node:fs';"); err == nil {
			t.Fatal("an unresolved import must fail")
		}

		js.SetModuleLoader(nil)
		if _, err := js.EvalModule("sandbox/sealed.mjs", "import 'host:config2';"); err == nil {
			t.Fatal("imports must fail once the loader is removed")
		}
	}, Bare())
}

func TestUncaughtHandler(t *testing.T) {
	run(t, func(js *Isolate) {
		var calls, promises int
		var messages []string
		js.SetUncaughtHandler(func(js *Isolate, promise, reason Value) {
			calls++
			if !promise.IsZero() && promise.IsPromise() {
				promises++
			}
			message, err := reason.Get("message")
			if err != nil {
				t.Errorf("reason has no message: %v", err)
			}
			messages = append(messages, message.String())
			if sum, err := js.Eval("20 + 1"); err != nil || sum.String() != "21" {
				t.Errorf("eval inside the handler: %v, %v", sum, err)
			}
		})

		eval(t, js, "Promise.reject(new Error('oopsie')); 0")
		js.RunLoop()
		if calls != 1 || promises != 1 || messages[0] != "oopsie" {
			t.Fatalf("unhandled rejection: %d calls, %d promises, %q", calls, promises, messages)
		}

		eval(t, js, "Promise.reject(new Error('caught')).catch(() => {}); 0")
		js.RunLoop()
		if calls != 1 {
			t.Fatalf("a caught rejection reached the handler: %q", messages)
		}

		eval(t, js, "setTimeout(() => { throw new Error('later') }, 0); 0")
		js.RunLoop()
		if calls != 2 || promises != 1 || messages[1] != "later" {
			t.Fatalf("uncaught exception: %d calls, %d promises, %q", calls, promises, messages)
		}

		js.SetUncaughtHandler(func(*Isolate, Value, Value) { panic("handler exploded") })
		eval(t, js, "Promise.reject(new Error('panics')); 0")
		js.RunLoop()

		js.SetUncaughtHandler(nil)
		eval(t, js, "Promise.reject(new Error('expected on stderr')); 0")
		js.RunLoop()
		if calls != 2 {
			t.Fatalf("a cleared handler was called: %q", messages)
		}
		wantNumber(t, eval(t, js, "4 + 4"), 8)
	})
}

type tracked struct{ label string }

func TestExternals(t *testing.T) {
	var held weak.Pointer[tracked]

	run(t, func(js *Isolate) {
		data := &tracked{label: "wrapped"}
		held = weak.Make(data)
		external := js.External(data)

		if got, ok := ExternalOf[*tracked](external); !ok || got != data {
			t.Fatal("external did not return its Go value")
		}
		if _, ok := ExternalOf[string](external); ok {
			t.Fatal("external returned the wrong type")
		}
		if _, ok := js.Object().External(); ok {
			t.Fatal("a plain object is not an external")
		}
		if _, ok := js.Number(1).External(); ok {
			t.Fatal("a number is not an external")
		}
		if text, ok := ExternalOf[string](js.External("plain string")); !ok || text != "plain string" {
			t.Fatal("externals carry any Go value")
		}

		check(t, js.Global().Set("wrapped", external))
		check(t, js.Global().Set("labelOf", js.Function("labelOf", 1, func(call *Call) (Value, error) {
			if found, ok := ExternalOf[*tracked](call.Arg(0)); ok {
				return call.Isolate().String(found.label), nil
			}
			return Value{}, Errorf(TypeError, "not a tracked value")
		})))

		wantString(t, eval(t, js, "labelOf(wrapped)"), "wrapped")
		if _, err := js.Eval("labelOf({})"); err == nil {
			t.Fatal("labelOf({}) must throw")
		}

		external.Release()
		churn(t, js)
		runtime.GC()
		if held.Value() == nil {
			t.Fatal("an external reachable from JavaScript lost its Go value")
		}
		wantString(t, eval(t, js, "labelOf(wrapped)"), "wrapped")
	})

	if !settle(func() bool { return held.Value() == nil }) {
		t.Fatal("closing the isolate must release external data")
	}
}

func TestValuesDoNotCrossIsolates(t *testing.T) {
	run(t, func(first *Isolate) {
		run(t, func(second *Isolate) {
			foreign := second.Object()
			if message := panicMessage(func() { first.Object().Set("foreign", foreign) }); !strings.Contains(message, "another isolate") {
				t.Fatalf("mixing isolates: %q", message)
			}

			_, thrown := second.Eval("throw new Error('from the second isolate')")
			check(t, first.Global().Set("foreignError", func(call *Call) (Value, error) { return Value{}, thrown }))
			wantString(t, eval(t, first, "try { foreignError() } catch (e) { e.message }"), "Error: from the second isolate")

			check(t, first.Global().Set("foreignValue", func(call *Call) (Value, error) { return foreign, nil }))
			if text := eval(t, first, "try { foreignValue() } catch (e) { e.message }").String(); !strings.Contains(text, "another isolate") {
				t.Fatalf("returning a foreign value gave %q", text)
			}
		})
		wantNumber(t, eval(t, first, "1 + 1"), 2)
	})
}

func TestWrongThreadUsePanics(t *testing.T) {
	run(t, func(js *Isolate) {
		value := js.Object()
		attempts := map[string]func(){
			"Eval":           func() { js.Eval("1") },
			"Global":         func() { js.Global() },
			"Number":         func() { js.Number(1) },
			"CollectGarbage": func() { js.CollectGarbage() },
			"Value.Get":      func() { value.Get("x") },
			"Value.Type":     func() { value.Type() },
			"Value.Release":  func() { value.Release() },
			"Close":          func() { js.Close() },
		}

		for name, attempt := range attempts {
			result := make(chan string)
			go func() { result <- panicMessage(attempt) }()
			if message := <-result; !strings.Contains(message, "thread other than the one that created") {
				t.Fatalf("%s from another goroutine: %q", name, message)
			}
		}

		check(t, value.Set("x", 1))
		wantNumber(t, must(value.Get("x"))(t), 1)
	})
}

func TestClosedIsolate(t *testing.T) {
	js, err := NewIsolate(Args("ant", "--flag"))
	check(t, err)
	value := js.Object()
	wantString(t, eval(t, js, "process.argv.at(-1)"), "--flag")

	js.Close()
	js.Close()
	if !js.Closed() {
		t.Fatal("Closed must report true")
	}

	if message := panicMessage(func() { js.Eval("1") }); !strings.Contains(message, "isolate is closed") {
		t.Fatalf("Eval after Close: %q", message)
	}
	if message := panicMessage(func() { value.Get("x") }); !strings.Contains(message, "isolate is closed") {
		t.Fatalf("Value use after Close: %q", message)
	}
	value.Release()

	if _, err := NewIsolate(Args("bad\x00arg")); err == nil {
		t.Fatal("an argument with a NUL byte must be refused")
	}
	if err := Run(func(*Isolate) error { return errors.New("from the body") }); err == nil || err.Error() != "from the body" {
		t.Fatalf("Run returned %v", err)
	}
}

func TestIsolatesRunOnTheirOwnThreads(t *testing.T) {
	const workers = 6
	var group sync.WaitGroup
	failures := make(chan error, workers)

	for worker := range workers {
		group.Add(1)
		go func() {
			defer group.Done()
			failures <- Run(func(js *Isolate) error {
				if err := js.Global().Set("worker", worker); err != nil {
					return err
				}
				if err := js.Global().Set("scale", func(call *Call) (Value, error) {
					n, _ := call.Arg(0).AsNumber()
					return call.Isolate().Number(n * float64(worker+1)), nil
				}); err != nil {
					return err
				}

				kept := make([]Value, 0, 64)
				for round := range 64 {
					value, err := js.Eval(fmt.Sprintf("({ worker, round: %d })", round))
					if err != nil {
						return err
					}
					kept = append(kept, value)
				}

				total, err := js.Eval("let t = 0; for (let i = 0; i < 100000; i++) t += scale(i % (worker + 2)); t")
				if err != nil {
					return err
				}
				expected := 0.0
				for i := range 100000 {
					expected += float64(i%(worker+2)) * float64(worker+1)
				}
				if got, _ := total.AsNumber(); got != expected {
					return fmt.Errorf("worker %d computed %v, want %v", worker, got, expected)
				}

				runtime.GC()
				js.CollectGarbage()
				owner, err := kept[63].Get("worker")
				if err != nil {
					return err
				}
				if got, _ := owner.AsNumber(); got != float64(worker) {
					return fmt.Errorf("worker %d read a value of worker %v", worker, got)
				}

				depth, err := js.Eval("(function dive(n) { try { return dive(n + 1) } catch { return n } })(0)")
				if err != nil {
					return err
				}
				if reached, _ := depth.AsNumber(); reached < 100 {
					return fmt.Errorf("worker %d overflowed its stack after %v frames", worker, reached)
				}
				return nil
			})
		}()
	}

	group.Wait()
	close(failures)
	for err := range failures {
		if err != nil {
			t.Error(err)
		}
	}
}

func interruptAfter(js *Isolate, delay time.Duration) func() {
	done := make(chan struct{})
	go func() {
		defer close(done)
		time.Sleep(delay)
		js.Interrupt()
	}()
	return func() { <-done }
}

func wantInterrupted(t *testing.T, err error) *Error {
	t.Helper()
	var failure *Error
	if !errors.As(err, &failure) || !failure.Interrupted() {
		t.Fatalf("got %v, want an interrupt", err)
	}
	if !errors.Is(err, ErrInterrupted) {
		t.Fatalf("%v must match ErrInterrupted", err)
	}
	return failure
}

func TestInterruptStopsARunningScript(t *testing.T) {
	run(t, func(js *Isolate) {
		if !js.Interruptible() {
			t.Fatal("Interruptible must report true")
		}

		sources := []string{
			"while (true) {}",
			"for (;;) { try { for (;;) {} } catch {} finally { globalThis.ranFinally = true } }",
			"function step(i) { return i + 1 } let total = 0; for (;;) total = step(total);",
		}
		for _, source := range sources {
			wait := interruptAfter(js, 30*time.Millisecond)
			_, err := js.Eval(source)
			wait()
			failure := wantInterrupted(t, err)
			if !strings.Contains(failure.Message, "Script execution interrupted") {
				t.Fatalf("%q: interrupt message %q", source, failure.Message)
			}
			wantNumber(t, eval(t, js, "1 + 1"), 2)
		}

		_, err := js.Eval("throw new Error('plain')")
		if failure := wantError(t, err, "Error: plain"); failure.Interrupted() || errors.Is(err, ErrInterrupted) {
			t.Fatal("an ordinary exception must not read as an interrupt")
		}
		if Errorf(TypeError, "host").Interrupted() {
			t.Fatal("a host error must not read as an interrupt")
		}
	}, Interruptible())
}

func TestInterruptPassesThroughHostFunctions(t *testing.T) {
	run(t, func(js *Isolate) {
		var inner error
		check(t, js.Global().Set("spin", func(call *Call) (Value, error) {
			_, inner = call.Isolate().Eval("for (;;) {}")
			return call.Isolate().Number(1), nil
		}))

		wait := interruptAfter(js, 30*time.Millisecond)
		_, err := js.Eval("try { spin() } catch {} globalThis.afterSpin = true")
		wait()
		wantInterrupted(t, err)
		wantInterrupted(t, inner)
		if got := eval(t, js, "globalThis.afterSpin"); !got.IsUndefined() {
			t.Fatalf("the script kept running after a swallowed interrupt: %v", got)
		}

		eval(t, js, "Promise.resolve().then(() => { for (;;) {} }); 0")
		wait = interruptAfter(js, 30*time.Millisecond)
		js.RunMicrotasks()
		wait()
		wantNumber(t, eval(t, js, "2 + 2"), 4)
	}, Interruptible(), Bare())
}

func TestPendingInterrupt(t *testing.T) {
	run(t, func(js *Isolate) {
		js.Interrupt()
		_, err := js.Eval("for (;;) {}")
		wantInterrupted(t, err)
		wantNumber(t, eval(t, js, "3 + 3"), 6)

		js.Interrupt()
		js.ClearInterrupt()
		wantNumber(t, eval(t, js, "let n = 0; for (let i = 0; i < 1000; i++) n += i; n"), 499500)

		result := make(chan string)
		go func() { result <- panicMessage(js.ClearInterrupt) }()
		if message := <-result; !strings.Contains(message, "thread other than the one that created") {
			t.Fatalf("ClearInterrupt from another goroutine: %q", message)
		}
	}, Interruptible())
}

func TestInterruptNeedsAnInterruptibleIsolate(t *testing.T) {
	run(t, func(js *Isolate) {
		if js.Interruptible() {
			t.Fatal("Interruptible must report false")
		}
		js.Interrupt()
		wantNumber(t, eval(t, js, "let n = 0; for (let i = 0; i < 10; i++) n += i; n"), 45)
		js.ClearInterrupt()

		if _, err := js.EvalContext(context.Background(), "1"); err == nil || !strings.Contains(err.Error(), "Interruptible()") {
			t.Fatalf("EvalContext on a plain isolate returned %v", err)
		}
	})
}

func TestInterruptAfterClose(t *testing.T) {
	js, err := NewIsolate(Interruptible())
	check(t, err)

	var group sync.WaitGroup
	for range 4 {
		group.Add(1)
		go func() {
			defer group.Done()
			for range 2000 {
				js.Interrupt()
			}
		}()
	}

	for range 50 {
		if _, err := js.Eval("let n = 0; for (let i = 0; i < 1000; i++) n += i; n"); err != nil {
			wantInterrupted(t, err)
		}
	}
	js.Close()
	group.Wait()
	js.Interrupt()

	if message := panicMessage(js.ClearInterrupt); !strings.Contains(message, "isolate is closed") {
		t.Fatalf("ClearInterrupt after Close: %q", message)
	}
}

func TestHeapLimit(t *testing.T) {
	run(t, func(js *Isolate) {
		_, err := js.Eval("(() => { const keep = []; for (;;) keep.push(new Array(1024).fill(0)) })()")
		failure := wantInterrupted(t, err)
		if !failure.HeapLimitExceeded() || !errors.Is(err, ErrHeapLimitExceeded) {
			t.Fatalf("%v must read as a heap limit stop", err)
		}
		wantString(t, must(failure.Value.Get("code"))(t), "ERR_HEAP_LIMIT_EXCEEDED")
		wantNumber(t, eval(t, js, "1 + 1"), 2)

		_, err = js.Eval("(() => { const keep = []; try { for (;;) keep.push([keep.length]) } catch { globalThis.caught = true } })()")
		if failure := wantInterrupted(t, err); !failure.HeapLimitExceeded() {
			t.Fatalf("%v must read as a heap limit stop", err)
		}
		if got := eval(t, js, "globalThis.caught"); !got.IsUndefined() {
			t.Fatalf("the script caught the heap limit stop: %v", got)
		}
		wantNumber(t, eval(t, js, "1 + 1"), 2)
	}, HeapLimit(64<<20))
}

func TestInterruptIsNotAHeapLimitStop(t *testing.T) {
	run(t, func(js *Isolate) {
		js.Interrupt()
		_, err := js.Eval("for (;;) {}")
		if failure := wantInterrupted(t, err); failure.HeapLimitExceeded() || errors.Is(err, ErrHeapLimitExceeded) {
			t.Fatal("a plain interrupt must not read as a heap limit stop")
		}
	}, Interruptible())
}

func TestEvalContext(t *testing.T) {
	run(t, func(js *Isolate) {
		wantNumber(t, must(js.EvalContext(context.Background(), "20 + 22"))(t), 42)

		timeout, cancelTimeout := context.WithTimeout(context.Background(), 30*time.Millisecond)
		defer cancelTimeout()
		_, err := js.EvalContext(timeout, "for (;;) {}")
		if !errors.Is(err, context.DeadlineExceeded) {
			t.Fatalf("got %v, want a deadline error", err)
		}
		wantInterrupted(t, err)
		wantNumber(t, eval(t, js, "1 + 1"), 2)

		cancelled, cancel := context.WithCancel(context.Background())
		go func() {
			time.Sleep(30 * time.Millisecond)
			cancel()
		}()
		_, err = js.EvalContext(cancelled, "for (;;) { try { for (;;) {} } catch {} }")
		if !errors.Is(err, context.Canceled) {
			t.Fatalf("got %v, want a cancellation error", err)
		}
		wantInterrupted(t, err)

		_, err = js.EvalContext(cancelled, "globalThis.ranAfterCancel = true")
		if !errors.Is(err, context.Canceled) || errors.Is(err, ErrInterrupted) {
			t.Fatalf("a finished context returned %v", err)
		}
		if got := eval(t, js, "globalThis.ranAfterCancel"); !got.IsUndefined() {
			t.Fatal("a finished context must not run the script")
		}

		_, err = js.EvalContext(context.Background(), "throw new TypeError('plain')")
		wantError(t, err, "TypeError: plain")

		late, cancelLate := context.WithCancel(context.Background())
		check(t, js.Global().Set("cancelLate", func(call *Call) (Value, error) {
			cancelLate()
			time.Sleep(20 * time.Millisecond)
			return Value{}, nil
		}))
		_, err = js.EvalContext(late, "cancelLate(); globalThis.afterCancel = true")
		wantInterrupted(t, err)
		if got := eval(t, js, "globalThis.afterCancel"); !got.IsUndefined() {
			t.Fatal("a cancel during a host call must stop the script when the call returns")
		}
		wantNumber(t, eval(t, js, "let k = 0; for (let i = 0; i < 100; i++) k += i; k"), 4950)

		for round := range 200 {
			racing, stop := context.WithCancel(context.Background())
			go stop()
			value, err := js.EvalContext(racing, "let n = 0; for (let i = 0; i < 2000; i++) n += i; n")
			if err != nil {
				if !errors.Is(err, context.Canceled) {
					t.Fatalf("round %d: %v", round, err)
				}
			} else {
				wantNumber(t, value, 1999000)
			}
			wantNumber(t, eval(t, js, "let m = 0; for (let i = 0; i < 100; i++) m += i; m"), 4950)
		}
	}, Interruptible())
}
