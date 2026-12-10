package main

import (
	"context"
	"errors"
	"fmt"
	"os"
	"strings"
	"time"

	ant "github.com/theMackabu/ant/packages/embedding/go"
)

func header(number int, title string) {
	fmt.Println("\n════════════════════════════════════════════════════════════")
	fmt.Printf("  Example %d: %s\n", number, title)
	fmt.Println("────────────────────────────────────────────────────────────")
	fmt.Println()
}

func expect(condition bool, format string, args ...any) error {
	if condition {
		return nil
	}
	return fmt.Errorf("unexpected: "+format, args...)
}

func basicEval(js *ant.Isolate) error {
	header(1, "Basic Evaluation")

	result, err := js.Eval("1 + 2 * 3")
	if err != nil {
		return err
	}

	fmt.Printf("  Result: %v\n", result)
	fmt.Printf("  Engine: %s\n", ant.Version())

	number, ok := result.AsNumber()
	return expect(ok && number == 7, "1 + 2 * 3 evaluated to %v", result)
}

func hostFunctions(js *ant.Isolate) error {
	header(2, "Go Functions")
	global := js.Global()

	add := js.Function("add", 2, func(call *ant.Call) (ant.Value, error) {
		a, okA := call.Arg(0).AsNumber()
		b, okB := call.Arg(1).AsNumber()
		if !okA || !okB {
			return ant.Value{}, ant.Errorf(ant.TypeError, "add() expects two numbers")
		}
		return call.Isolate().Number(a + b), nil
	})

	greet := js.Function("greet", 1, func(call *ant.Call) (ant.Value, error) {
		name, ok := call.Arg(0).AsString()
		if !ok {
			return ant.Value{}, ant.Errorf(ant.TypeError, "greet() expects a string")
		}
		return call.Isolate().String("Hello, " + name + "!"), nil
	})

	calls := 0
	createPoint := js.Function("createPoint", 2, func(call *ant.Call) (ant.Value, error) {
		calls++
		point := call.Isolate().Object()
		if err := point.Set("x", call.Arg(0)); err != nil {
			return ant.Value{}, err
		}
		if err := point.Set("y", call.Arg(1)); err != nil {
			return ant.Value{}, err
		}
		return point, nil
	})

	for name, function := range map[string]ant.Value{"add": add, "greet": greet, "createPoint": createPoint} {
		if err := global.Set(name, function); err != nil {
			return err
		}
	}

	sum, err := js.Eval("add(10, 32)")
	if err != nil {
		return err
	}
	greeting, err := js.Eval("greet('World')")
	if err != nil {
		return err
	}
	distance, err := js.Eval("let p = createPoint(3, 4); p.x * p.x + p.y * p.y")
	if err != nil {
		return err
	}
	rejected, err := js.Eval("try { add('one') } catch (e) { e.constructor.name + ': ' + e.message }")
	if err != nil {
		return err
	}

	fmt.Printf("  add(10, 32) = %v\n", sum)
	fmt.Printf("  greet('World') = %v\n", greeting)
	fmt.Printf("  distance² = %v\n", distance)
	fmt.Printf("  add('one') threw %v\n", rejected)
	fmt.Printf("  createPoint was called %d time(s)\n", calls)

	return errors.Join(
		expect(sum.String() == "42", "add(10, 32) = %v", sum),
		expect(greeting.String() == "Hello, World!", "greet('World') = %v", greeting),
		expect(distance.String() == "25", "distance² = %v", distance),
		expect(rejected.String() == "TypeError: add() expects two numbers", "add('one') threw %v", rejected),
		expect(calls == 1, "createPoint ran %d times", calls),
	)
}

func objectsAndArrays(js *ant.Isolate) error {
	header(3, "Objects and Arrays")
	global := js.Global()

	config := js.ValueOf(map[string]any{"debug": true, "version": 1, "name": "MyApp"})
	if err := global.Set("config", config); err != nil {
		return err
	}

	numbers := js.Array()
	for _, n := range []int{10, 20, 30} {
		numbers.Push(n)
	}
	if err := global.Set("numbers", numbers); err != nil {
		return err
	}

	summary, err := js.Eval("config.name + ' v' + config.version + ' - sum: ' + numbers.reduce((a, b) => a + b, 0)")
	if err != nil {
		return err
	}
	keys, err := config.Keys()
	if err != nil {
		return err
	}
	second, err := numbers.Index(1)
	if err != nil {
		return err
	}

	fmt.Printf("  Result: %v\n", summary)
	fmt.Printf("  config has %d keys\n", len(keys))
	fmt.Printf("  numbers[1]: %v\n", second)

	return errors.Join(
		expect(summary.String() == "MyApp v1 - sum: 60", "summary %v", summary),
		expect(len(keys) == 3, "config keys %v", keys),
		expect(second.String() == "20", "numbers[1] = %v", second),
	)
}

