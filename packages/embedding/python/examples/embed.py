from __future__ import annotations

import sys
from typing import Any, List, Optional

import ant


def header(number: int, title: str) -> None:
    print("\n" + "═" * 60)
    print(f"  Example {number}: {title}")
    print("─" * 60 + "\n")


def expect(actual: Any, expected: Any, what: str) -> None:
    if actual != expected:
        raise AssertionError(f"{what}: expected {expected!r}, got {actual!r}")


def basic_eval() -> None:
    header(1, "Basic Evaluation")
    with ant.Isolate() as js:
        result = js.eval("1 + 2 * 3")
        print(f"  Result: {result}")
        print(f"  Engine: {ant.version()}")
        expect(result.to_python(), 7, "1 + 2 * 3")


def host_functions() -> None:
    header(2, "Python Functions")
    with ant.Isolate() as js:
        calls = 0

        def add(a: ant.Value, b: ant.Value) -> float:
            left, right = a.as_number(), b.as_number()
            if left is None or right is None:
                raise ant.JSError("add() expects two numbers", ant.ErrorKind.TYPE)
            return left + right

        def greet(name: ant.Value) -> str:
            text = name.as_string()
            if text is None:
                raise ant.JSError("greet() expects a string", ant.ErrorKind.TYPE)
            return f"Hello, {text}!"

        def create_point(x: ant.Value, y: ant.Value) -> dict:
            nonlocal calls
            calls += 1
            return {"x": x, "y": y}

        js.globals["add"] = add
        js.globals["greet"] = greet
        js.globals["createPoint"] = js.function(create_point, name="createPoint")

        total = js.eval("add(10, 32)")
        greeting = js.eval("greet('World')")
        distance = js.eval("let p = createPoint(3, 4); p.x * p.x + p.y * p.y")
        rejected = js.eval("try { add(1, 'two') } catch (e) { e.constructor.name + ': ' + e.message }")

        print(f"  add(10, 32) = {total}")
        print(f"  greet('World') = {greeting}")
        print(f"  distance² = {distance}")
        print(f"  add(1, 'two') -> {rejected}")
        print(f"  createPoint was called {calls} time(s)")

        expect(total.to_python(), 42, "add")
        expect(greeting.to_python(), "Hello, World!", "greet")
        expect(distance.to_python(), 25, "distance")
        expect(rejected.to_python(), "TypeError: add() expects two numbers", "add error")
        expect(calls, 1, "createPoint calls")


def objects_and_arrays() -> None:
    header(3, "Objects and Arrays")
    with ant.Isolate() as js:
        config = js.object({"debug": True, "version": 1, "name": "MyApp"})
        js.globals["config"] = config

        numbers = js.array()
        for number in (10, 20, 30):
            numbers.push(number)
        js.globals["numbers"] = numbers

        summary = js.eval("config.name + ' v' + config.version + ' - sum: ' + numbers.reduce((a, b) => a + b, 0)")
        print(f"  Result: {summary}")
        print(f"  config keys: {config.keys()}")
        print(f"  numbers[1]: {numbers[1]}")
        print(f"  as Python: {config.to_python()} {numbers.to_python()}")

        expect(str(summary), "MyApp v1 - sum: 60", "summary")
        expect(config.keys(), ["debug", "version", "name"], "config keys")
        expect(numbers.to_python(), [10, 20, 30], "numbers")
        expect(len(numbers), 3, "numbers length")


def error_handling() -> None:
    header(4, "Error Handling")
    with ant.Isolate() as js:
        for source in ("let x = {", "undefinedVariable + 1", "throw { code: 42 }", "null.property"):
            try:
                value = js.eval(source)
            except ant.JSError as error:
                print(f"  {source:<24} -> {error}")
            else:
                raise AssertionError(f"{source!r} unexpectedly produced {value!r}")

        try:
            js.eval("throw new RangeError('too far')")
        except ant.JSError as error:
            thrown = error.value
            if thrown is None:
                raise AssertionError("the error carries no thrown value")
            print(f"  thrown name: {thrown['name']}, message: {thrown['message']}")
            expect(str(thrown["name"]), "RangeError", "thrown name")
            expect(error.message, "RangeError: too far", "error message")
        else:
            raise AssertionError("throw did not raise")


def call_js_from_python() -> None:
    header(5, "Calling JS from Python")
    with ant.Isolate() as js:
        module = js.eval_module(
            "embed/call.mjs",
            "export function multiply(a, b) { return a * b }\n"
            "export function formatName(first, last) { return last + ', ' + first }\n"
            "export class Counter { count = 0; increment() { return ++this.count } }",
        )

        product = module["multiply"](6, 7)
        print(f"  multiply(6, 7) = {product}")

        name = module.call_method("formatName", "John", "Doe")
        print(f"  formatName('John', 'Doe') = {name}")

        counter = module["Counter"].new()
        for _ in range(3):
            counter.attrs.increment()
        print(f"  counter.count = {counter['count']}")

        expect(product.to_python(), 42, "multiply")
        expect(str(name), "Doe, John", "formatName")
        expect(counter["count"].to_python(), 3, "counter")


