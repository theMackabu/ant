from __future__ import annotations

import ctypes
import gc
import json
import math
import os
import tempfile
import threading
import time
import unittest
import weakref
from typing import Any, Callable, List, Optional

import ant
from ant import _lib


def churn(js: ant.Isolate) -> None:
    for _ in range(3):
        js.eval("for (let i = 0; i < 20000; i++) ({ junk: [i, 'x' + i] })")
        js.collect_garbage()


def run_in_thread(target: Callable[[], Any]) -> Any:
    outcome: List[Any] = []

    def body() -> None:
        try:
            outcome.append((True, target()))
        except BaseException as error:
            outcome.append((False, error))

    worker = threading.Thread(target=body)
    worker.start()
    worker.join()
    ok, payload = outcome[0]
    if not ok:
        raise payload
    return payload


class Token:
    def __init__(self, label: str = "token") -> None:
        self.label = label


class IsolateCase(unittest.TestCase):
    js: ant.Isolate

    def setUp(self) -> None:
        self.js = ant.Isolate()
        self.addCleanup(self.js.close)


class LibraryTests(unittest.TestCase):
    def test_diagnostics_abi(self) -> None:
        lib = _lib.library()
        options = _lib.Options(flags=_lib.BARE | _lib.EXCEPTION_RECORDS)
        js = lib.Ant_Embed_Create(ctypes.byref(options))
        self.assertTrue(js)
        snapshot = None
        try:
            source = b"(function saved() { throw 'first' })()"
            exception = ctypes.c_uint64()
            self.assertFalse(lib.Ant_Embed_Eval(js, source, len(source), ctypes.byref(exception)))
            value = lib.Ant_Embed_ExceptionValue(js, exception.value)
            length = ctypes.c_size_t()
            text = lib.Ant_Embed_StringData(js, value, ctypes.byref(length))
            self.assertEqual(ctypes.string_at(text, length.value), b"first")
            snapshot = lib.Ant_Embed_CaptureDiagnostics(js, exception.value)
            self.assertTrue(snapshot)
            self.assertGreater(snapshot.contents.frame_count, 0)
            self.assertFalse(snapshot.contents.truncated)
            frame = snapshot.contents.frames[0]
            self.assertEqual(ctypes.string_at(frame.function_name, frame.function_name_len), b"saved")
            promise = lib.Ant_Embed_CreatePromise(js)
            self.assertEqual(lib.Ant_Embed_PromiseException(js, promise), lib.Ant_Embed_Undefined())
            lib.Ant_Embed_Destroy(js)
            js = None
            self.assertEqual(ctypes.string_at(snapshot.contents.message, snapshot.contents.message_len), b"first")
        finally:
            if js:
                lib.Ant_Embed_Destroy(js)
            if snapshot:
                lib.Ant_Embed_FreeDiagnostics(snapshot)

    def test_version_matches_the_package_description(self) -> None:
        directory = os.environ["ANT_EMBED_DIR"]
        with open(os.path.join(directory, "lib", "libant.json"), encoding="utf-8") as handle:
            described = json.load(handle)
        self.assertEqual(ant.version(), described["version"])
        self.assertEqual(ant.load(), os.path.realpath(os.path.join(directory, described["shared"])))
        self.assertEqual(ant.load(directory), ant.load())

    def test_discovery_errors_are_explicit(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            with self.assertRaisesRegex(ant.LibraryError, "cannot read"):
                _lib._locate(directory)

            os.mkdir(os.path.join(directory, "lib"))
            with open(os.path.join(directory, "lib", "libant.json"), "w", encoding="utf-8") as handle:
                json.dump({"shared": ""}, handle)
            with self.assertRaisesRegex(ant.LibraryError, "names no shared library"):
                _lib._locate(directory)

            with self.assertRaisesRegex(ant.LibraryError, "already loaded"):
                ant.load(os.path.join(directory, "libother.dylib"))

            with self.assertRaisesRegex(ant.LibraryError, "cannot load libant"):
                _lib._open(os.path.join(directory, "libmissing.dylib"))

        saved = os.environ.pop("ANT_EMBED_DIR")
        try:
            with self.assertRaisesRegex(ant.LibraryError, "ANT_EMBED_DIR"):
                _lib._locate(None)
        finally:
            os.environ["ANT_EMBED_DIR"] = saved


class ValueTests(IsolateCase):
    def test_values_round_trip(self) -> None:
        js = self.js

        self.assertEqual(js.eval("1 + 2 * 3").as_number(), 7.0)
        self.assertEqual(js.eval("'a' + 'b'").as_string(), "ab")
        self.assertIs(js.eval("true").as_bool(), True)
        self.assertIsNone(js.eval("'x'").as_number())
        self.assertIsNone(js.eval("1").as_string())
        self.assertIsNone(js.eval("1").as_bool())

        self.assertEqual(js.undefined.type, ant.Type.UNDEFINED)
        self.assertEqual(js.null.type, ant.Type.NULL)
        self.assertEqual(js.eval("10n").type, ant.Type.BIGINT)
        self.assertEqual(js.eval("Symbol()").type, ant.Type.SYMBOL)
        self.assertEqual(js.eval("new Map()").type, ant.Type.OBJECT)
        self.assertEqual(js.eval("Math.max").type, ant.Type.FUNCTION)
        self.assertTrue(js.eval("[1]").is_array())
        self.assertTrue(js.eval("Promise.resolve()").is_promise())
        self.assertTrue(js.eval("new TypeError('x')").is_error())
        self.assertTrue(js.null.is_nullish() and js.undefined.is_nullish())
        self.assertFalse(js.eval("0").is_nullish())

        text = js.value("héllo \U0001f41c")
        self.assertEqual(text.as_string(), "héllo \U0001f41c")
        self.assertEqual(text["length"].as_number(), 8.0)
        self.assertEqual(len(text), 8)
        self.assertEqual(js.value("nul\0inside").as_string(), "nul\0inside")
        self.assertEqual(js.value("🐜").as_string(), "\U0001f41c")
        self.assertEqual(js.value("a\ud800b").as_string(), "a�b")
        self.assertEqual(js.eval("'\\ud83d'").as_string(), "\ud83d")

        self.assertEqual(js.eval("'42'").to_number(), 42.0)
        self.assertEqual(float(js.eval("'1.5'")), 1.5)
        self.assertEqual(int(js.eval("'42.9'")), 42)
        with self.assertRaises(ant.JSError):
            js.eval("Symbol()").to_number()
        self.assertEqual(js.eval("[1, [2, 3]]").to_string(), "1,2,3")
        self.assertEqual(str(js.eval("({ toString() { return 'custom' } })")), "custom")
        self.assertEqual(str(js.eval("Symbol('tag')")), "Symbol(tag)")

        self.assertTrue(js.value("same").strict_equals(js.eval("'sa' + 'me'")))
        self.assertTrue(js.value("same").strict_equals("same"))
        self.assertFalse(js.value(1).strict_equals("1"))
        self.assertTrue(js.value(3).strict_equals(3.0))
        self.assertTrue(js.value(None).is_null())
        self.assertTrue(js.value(ant.UNDEFINED).is_undefined())

        first = js.eval("({})")
        self.assertFalse(first == js.eval("({})"))
        self.assertTrue(first == first)
        self.assertFalse(first.strict_equals(js.eval("({})")))
        js.globals["first"] = first
        self.assertTrue(first.strict_equals(js.eval("first")))
        self.assertFalse(first == js.eval("first"))

        self.assertTrue(bool(js.eval("[]")))
        self.assertFalse(bool(js.eval("''")))
        self.assertFalse(bool(js.eval("0")))

    def test_python_values_convert_in_and_out(self) -> None:
        js = self.js
        payload = {
            "name": "ant",
            "count": 3,
            "ratio": 0.5,
            "flags": [True, False, None],
            "nested": {"items": (1, 2, 3), "text": "hé"},
        }
        echoed = js.eval("(value => JSON.parse(JSON.stringify(value)))")(payload).to_python()
        self.assertEqual(
            echoed,
            {
                "name": "ant",
                "count": 3,
                "ratio": 0.5,
                "flags": [True, False, None],
                "nested": {"items": [1, 2, 3], "text": "hé"},
            },
        )
        self.assertIs(type(echoed["count"]), int)
        self.assertIs(type(echoed["ratio"]), float)

        self.assertIsNone(js.undefined.to_python())
        self.assertIsNone(js.null.to_python())
        self.assertEqual(js.eval("2 ** 53 + 2").to_python(), float(2**53 + 2))
        self.assertIs(type(js.eval("2 ** 60").to_python()), float)
        negative_zero = js.eval("-0").to_python()
        self.assertEqual(math.copysign(1.0, negative_zero), -1.0)
        self.assertTrue(math.isnan(js.eval("NaN").to_python()))
        self.assertEqual(js.eval("123456789012345678901234567890n").to_python(), 123456789012345678901234567890)

        mixed = js.eval("({ fn() { return 1 }, when: new Error('later'), list: [Symbol.iterator] })").to_python()
        self.assertTrue(mixed["fn"].is_function())
        self.assertTrue(mixed["when"].is_error())
        self.assertEqual(mixed["list"][0].type, ant.Type.SYMBOL)

        with self.assertRaisesRegex(ValueError, "cyclic"):
            js.eval("const loop = { list: [] }; loop.list.push(loop); loop").to_python()
        shared = js.eval("const leaf = { n: 1 }; ({ a: leaf, b: leaf })").to_python()
        self.assertEqual(shared, {"a": {"n": 1}, "b": {"n": 1}})

        cyclic: List[Any] = []
        cyclic.append(cyclic)
        with self.assertRaisesRegex(ValueError, "cyclic"):
            js.value(cyclic)
        with self.assertRaises(TypeError):
            js.value({1: "numeric key"})
        with self.assertRaises(TypeError):
            js.value(b"bytes")
        with self.assertRaises(OverflowError):
            js.value(10**400)

        self.assertEqual(js.object({"a": 1}).to_python(), {"a": 1})
        self.assertEqual(js.object().keys(), [])
        self.assertEqual(js.array(range(3)).to_python(), [0, 1, 2])
        self.assertEqual(js.eval("JSON.stringify")([1, {"k": "v"}]).as_string(), '[1,{"k":"v"}]')

    def test_objects_and_arrays(self) -> None:
        js = self.js
        target = js.object()

        target["name"] = "ant"
        target["count"] = 3
        target["nested"] = js.eval("({ deep: [1, 2, 3] })")

        self.assertEqual(target["name"].as_string(), "ant")
        self.assertTrue(target["missing"].is_undefined())
        self.assertIn("count", target)
        del target["count"]
        self.assertNotIn("count", target)
        self.assertEqual(target.keys(), ["name", "nested"])
        self.assertEqual(len(target["nested"]["deep"]), 3)
        with self.assertRaises(TypeError):
            len(target)
        with self.assertRaises(TypeError):
            iter(target)
        with self.assertRaises(TypeError):
            iter(js.value(1))

        frozen = js.eval("Object.freeze({ pinned: 1 })")
        self.assertFalse(frozen.delete("pinned"))
        with self.assertRaises(TypeError):
            del frozen["pinned"]

        symbol = js.eval("Symbol.for('key')")
        self.assertNotIn(symbol, target)
        target[symbol] = 9
        self.assertEqual(target[symbol].as_number(), 9.0)
        self.assertIn(symbol, target)
        self.assertTrue(target.delete(symbol))
        self.assertFalse(target.has(symbol))
        with self.assertRaises(ant.JSError):
            js.value(1).has(symbol)
        with self.assertRaises(ant.JSError):
            "key" in js.value(1)

        self.assertEqual(js.value("quoted").inspect(), "'quoted'")
        self.assertEqual(repr(js.eval("[1, 'two']")), "<ant.Value [ 1, 'two' ]>")
        self.assertEqual(str(js.eval("[1, 'two']")), "1,two")
        self.assertEqual(js.eval("new RangeError('bad')").inspect().splitlines()[0], "RangeError: bad")

        array = js.array()
        for number in range(4):
            array.push(number * 10)
        array[5] = "tail"
        self.assertEqual(len(array), 6)
        self.assertEqual(array[2].as_number(), 20.0)
        self.assertTrue(array[4].is_undefined())
        self.assertTrue(array[-1].is_undefined())
        self.assertIn(5, array)
        self.assertNotIn(6, array)
        with self.assertRaises(TypeError):
            target.push(1)

        items = array.to_list()
        self.assertEqual(len(items), 6)
        self.assertEqual(items[5].as_string(), "tail")
        self.assertEqual([item.to_python() for item in array], [0, 10, 20, 30, None, "tail"])

        js.globals["hostArray"] = array
        self.assertEqual(js.eval("hostArray.filter(x => typeof x === 'number').length").as_number(), 4.0)

        self.assertEqual([entry.to_python() for entry in js.eval("new Map([['a', 1], ['b', 2]])")], [["a", 1], ["b", 2]])
        self.assertEqual([str(char) for char in js.value("a\U0001f41c")], ["a", "\U0001f41c"])
        generated = js.eval("(function* () { yield 1; yield 2 })()")
        self.assertEqual([item.to_python() for item in generated], [1, 2])

    def test_attribute_access_binds_the_receiver(self) -> None:
        js = self.js
        counter = js.eval(
            "new (class { count = 0; get = 'shadowed'; increment(by = 1) { this.count += by; return this.count } })()"
        )

        self.assertEqual(counter.attrs.increment().to_python(), 1)
        self.assertEqual(counter.attrs.increment(4).to_python(), 5)
        counter.attrs.count = 10
        self.assertEqual(counter.attrs.count.to_python(), 10)
        self.assertEqual(counter.call_method("increment").to_python(), 11)
        self.assertEqual(counter.attrs.get.to_python(), "shadowed")
        self.assertEqual(counter["get"].to_python(), "shadowed")

        detached = counter["increment"]
        with self.assertRaises(ant.JSError):
            detached()
        self.assertEqual(detached(this=counter).to_python(), 12)
        self.assertEqual(counter.attrs.increment(this={"count": 100}).to_python(), 101)

        del counter.attrs.count
        self.assertNotIn("count", counter)
        self.assertEqual(sorted(dir(counter.attrs)), ["get"])
        self.assertFalse(hasattr(counter.attrs, "__deepcopy__"))
        self.assertFalse(hasattr(counter, "count"))

        js.globals.attrs.answer = 42
        self.assertEqual(js.eval("answer").to_python(), 42)

        date = js.globals["Date"].new(0)
        self.assertEqual(date.call_method("toISOString").as_string(), "1970-01-01T00:00:00.000Z")
        self.assertEqual(js.globals.attrs.Array.construct(3).attrs.length.to_python(), 3)

    def test_errors_carry_the_thrown_value(self) -> None:
        js = self.js

        with self.assertRaises(ant.JSError) as syntax:
            js.eval("let x = {")
        self.assertTrue(syntax.exception.message.startswith("SyntaxError"), syntax.exception.message)
        self.assertEqual(str(syntax.exception), syntax.exception.message)
        thrown = syntax.exception.value
        assert thrown is not None
        self.assertEqual(thrown["name"].as_string(), "SyntaxError")

        with self.assertRaises(ant.JSError) as primitive:
            js.eval("throw 42")
        self.assertEqual(primitive.exception.message, "42")
        number = primitive.exception.value
        assert number is not None
        self.assertEqual(number.as_number(), 42.0)

        marker = js.eval("globalThis.marker = { tag: 'original' }")
        with self.assertRaises(ant.JSError) as identity:
            js.eval("throw marker")
        same = identity.exception.value
        assert same is not None
        self.assertTrue(same.strict_equals(marker))

        getter = js.eval("({ get boom() { throw new RangeError('getter failed') } })")
        with self.assertRaisesRegex(ant.JSError, "^RangeError: getter failed$"):
            getter["boom"]
        setter = js.eval("({ set boom(v) { throw new Error('setter failed') } })")
        with self.assertRaisesRegex(ant.JSError, "^Error: setter failed$"):
            setter["boom"] = 1

        with self.assertRaisesRegex(ant.JSError, "^TypeError: Cannot read properties of null$"):
            js.null["x"]
        with self.assertRaises(ant.JSError):
            js.undefined["x"] = 1
        with self.assertRaises(ant.JSError):
            js.value(1)()
        with self.assertRaises(ant.JSError):
            js.eval("(() => 1)").construct()
        with self.assertRaisesRegex(ant.JSError, "^uncaught exception$"):
            js.eval("throw { toString() { throw this } }")
        self.assertEqual(js.eval("2 + 2").as_number(), 4.0)

        host = js.error("out of range", ant.ErrorKind.RANGE)
        self.assertTrue(host.is_error())
        self.assertEqual(host.to_string(), "RangeError: out of range")
        self.assertEqual(js.error("plain").to_string(), "Error: plain")


class HostFunctionTests(IsolateCase):
    def test_host_functions(self) -> None:
        js = self.js
        calls = 0

        def add(a: ant.Value, b: ant.Value) -> float:
            nonlocal calls
            calls += 1
            left, right = a.as_number(), b.as_number()
            if left is None or right is None:
                raise ant.JSError("add() expects two numbers", ant.ErrorKind.TYPE)
            return left + right

        js.globals["add"] = add
        self.assertEqual(js.eval("add(10, 32)").as_number(), 42.0)
        self.assertEqual(js.eval("add.name + ':' + add.length").as_string(), "add:2")
        self.assertEqual(js.globals["add"](1, 2).as_number(), 3.0)
        self.assertEqual(calls, 2)

        caught = js.eval("try { add(1, 'x') } catch (e) { e.constructor.name + ': ' + e.message }")
        self.assertEqual(caught.as_string(), "TypeError: add() expects two numbers")
        with self.assertRaisesRegex(ant.JSError, "^TypeError: add\\(\\) expects two numbers$"):
            js.globals["add"]("a", "b")

        arity = js.eval("try { add(1) } catch (e) { e.constructor.name + '|' + e.message }").as_string()
        assert arity is not None
        self.assertTrue(arity.startswith("Error|"), arity)
        self.assertIn("missing 1 required positional argument", arity)

        named = js.function(lambda *rest: len(rest), name="countArgs", arity=3)
        self.assertEqual(named["name"].as_string(), "countArgs")
        self.assertEqual(named["length"].as_number(), 3.0)
        self.assertEqual(named(1, 2, 3, 4, 5).to_python(), 5)
        self.assertEqual(js.function(lambda: None)["name"].as_string(), "")

        def read_this() -> ant.Value:
            call = js.current_call
            assert call is not None
            self.assertFalse(call.is_construct)
            self.assertEqual(len(call), 0)
            self.assertTrue(call.arg(7).is_undefined())
            return call.this["name"]

        js.globals["readThis"] = read_this
        self.assertEqual(js.eval("readThis.call({ name: 'receiver' })").as_string(), "receiver")
        self.assertIsNone(js.current_call)

        def point(x: ant.Value) -> None:
            call = js.current_call
            assert call is not None
            self.assertTrue(call.is_construct)
            call.this["x"] = x

        js.globals["Point"] = js.function(point, name="Point")
        self.assertEqual(js.eval("const p = new Point(5); p instanceof Point ? p.x : -1").as_number(), 5.0)

        js.globals["nothing"] = lambda: None
        self.assertTrue(js.eval("nothing() === undefined").truthy())
        js.globals["structured"] = lambda: {"list": [1, "two", None], "ok": True}
        self.assertEqual(js.eval("JSON.stringify(structured())").as_string(), '{"list":[1,"two",null],"ok":true}')

        js.globals["outer"] = lambda f: f(lambda n: n.to_number() * 2).to_number() + 1
        self.assertEqual(js.eval("outer(double => double(20))").to_python(), 41)

    def test_exceptions_map_to_javascript_errors(self) -> None:
        js = self.js

        def relay(callback: ant.Value) -> ant.Value:
            return callback()

        js.globals["relay"] = relay
        identity = js.eval(
            "globalThis.marker = { tag: 'original' };"
            "try { relay(() => { throw marker }) } catch (e) { e === marker }"
        )
        self.assertIs(identity.as_bool(), True)

        def throw_value(value: ant.Value) -> None:
            raise ant.JSError(value)

        js.globals["throwValue"] = throw_value
        self.assertTrue(js.eval("try { throwValue(marker) } catch (e) { e === marker }").truthy())
        self.assertTrue(js.eval("try { throwValue(7) } catch (e) { e === 7 }").truthy())

        def explode() -> None:
            raise ValueError("kaboom")

        js.globals["explode"] = explode
        self.assertEqual(
            js.eval("try { explode() } catch (e) { e.constructor.name + ': ' + e.message }").as_string(),
            "Error: kaboom",
        )
        with self.assertRaisesRegex(ant.JSError, "^Error: kaboom$") as uncaught:
            js.eval("explode()")
        error = uncaught.exception.value
        assert error is not None
        self.assertTrue(error.is_error())

        def silent() -> None:
            raise KeyError()

        js.globals["silent"] = silent
        self.assertEqual(js.eval("try { silent() } catch (e) { e.message }").as_string(), "KeyError")

        js.globals["unconvertible"] = lambda: object()
        self.assertIn("cannot convert object", str(js.eval("try { unconvertible() } catch (e) { e.message }")))

        other = ant.Isolate()
        self.addCleanup(other.close)
        foreign = other.eval("({ from: 'elsewhere' })")

        def throw_foreign() -> None:
            raise ant.JSError(foreign)

        js.globals["throwForeign"] = throw_foreign
        self.assertEqual(js.eval("try { throwForeign() } catch (e) { String(e) }").as_string(), "Error: [object Object]")

        def interrupt() -> None:
            raise KeyboardInterrupt()

        js.globals["interrupt"] = interrupt
        with self.assertRaises(KeyboardInterrupt):
            js.eval("try { interrupt() } catch (e) {} 'swallowed by script'")
        self.assertEqual(js.eval("1 + 1").to_python(), 2)

        def close_inside() -> None:
            js.close()

        js.globals["closeInside"] = close_inside
        self.assertIn("cannot be closed", str(js.eval("try { closeInside() } catch (e) { e.message }")))
        self.assertFalse(js.closed)

    def test_callables_are_released_with_their_function(self) -> None:
        js = ant.Isolate()
        self.addCleanup(js.close)
        temporary: List[Any] = []

        def create() -> None:
            for index in range(8):
                def function(index: int = index) -> int:
                    return index

                temporary.append(weakref.ref(function))
                self.assertEqual(js.function(function)().to_python(), index)

        create()
        gc.collect()
        self.assertEqual(sum(ref() is not None for ref in temporary), 8)

        churn(js)
        after_collection = sum(ref() is not None for ref in temporary)
        self.assertLess(after_collection, 8)

        def kept() -> str:
            return "still here"

        kept_ref = weakref.ref(kept)
        js.globals["kept"] = kept
        del kept
        churn(js)
        gc.collect()
        self.assertIsNotNone(kept_ref())
        self.assertEqual(js.eval("kept()").as_string(), "still here")
        self.assertEqual(sum(ref() is not None for ref in temporary), after_collection)

        js.close()
        gc.collect()
        self.assertIsNone(kept_ref())
        self.assertEqual(sum(ref() is not None for ref in temporary), 0)

    def test_callables_may_own_values(self) -> None:
        js = self.js

        for round_number in range(16):
            held = js.eval(f"({{ round: {round_number} }})")

            def reader(held: ant.Value = held) -> ant.Value:
                return held["round"]

            function = js.function(reader)
            self.assertEqual(function().to_python(), round_number)
            if round_number == 15:
                js.globals["lastReader"] = function
            del held, reader, function

        churn(js)
        self.assertEqual(js.eval("lastReader()").to_python(), 15)

    def test_externals(self) -> None:
        js = ant.Isolate()
        self.addCleanup(js.close)

        token = Token("wrapped")
        token_ref = weakref.ref(token)
        external = js.external(token)
        del token

        self.assertTrue(external.is_external())
        self.assertEqual(external.type, ant.Type.OBJECT)
        self.assertIs(external.external(), token_ref())
        self.assertEqual(external.external().label, "wrapped")
        self.assertIs(external.to_python(), token_ref())
        self.assertFalse(js.object().is_external())
        self.assertIsNone(js.object().external())
        self.assertIsNone(js.value(1).external())

        empty = js.external(None)
        self.assertTrue(empty.is_external())
        self.assertIsNone(empty.external())

        def label_of(value: ant.Value) -> str:
            payload = value.external()
            if not isinstance(payload, Token):
                raise ant.JSError("not a Token", ant.ErrorKind.TYPE)
            return payload.label

        js.globals["wrapped"] = external
        js.globals["labelOf"] = label_of
        self.assertEqual(js.eval("labelOf(wrapped)").as_string(), "wrapped")
        with self.assertRaisesRegex(ant.JSError, "^TypeError: not a Token$"):
            js.eval("labelOf({})")

        del external
        churn(js)
        gc.collect()
        self.assertIsNotNone(token_ref())

        dropped = [weakref.ref(payload) for payload in self._externals(js, 8)]
        churn(js)
        gc.collect()
        self.assertLess(sum(ref() is not None for ref in dropped), 8)

        js.close()
        gc.collect()
        self.assertIsNone(token_ref())
        self.assertEqual(sum(ref() is not None for ref in dropped), 0)

    @staticmethod
    def _externals(js: ant.Isolate, count: int) -> List[Token]:
        payloads = [Token(f"dropped-{index}") for index in range(count)]
        for payload in payloads:
            js.external(payload)
        return payloads


class CollectionTests(unittest.TestCase):
    def test_stored_values_survive_collection(self) -> None:
        with ant.Isolate() as js:
            kept = [js.eval(f"({{ index: {index}, label: 'item-' + {index}, items: [{index}] }})") for index in range(256)]

            for _ in range(20000):
                js.object()
            churn(js)

            for index, value in enumerate(kept):
                self.assertEqual(value["label"].as_string(), f"item-{index}")
                self.assertEqual(value["items"][0].as_number(), float(index))

            copies = {index: value for index, value in enumerate(kept)}
            del kept, value
            churn(js)
            self.assertEqual(copies[255]["index"].as_number(), 255.0)
            self.assertEqual(copies[0].to_python(), {"index": 0, "label": "item-0", "items": [0]})

    def test_handles_dropped_on_another_thread_are_drained(self) -> None:
        with ant.Isolate() as js:
            payloads = [Token(f"payload-{index}") for index in range(8)]
            refs = [weakref.ref(payload) for payload in payloads]
            values = [js.external(payload) for payload in payloads]
            del payloads

            js.collect_garbage()
            self.assertEqual(len(js._pending), 0)
            self.assertEqual(sum(ref() is not None for ref in refs), 8)

            def drop() -> int:
                values.clear()
                gc.collect()
                return threading.get_ident()

            self.assertNotEqual(run_in_thread(drop), threading.get_ident())
            self.assertEqual(len(js._pending), 8)
            self.assertEqual(sum(ref() is not None for ref in refs), 8)

            self.assertEqual(js.eval("1").to_python(), 1)
            self.assertEqual(len(js._pending), 0)

            churn(js)
            gc.collect()
            self.assertLess(sum(ref() is not None for ref in refs), 8)

    def test_released_handles_are_reused(self) -> None:
        with ant.Isolate() as js:
            first = js.object()
            baseline = first._handle
            self.assertGreater(baseline, 0)
            self.assertEqual(js.value(1.5)._handle, 0)
            self.assertEqual(js.value(True)._handle, 0)

            for _ in range(5000):
                js.object()
            self.assertLess(js.object()._handle, baseline + 8)

            first.close()
            self.assertTrue(first.closed)
            first.close()
            with self.assertRaisesRegex(RuntimeError, "value is closed"):
                first.keys()
            with self.assertRaisesRegex(RuntimeError, "value is closed"):
                js.globals["closed"] = first

    def test_values_are_inert_after_close(self) -> None:
        js = ant.Isolate()
        target = js.eval("({ name: 'ant', list: [1, 2] })")
        number = js.value(4)
        function = js.function(lambda: 1)
        with self.assertRaises(ant.JSError) as caught:
            js.eval("throw new Error('kept')")
        error = caught.exception

        self.assertFalse(target.closed)
        js.close()
        js.close()
        self.assertTrue(js.closed)
        self.assertTrue(target.closed)
        self.assertEqual(repr(js), "<ant.Isolate closed>")

        operations: List[Callable[[], Any]] = [
            lambda: target["name"],
            lambda: target.keys(),
            lambda: target.to_python(),
            lambda: len(target["list"]),
            lambda: str(target),
            lambda: bool(target),
            lambda: number.as_number(),
            lambda: number.type,
            lambda: function(),
            lambda: js.eval("1"),
            lambda: js.globals,
            lambda: js.value(1),
            lambda: js.collect_garbage(),
            lambda: js.run_loop(),
        ]
        for operation in operations:
            with self.assertRaisesRegex(RuntimeError, "isolate is closed"):
                operation()

        self.assertEqual(repr(target), "<ant.Value closed>")
        self.assertEqual(error.message, "Error: kept")
        assert error.value is not None
        self.assertTrue(error.value.closed)
        self.assertEqual(ant.JSError(target).message, "uncaught exception")

        target.close()
        del target, number, function, error, caught
        gc.collect()
        self.assertEqual(len(js._pending), 0)

        with self.assertRaisesRegex(RuntimeError, "isolate is closed"):
            with js:
                pass

    def test_dropped_isolate_closes_itself(self) -> None:
        payload = Token()
        ref = weakref.ref(payload)

        def scope() -> None:
            js = ant.Isolate()
            js.globals["payload"] = js.external(payload)

        scope()
        del payload
        gc.collect()
        self.assertIsNone(ref())


class AsyncTests(IsolateCase):
    def test_promises_and_event_loop(self) -> None:
        js = self.js

        promise = js.promise()
        self.assertTrue(promise.is_promise())
        self.assertEqual(promise.promise_state(), ant.PromiseState.PENDING)
        self.assertIsNone(promise.promise_result())
        self.assertIsNone(js.value(1).promise_state())
        self.assertIsNone(js.value(1).promise_result())
        with self.assertRaises(TypeError):
            js.object().resolve(1)

        js.globals["hostPromise"] = promise
        js.eval("globalThis.seen = []; hostPromise.then(v => seen.push(v))")
        promise.resolve("resolved")
        self.assertEqual(js.eval("seen.length").to_python(), 0)
        js.run_microtasks()
        self.assertEqual(js.eval("seen.join()").as_string(), "resolved")
        self.assertEqual(promise.promise_state(), ant.PromiseState.FULFILLED)
        settled = promise.promise_result()
        assert settled is not None
        self.assertEqual(settled.as_string(), "resolved")

        rejected = js.promise()
        rejected.reject(7)
        self.assertEqual(rejected.promise_state(), ant.PromiseState.REJECTED)
        with self.assertRaises(ant.JSError) as waited:
            js.wait(rejected)
        reason = waited.exception.value
        assert reason is not None
        self.assertEqual(reason.as_number(), 7.0)

        self.assertEqual(js.wait(5).as_number(), 5.0)

        delayed = js.eval("new Promise(resolve => setTimeout(() => resolve('later'), 10))")
        self.assertEqual(js.wait(delayed).as_string(), "later")

        failing = js.eval("(async () => { await null; throw new Error('async failure') })()")
        with self.assertRaisesRegex(ant.JSError, "^Error: async failure$"):
            js.wait(failing)

        js.eval(
            "globalThis.order = [];"
            "setTimeout(() => order.push('b'), 20);"
            "setTimeout(() => order.push('a'), 5);"
            "queueMicrotask(() => order.push('micro'));"
            "order.push('sync')"
        )
        js.run_loop()
        self.assertEqual(js.eval("order.join()").as_string(), "sync,micro,a,b")

        js.eval("globalThis.polled = false; setTimeout(() => { polled = true }, 5)")
        turns = 0
        while js.poll():
            turns += 1
            self.assertLess(turns, 100000000)
        self.assertTrue(js.eval("polled").truthy())

    def test_host_functions_settle_promises_from_timers(self) -> None:
        js = self.js
        deferred: List[ant.Value] = []

        def start() -> ant.Value:
            promise = js.promise()
            deferred.append(promise)
            return promise

        def finish(value: ant.Value) -> None:
            deferred.pop().resolve({"echo": value})

        js.globals["start"] = start
        js.globals["finish"] = finish
        result = js.eval("(async () => { setTimeout(() => finish('pong'), 5); return (await start()).echo })()")
        self.assertEqual(js.wait(result).as_string(), "pong")


class ModuleTests(IsolateCase):
    def test_modules(self) -> None:
        js = self.js

        counter = js.eval_module(
            "embed/counter.mjs",
            "let count = 0; export function increment() { return ++count } export const label = 'module';",
        )
        self.assertEqual(counter["label"].as_string(), "module")
        for _ in range(3):
            counter.call_method("increment")
        self.assertEqual(counter.call_method("increment").as_number(), 4.0)

        traced = js.eval_module("embed/traced.mjs", "export function trace() {\n  return new Error('here').stack\n}")
        stack = traced.call_method("trace").as_string()
        assert stack is not None
        self.assertIn("at trace (embed/traced.mjs:2:", stack)

        with self.assertRaises(ant.JSError):
            js.eval_module("embed/broken.mjs", "export const = 1")
        with self.assertRaises(ant.JSError):
            js.eval_module("bad\0name.mjs", "export {}")

        js.register_module("host:library", "export const answer = 42; export default 'host library';")
        with self.assertRaises(ValueError):
            js.register_module("host:library", "export {}")

        consumer = js.eval_module(
            "embed/consumer.mjs",
            "import text, { answer } from 'host:library'; export const seen = text + ':' + answer;",
        )
        self.assertEqual(consumer["seen"].as_string(), "host library:42")

        self.assertTrue(js.import_module("node:path")["join"].is_function())
        self.assertEqual(js.import_module("host:library")["answer"].to_python(), 42)
        with self.assertRaises(ant.JSError):
            js.import_module("host:missing")


class Sandbox:
    def __init__(self, js: ant.Isolate) -> None:
        self.js = weakref.proxy(js)
        self.resolved: List[str] = []
        self.loaded: List[str] = []
        self.referrers: List[str] = []

    def resolve(self, specifier: str, referrer: str) -> Optional[str]:
        self.resolved.append(specifier)
        self.referrers.append(referrer)
        if specifier == "./math":
            return "app:math"
        if specifier == "host:config":
            return "app:config"
        if specifier == "host:inline":
            return "app:inline"
        if specifier == "host:denied":
            raise PermissionError("denied by host")
        return None

    def load(self, key: str) -> Any:
        self.loaded.append(key)
        if key == "app:math":
            return "export const square = x => x * x;"
        if key == "app:config":
            return {"limit": 3}
        if key == "app:inline":
            return self.js.eval("({ made: 'in javascript' })")
        raise LookupError(f"unknown key {key}")


class BareTests(unittest.TestCase):
    def test_bare_isolate_with_loader(self) -> None:
        with ant.Isolate(bare=True) as js:
            self.assertTrue(js.is_bare)
            self.assertEqual(js.eval("[1, 2, 3].map(x => x * 2).at(-1)").to_python(), 6)
            self.assertEqual(js.eval("typeof process").as_string(), "undefined")
            with self.assertRaises(ant.JSError) as sealed:
                js.eval_module("sandbox/untrusted.mjs", "import fs from 'node:fs';")
            thrown = sealed.exception.value
            assert thrown is not None
            self.assertTrue(thrown.is_error())

            sandbox = Sandbox(js)
            sandbox_ref = weakref.ref(sandbox)
            js.set_module_loader(sandbox)

            main = js.eval_module(
                "sandbox/main.mjs",
                "import { square } from './math';"
                "import config from 'host:config';"
                "import inline from 'host:inline';"
                "export const area = square(config.limit);"
                "export const made = inline.made;",
            )
            self.assertEqual(main["area"].as_number(), 9.0)
            self.assertEqual(main["made"].as_string(), "in javascript")
            self.assertEqual(sandbox.resolved, ["./math", "host:config", "host:inline"])
            self.assertEqual(sandbox.loaded, ["app:math", "app:config", "app:inline"])
            self.assertTrue(all(referrer.startswith("sandbox/") for referrer in sandbox.referrers), sandbox.referrers)

            with self.assertRaisesRegex(ant.JSError, "^Error: denied by host$"):
                js.eval_module("sandbox/denied.mjs", "import 'host:denied';")

            sandbox.resolved.clear()
            sandbox.loaded.clear()
            dynamic = js.eval_module(
                "sandbox/dynamic.mjs",
                "export let seen = [];"
                "import('./math').then(m => seen.push(m.square(4)));"
                "import('host:unknown').catch(e => seen.push(e.constructor.name));",
            )
            for _ in range(8):
                js.run_microtasks()
            self.assertEqual(sorted(str(item) for item in dynamic["seen"]), ["16", "Error"])
            self.assertEqual(sandbox.resolved, ["./math", "host:unknown"])
            self.assertEqual(sandbox.loaded, [])

            with self.assertRaises(ant.JSError):
                js.eval_module("sandbox/missing.mjs", "import 'node:fs';")

            js.set_module_loader(None)
            with self.assertRaises(ant.JSError):
                js.eval_module("sandbox/unloaded.mjs", "import 'host:config2';")
            del sandbox, main, dynamic

        gc.collect()
        self.assertIsNone(sandbox_ref())


class UncaughtTests(unittest.TestCase):
    def check(self, js: ant.Isolate, timers: bool) -> None:
        seen: List[Any] = []
        js.set_uncaught_handler(lambda promise, reason: seen.append((promise, reason)))

        js.eval("Promise.reject(new Error('oopsie')); 0")
        js.run_loop()
        self.assertEqual(len(seen), 1)
        promise, reason = seen[0]
        self.assertIsNotNone(promise)
        self.assertTrue(promise.is_promise())
        self.assertTrue(reason.is_error())
        self.assertEqual(reason["message"].as_string(), "oopsie")

        js.eval("Promise.reject(new Error('caught')).catch(() => {}); 0")
        js.run_loop()
        self.assertEqual(len(seen), 1)

        if timers:
            js.eval("setTimeout(() => { throw new Error('later') }, 0); 0")
            js.run_loop()
            self.assertEqual(len(seen), 2)
            self.assertIsNone(seen[1][0])
            self.assertEqual(seen[1][1]["message"].as_string(), "later")

        js.set_uncaught_handler(lambda promise, reason: seen.append(js.eval("6 * 7").to_python()))
        js.eval("Promise.reject(new Error('reentrant')); 0")
        js.run_loop()
        self.assertEqual(seen.pop(), 42)

        def failing(promise: Optional[ant.Value], reason: ant.Value) -> None:
            raise LookupError(reason["message"].as_string())

        js.set_uncaught_handler(failing)
        js.eval("Promise.reject(new Error('raised')); 0")
        with self.assertRaisesRegex(LookupError, "raised"):
            js.run_loop()

        count = len(seen)
        js.set_uncaught_handler(None)
        js.eval("Promise.reject(new Error('expected on stderr')); 0")
        js.run_loop()
        self.assertEqual(len(seen), count)
        self.assertEqual(js.eval("4 + 4").to_python(), 8)
        seen.clear()

    def test_uncaught_errors_reach_the_handler(self) -> None:
        with ant.Isolate(bare=True) as js:
            self.check(js, False)
        with ant.Isolate() as js:
            self.check(js, True)


class InterruptTests(unittest.TestCase):
    SPIN = "for (;;) {}"
    COUNT = "let n = 0; for (let i = 0; i < 1000000; i++) n += 1; n"

    def interrupted(self, js: ant.Isolate, source: str) -> ant.Interrupted:
        watchdog = threading.Timer(0.03, js.interrupt)
        watchdog.start()
        try:
            with self.assertRaises(ant.Interrupted) as caught:
                js.eval(source)
        finally:
            watchdog.join()
        return caught.exception

    def test_another_thread_stops_a_running_script(self) -> None:
        with ant.Isolate(interruptible=True) as js:
            self.assertTrue(js.is_interruptible)
            error = self.interrupted(js, self.SPIN)
            self.assertIsInstance(error, ant.JSError)
            self.assertIn("Script execution interrupted", error.message)
            self.assertEqual(js.eval("1 + 1").to_python(), 2)

            self.interrupted(js, "function step(i) { return i + 1 } let total = 0; for (;;) total = step(total);")
            self.assertEqual(js.eval(self.COUNT).to_python(), 1000000)

            with self.assertRaises(ant.JSError) as plain:
                js.eval("throw new Error('plain')")
            self.assertNotIsInstance(plain.exception, ant.Interrupted)

    def test_try_catch_cannot_swallow_an_interrupt(self) -> None:
        with ant.Isolate(interruptible=True) as js:
            self.interrupted(
                js,
                "globalThis.caught = 0;"
                "for (;;) { try { for (;;) {} } catch { caught++ } finally { caught++ } }",
            )
            self.assertEqual(js.eval("caught").to_python(), 0)
            self.assertEqual(js.eval(self.COUNT).to_python(), 1000000)

    def test_host_functions_cannot_swallow_an_interrupt(self) -> None:
        with ant.Isolate(interruptible=True) as js:
            seen: List[BaseException] = []

            def spin() -> int:
                try:
                    js.eval(self.SPIN)
                except ant.Interrupted as error:
                    seen.append(error)
                return 1

            js.globals["spin"] = spin
            self.interrupted(js, "spin(); globalThis.afterSpin = true")
            self.assertEqual(len(seen), 1)
            self.assertTrue(js.eval("globalThis.afterSpin").is_undefined())

            js.globals["stop"] = js.interrupt
            with self.assertRaises(ant.Interrupted):
                js.eval("stop(); for (;;) {}")
            self.assertEqual(js.eval(self.COUNT).to_python(), 1000000)

    def test_pending_interrupts_and_clear(self) -> None:
        with ant.Isolate(interruptible=True) as js:
            js.interrupt()
            with self.assertRaises(ant.Interrupted):
                js.eval(self.SPIN)
            self.assertEqual(js.eval(self.COUNT).to_python(), 1000000)

            js.interrupt()
            js.clear_interrupt()
            self.assertEqual(js.eval(self.COUNT).to_python(), 1000000)

            with self.assertRaisesRegex(RuntimeError, "thread that created it"):
                run_in_thread(js.clear_interrupt)

    def test_interrupt_needs_an_interruptible_isolate(self) -> None:
        with ant.Isolate() as js:
            self.assertFalse(js.is_interruptible)
            js.interrupt()
            run_in_thread(js.interrupt)
            self.assertEqual(js.eval(self.COUNT).to_python(), 1000000)
            js.clear_interrupt()
            with self.assertRaisesRegex(ValueError, "interruptible=True"):
                js.eval("1", timeout=1)
            self.assertEqual(js.eval("1", timeout=None).to_python(), 1)

    def test_interrupt_after_close_does_nothing(self) -> None:
        js = ant.Isolate(interruptible=True)
        js.close()
        js.interrupt()
        run_in_thread(js.interrupt)
        with self.assertRaisesRegex(RuntimeError, "closed"):
            js.clear_interrupt()

        for _ in range(20):
            racing = ant.Isolate(interruptible=True)
            started = threading.Event()
            done = threading.Event()

            def hammer() -> None:
                while not done.is_set():
                    racing.interrupt()
                    started.set()

            worker = threading.Thread(target=hammer)
            worker.start()
            started.wait(timeout=30)
            racing.close()
            done.set()
            worker.join()
            self.assertTrue(racing.closed)

    def test_timeouts(self) -> None:
        with ant.Isolate(interruptible=True) as js:
            with self.assertRaises(ant.Interrupted):
                js.eval(self.SPIN, timeout=0.03)
            self.assertEqual(js.eval(self.COUNT, timeout=60).to_python(), 1000000)
            self.assertEqual(js.eval(self.COUNT).to_python(), 1000000)

            with self.assertRaises(ant.Interrupted):
                js.eval_module("spin.mjs", self.SPIN, timeout=0.03)

            spin = js.eval("(function () { for (;;) {} })")
            with self.assertRaises(ant.Interrupted):
                spin(timeout=0.03)
            with self.assertRaises(ant.Interrupted):
                js.object({"spin": spin}).call_method("spin", timeout=0.03)
            self.assertEqual(js.eval("(a, b) => a + b")(40, 2, timeout=60).to_python(), 42)

            for bad in (0, -1, float("nan"), float("inf")):
                with self.assertRaises(ValueError):
                    js.eval("1", timeout=bad)

    def test_a_timeout_during_a_host_call_lands_when_it_returns(self) -> None:
        with ant.Isolate(interruptible=True) as js:
            js.globals["block"] = lambda: time.sleep(0.3) or True
            with self.assertRaises(ant.Interrupted):
                js.eval("block(); globalThis.afterBlock = true", timeout=0.03)
            self.assertIsNone(js.eval("globalThis.afterBlock").to_python())
            self.assertEqual(js.eval(self.COUNT).to_python(), 1000000)

    def test_bare_isolates_can_be_interruptible(self) -> None:
        with ant.Isolate(bare=True, interruptible=True) as js:
            self.assertTrue(js.is_bare)
            with self.assertRaises(ant.Interrupted):
                js.eval(self.SPIN, timeout=0.03)
            self.assertEqual(js.eval("1 + 1").to_python(), 2)


class HeapLimitTests(unittest.TestCase):
    GROW = "(() => { const keep = []; for (;;) keep.push(new Array(1024).fill(0)) })()"

    def test_a_heap_limit_stops_a_growing_script(self) -> None:
        with ant.Isolate(heap_limit=64 << 20) as js:
            self.assertFalse(js.is_interruptible)
            with self.assertRaises(ant.HeapLimitExceeded) as caught:
                js.eval(self.GROW)
            self.assertIsInstance(caught.exception, ant.Interrupted)
            self.assertEqual(caught.exception.value["code"].to_python(), "ERR_HEAP_LIMIT_EXCEEDED")
            self.assertEqual(js.eval("1 + 1").to_python(), 2)

            with self.assertRaises(ant.HeapLimitExceeded):
                js.eval(f"globalThis.caught = 0; try {{ {self.GROW} }} catch {{ caught++ }}")
            self.assertEqual(js.eval("caught").to_python(), 0)
            self.assertEqual(js.eval("1 + 1").to_python(), 2)

    def test_an_interrupt_is_not_a_heap_limit_stop(self) -> None:
        with ant.Isolate(interruptible=True, heap_limit=64 << 20) as js:
            with self.assertRaises(ant.Interrupted) as caught:
                js.eval("for (;;) {}", timeout=0.03)
            self.assertNotIsInstance(caught.exception, ant.HeapLimitExceeded)


class ThreadTests(unittest.TestCase):
    def test_values_do_not_cross_isolates(self) -> None:
        with ant.Isolate() as first, ant.Isolate() as second:
            foreign = second.object()
            with self.assertRaisesRegex(ValueError, "another isolate"):
                first.object()["foreign"] = foreign
            with self.assertRaisesRegex(ValueError, "another isolate"):
                first.globals["JSON"]["stringify"](foreign)
            with self.assertRaisesRegex(ValueError, "another isolate"):
                first.value([foreign])

    def test_wrong_thread_use_raises(self) -> None:
        with ant.Isolate() as js:
            value = js.eval("({ answer: 42 })")

            attempts: List[Callable[[], Any]] = [
                lambda: js.eval("1"),
                lambda: js.globals,
                lambda: js.value("text"),
                lambda: value["answer"],
                lambda: value.to_python(),
                lambda: value.type,
                lambda: str(value),
                lambda: js.collect_garbage(),
                lambda: js.close(),
            ]

            def misuse() -> List[str]:
                messages = []
                for attempt in attempts:
                    try:
                        attempt()
                        messages.append("no error")
                    except RuntimeError as error:
                        messages.append(str(error))
                messages.append(repr(value))
                return messages

            messages = run_in_thread(misuse)
            self.assertEqual(messages.pop(), "<ant.Value>")
            for message in messages:
                self.assertIn("thread that created it", message)
            self.assertFalse(js.closed)
            self.assertEqual(value["answer"].to_python(), 42)

    def test_isolates_run_on_their_own_threads(self) -> None:
        results: List[Any] = [None] * 4
        barrier = threading.Barrier(4)

        def work(worker: int) -> None:
            try:
                with ant.Isolate() as js:
                    barrier.wait(timeout=30)
                    js.globals["worker"] = worker
                    js.globals["report"] = lambda total: total.to_python()
                    total = js.eval("let t = 0; for (let i = 0; i < 100000; i++) t += i % (worker + 2); report(t)")
                    kept = [js.eval(f"({{ n: {index} }})") for index in range(64)]
                    churn(js)
                    results[worker] = (total.to_python(), sum(item["n"].to_python() for item in kept))
            except BaseException as error:
                results[worker] = error

        workers = [threading.Thread(target=work, args=(worker,)) for worker in range(4)]
        for thread in workers:
            thread.start()
        for thread in workers:
            thread.join()

        for worker, result in enumerate(results):
            expected = sum(index % (worker + 2) for index in range(100000))
            self.assertEqual(result, (expected, sum(range(64))))


if __name__ == "__main__":
    unittest.main()