func errorHandling(js *ant.Isolate) error {
	header(4, "Error Handling")

	for _, source := range []string{"let x = {", "undefinedVariable + 1", "throw { code: 42 }", "null.property"} {
		value, err := js.Eval(source)
		if err == nil {
			return fmt.Errorf("unexpected success of %q: %v", source, value)
		}
		fmt.Printf("  %-24s -> %v\n", source, err)
	}

	_, err := js.Eval("throw new RangeError('too far')")
	var thrown *ant.Error
	if !errors.As(err, &thrown) || !thrown.Thrown() {
		return fmt.Errorf("unexpected: no thrown value in %v", err)
	}

	name, err := thrown.Value.Get("name")
	if err != nil {
		return err
	}
	message, err := thrown.Value.Get("message")
	if err != nil {
		return err
	}

	fmt.Printf("  thrown name: %v, message: %v\n", name, message)
	return expect(name.String() == "RangeError" && message.String() == "too far", "thrown %v: %v", name, message)
}

func callJSFromGo(js *ant.Isolate) error {
	header(5, "Calling JS from Go")

	module, err := js.EvalModule("embed/call.mjs", `
		export function multiply(a, b) { return a * b }
		export function formatName(first, last) { return last + ', ' + first }
		export class Counter { count = 0; increment() { return ++this.count } }`)
	if err != nil {
		return err
	}

	multiply, err := module.Get("multiply")
	if err != nil {
		return err
	}
	product, err := multiply.Call(ant.Value{}, 6, 7)
	if err != nil {
		return err
	}
	fmt.Printf("  multiply(6, 7) = %v\n", product)

	name, err := module.CallMethod("formatName", "John", "Doe")
	if err != nil {
		return err
	}
	fmt.Printf("  formatName('John', 'Doe') = %v\n", name)

	class, err := module.Get("Counter")
	if err != nil {
		return err
	}
	counter, err := class.Construct()
	if err != nil {
		return err
	}
	for range 3 {
		if _, err := counter.CallMethod("increment"); err != nil {
			return err
		}
	}
	count, err := counter.Get("count")
	if err != nil {
		return err
	}
	fmt.Printf("  counter.count = %v\n", count)

	return errors.Join(
		expect(product.String() == "42", "multiply(6, 7) = %v", product),
		expect(name.String() == "Doe, John", "formatName = %v", name),
		expect(count.String() == "3", "counter.count = %v", count),
	)
}

func rootedValues(js *ant.Isolate) error {
	header(6, "Values Survive Garbage Collection")

	kept := make([]ant.Value, 0, 1000)
	for index := range 1000 {
		value, err := js.Eval(fmt.Sprintf("({ index: %d, label: 'item-' + %d })", index, index))
		if err != nil {
			return err
		}
		kept = append(kept, value)
	}

	if _, err := js.Eval("for (let i = 0; i < 200000; i++) ({ junk: [i, 'x' + i] })"); err != nil {
		return err
	}
	js.CollectGarbage()

	label, err := kept[999].Get("label")
	if err != nil {
		return err
	}
	fmt.Printf("  kept %d objects, last label: %v\n", len(kept), label)
	return expect(label.String() == "item-999", "last label %v", label)
}

func asyncAndEventLoop(js *ant.Isolate) error {
	header(7, "Async & Event Loop")

	module, err := js.EvalModule("embed/async.mjs", `
		export const results = [];
		setTimeout(() => results.push('timer 1 (50ms)'), 50);
		setTimeout(() => results.push('timer 2 (10ms)'), 10);
		Promise.resolve('promise 1').then(v => results.push(v));
		queueMicrotask(() => results.push('microtask'));
		results.push('sync');
		export const later = () => new Promise(resolve => setTimeout(() => resolve('awaited'), 5));`)
	if err != nil {
		return err
	}

	pending, err := module.CallMethod("later")
	if err != nil {
		return err
	}
	awaited, err := js.Wait(pending)
	if err != nil {
		return err
	}
	fmt.Printf("  Wait(): %v\n", awaited)

	js.RunLoop()
	results, err := module.Get("results")
	if err != nil {
		return err
	}
	items, err := results.Slice()
	if err != nil {
		return err
	}

	order := make([]string, len(items))
	fmt.Println("  Execution order:")
	for index, item := range items {
		order[index] = item.String()
		fmt.Printf("    %d. %v\n", index+1, item)
	}

	promise := js.Promise()
	if err := js.Global().Set("hostPromise", promise); err != nil {
		return err
	}
	if _, err := js.Eval("globalThis.hostSeen = null; hostPromise.then(v => { hostSeen = v })"); err != nil {
		return err
	}
	promise.Resolve("a value from Go")
	js.RunMicrotasks()

	seen, err := js.Eval("hostSeen")
	if err != nil {
		return err
	}
	fmt.Printf("  host promise resolved with %v\n", seen)

	const want = "sync,promise 1,microtask,timer 2 (10ms),timer 1 (50ms)"
	return errors.Join(
		expect(awaited.String() == "awaited", "Wait() = %v", awaited),
		expect(strings.Join(order, ",") == want, "execution order %v", order),
		expect(seen.String() == "a value from Go", "host promise saw %v", seen),
	)
}