def rooted_values() -> None:
    header(6, "Values Survive Garbage Collection")
    with ant.Isolate() as js:
        kept = [js.eval(f"({{ index: {index}, label: 'item-' + {index} }})") for index in range(1000)]

        js.eval("for (let i = 0; i < 200000; i++) ({ junk: [i, 'x' + i] })")
        js.collect_garbage()

        print(f"  kept {len(kept)} objects, last label: {kept[999]['label']}")
        for index, value in enumerate(kept):
            expect(value.to_python(), {"index": index, "label": f"item-{index}"}, f"kept[{index}]")


def async_and_event_loop() -> None:
    header(7, "Async & Event Loop")
    with ant.Isolate() as js:
        module = js.eval_module(
            "embed/async.mjs",
            "export const results = [];\n"
            "setTimeout(() => results.push('timer 1 (50ms)'), 50);\n"
            "setTimeout(() => results.push('timer 2 (10ms)'), 10);\n"
            "Promise.resolve('promise 1').then(v => results.push(v));\n"
            "queueMicrotask(() => results.push('microtask'));\n"
            "results.push('sync');\n"
            "export const later = () => new Promise(resolve => setTimeout(() => resolve('awaited'), 5));",
        )

        awaited = js.wait(module.call_method("later"))
        print(f"  wait(): {awaited}")
        expect(str(awaited), "awaited", "wait")

        js.run_loop()
        print("  Execution order:")
        order = module["results"].to_python()
        for index, item in enumerate(order):
            print(f"    {index + 1}. {item}")
        expect(order, ["sync", "promise 1", "microtask", "timer 2 (10ms)", "timer 1 (50ms)"], "execution order")

        received: List[str] = []
        promise = js.promise()
        js.globals["hostPromise"] = promise
        js.globals["report"] = lambda value: received.append(str(value))
        js.eval("hostPromise.then(report)")
        promise.resolve("a value from Python")
        js.run_microtasks()
        print(f"  host promise resolved with {received[0] if received else None}")
        expect(received, ["a value from Python"], "host promise")
        expect(promise.promise_state(), ant.PromiseState.FULFILLED, "promise state")


class Sandbox:
    def resolve(self, specifier: str, referrer: str) -> Optional[str]:
        print(f"  resolve: '{specifier}' from {referrer}")
        return {"./math": "app:math", "node:fs": "app:fs", "host:config": "app:config"}.get(specifier)

    def load(self, key: str) -> Any:
        print(f"  load:    {key}")
        if key == "app:math":
            return "export const square = x => x * x;"
        if key == "app:fs":
            return "export function readFileSync() { throw new Error('no filesystem in the sandbox') }"
        if key == "app:config":
            return {"tenant": "acme", "limit": 3}
        raise LookupError(f"Cannot load '{key}'")


def sandboxed_modules() -> None:
    header(8, "Sandboxed Modules")
    with ant.Isolate(bare=True) as js:
        try:
            js.eval_module(
                "sandbox/untrusted.mjs",
                "import fs from 'node:fs'; export const leaked = fs.readFileSync('/etc/passwd', 'utf8');",
            )
        except ant.JSError as error:
            print(f"  No loader:   {error}\n")
        else:
            raise AssertionError("a bare isolate loaded node:fs without a loader")

        js.set_module_loader(Sandbox())

        module = js.eval_module(
            "sandbox/main.mjs",
            "import { square } from './math';\n"
            "import config from 'host:config';\n"
            "import { readFileSync } from 'node:fs';\n"
            "export const area = square(config.limit);\n"
            "export const tenant = config.tenant;\n"
            "export let fsError;\n"
            "try { readFileSync('/etc/passwd') } catch (e) { fsError = e.message }",
        )

        print(f"\n  area:        {module['area']}")
        print(f"  tenant:      {module['tenant']}")
        print(f"  node:fs:     {module['fsError']}")

        expect(module["area"].to_python(), 9, "area")
        expect(module["tenant"].to_python(), "acme", "tenant")
        expect(module["fsError"].to_python(), "no filesystem in the sandbox", "fsError")


def stopping_a_script() -> None:
    header(9, "Stopping a Script")
    with ant.Isolate(interruptible=True) as js:
        try:
            js.eval("for (;;) {}", timeout=0.05)
            stopped = "ran to completion"
        except ant.Interrupted as error:
            stopped = error.message

        after = js.eval("6 * 7")
        print(f"  for (;;) {{}}: {stopped}")
        print(f"  afterwards:  {after}")

        expect(stopped, "Error [ERR_SCRIPT_EXECUTION_INTERRUPTED]: Script execution interrupted", "interrupt message")
        expect(after.to_python(), 42, "eval after an interrupt")


def main() -> int:
    sections = (
        basic_eval,
        host_functions,
        objects_and_arrays,
        error_handling,
        call_js_from_python,
        rooted_values,
        async_and_event_loop,
        sandboxed_modules,
        stopping_a_script,
    )
    try:
        for section in sections:
            section()
    except Exception as error:
        print(f"\nembed example failed: {type(error).__name__}: {error}", file=sys.stderr)
        return 1
    print("\nembed: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