type sandbox struct{}

func (sandbox) Resolve(js *ant.Isolate, specifier, referrer string) (ant.Value, error) {
	fmt.Printf("  resolve: '%s' from %s\n", specifier, referrer)
	switch specifier {
	case "./math":
		return js.String("app:math"), nil
	case "node:fs":
		return js.String("app:fs"), nil
	case "host:config":
		return js.String("app:config"), nil
	}
	return ant.Value{}, nil
}

func (sandbox) Load(js *ant.Isolate, key string) (ant.Value, error) {
	fmt.Printf("  load:    %s\n", key)
	switch key {
	case "app:math":
		return js.String("export const square = x => x * x;"), nil
	case "app:fs":
		return js.String("export function readFileSync() { throw new Error('no filesystem in the sandbox') }"), nil
	case "app:config":
		return js.ValueOf(map[string]any{"tenant": "acme", "limit": 3}), nil
	}
	return ant.Value{}, fmt.Errorf("Cannot load '%s'", key)
}

func sandboxedModules(js *ant.Isolate) error {
	header(8, "Sandboxed Modules")

	leaked, err := js.EvalModule(
		"sandbox/untrusted.mjs",
		"import fs from 'node:fs'; export const leaked = fs.readFileSync('/etc/passwd', 'utf8');",
	)
	if err == nil {
		return fmt.Errorf("unexpected: a bare isolate loaded node:fs: %v", leaked)
	}
	fmt.Printf("  No loader:   %v\n\n", err)

	js.SetModuleLoader(sandbox{})

	module, err := js.EvalModule("sandbox/main.mjs", `
		import { square } from './math';
		import config from 'host:config';
		import { readFileSync } from 'node:fs';
		export const area = square(config.limit);
		export const tenant = config.tenant;
		export let fsError;
		try { readFileSync('/etc/passwd') } catch (e) { fsError = e.message }`)
	if err != nil {
		return err
	}

	area, err := module.Get("area")
	if err != nil {
		return err
	}
	tenant, err := module.Get("tenant")
	if err != nil {
		return err
	}
	fsError, err := module.Get("fsError")
	if err != nil {
		return err
	}

	fmt.Printf("\n  area:        %v\n", area)
	fmt.Printf("  tenant:      %v\n", tenant)
	fmt.Printf("  node:fs:     %v\n", fsError)

	return errors.Join(
		expect(area.String() == "9", "area = %v", area),
		expect(tenant.String() == "acme", "tenant = %v", tenant),
		expect(fsError.String() == "no filesystem in the sandbox", "node:fs gave %v", fsError),
	)
}

func stoppingAScript(js *ant.Isolate) error {
	header(9, "Stopping a Script")

	ctx, cancel := context.WithTimeout(context.Background(), 50*time.Millisecond)
	defer cancel()

	started := time.Now()
	_, err := js.EvalContext(ctx, "for (;;) { try { for (;;) {} } catch {} }")
	fmt.Printf("  Stopped after %v: %v\n", time.Since(started).Round(10*time.Millisecond), err)

	after, evalErr := js.Eval("6 * 7")
	if evalErr != nil {
		return evalErr
	}
	fmt.Printf("  Still usable: 6 * 7 = %v\n", after)

	return errors.Join(
		expect(errors.Is(err, context.DeadlineExceeded), "the loop ended with %v", err),
		expect(errors.Is(err, ant.ErrInterrupted), "%v is not an interrupt", err),
		expect(after.String() == "42", "6 * 7 = %v", after),
	)
}

func main() {
	sections := []struct {
		run     func(js *ant.Isolate) error
		options []ant.Option
	}{
		{run: basicEval},
		{run: hostFunctions},
		{run: objectsAndArrays},
		{run: errorHandling},
		{run: callJSFromGo},
		{run: rootedValues},
		{run: asyncAndEventLoop},
		{run: sandboxedModules, options: []ant.Option{ant.Bare()}},
		{run: stoppingAScript, options: []ant.Option{ant.Bare(), ant.Interruptible()}},
	}

	for _, section := range sections {
		if err := ant.Run(section.run, section.options...); err != nil {
			fmt.Fprintf(os.Stderr, "\nembed example failed: %v\n", err)
			os.Exit(1)
		}
	}
}
