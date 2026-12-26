use std::cell::{Cell, RefCell};
use std::rc::Rc;
use std::thread;
use std::time::Duration;

use rusty_ant::{Error, ErrorKind, InterruptHandle, Isolate, ModuleLoader, Options, Persistent, PromiseState, Result, Type, Value};

fn interrupt_later(handle: InterruptHandle) -> thread::JoinHandle<bool> {
    thread::spawn(move || {
        thread::sleep(Duration::from_millis(30));
        handle.interrupt()
    })
}

fn interrupted(js: &Isolate, source: &str) -> Error {
    js.clear_interrupt();
    let watchdog = interrupt_later(js.interrupt_handle());
    let error = js.eval(source).unwrap_err();
    assert!(watchdog.join().unwrap());
    error
}

fn churn(js: &Isolate) {
    for _ in 0..3 {
        js.eval("for (let i = 0; i < 20000; i++) ({ junk: [i, 'x' + i] })").unwrap();
        js.collect_garbage();
    }
}

#[test]
fn values_round_trip() -> Result<()> {
    let js = Isolate::new()?;

    assert_eq!(js.eval("1 + 2 * 3")?.as_number(), Some(7.0));
    assert_eq!(js.eval("'a' + 'b'")?.as_string().as_deref(), Some("ab"));
    assert_eq!(js.eval("true")?.as_bool(), Some(true));
    assert_eq!(js.eval("'x'")?.as_number(), None);
    assert_eq!(js.eval("1")?.as_string(), None);

    assert_eq!(js.undefined().type_of(), Type::Undefined);
    assert_eq!(js.null().type_of(), Type::Null);
    assert_eq!(js.eval("10n")?.type_of(), Type::BigInt);
    assert_eq!(js.eval("Symbol()")?.type_of(), Type::Symbol);
    assert_eq!(js.eval("new Map()")?.type_of(), Type::Object);
    assert_eq!(js.eval("Math.max")?.type_of(), Type::Function);
    assert!(js.eval("[1]")?.is_array());
    assert!(js.eval("Promise.resolve()")?.is_promise());
    assert!(js.eval("new TypeError('x')")?.is_error());
    assert!(js.eval("new Proxy({}, {})")?.is_proxy());
    assert!(!js.eval("({})")?.is_proxy());

    let text = js.string("h\u{e9}llo \u{1f41c}");
    assert_eq!(text.as_string().as_deref(), Some("h\u{e9}llo \u{1f41c}"));
    assert_eq!(text.get("length")?.as_number(), Some(8.0));

    assert_eq!(js.eval("'42'")?.to_number()?, 42.0);
    assert!(js.eval("Symbol()")?.to_number().is_err());
    assert_eq!(js.eval("[1, [2, 3]]")?.coerce_string()?, "1,2,3");
    assert_eq!(format!("{}", js.eval("({ toString() { return 'custom' } })")?), "custom");

    assert!(js.string("same").strict_equals(&js.eval("'sa' + 'me'")?));
    assert!(!js.number(1.0).strict_equals(&js.string("1")));
    assert!(js.value(Some(3)).strict_equals(&js.number(3.0)));
    assert!(js.value(None::<f64>).is_null());
    assert!(js.value(()).is_undefined());
    Ok(())
}

#[test]
fn objects_and_arrays() -> Result<()> {
    let js = Isolate::new()?;
    let object = js.object();

    object.set("name", "ant")?;
    object.set("count", 3)?;
    object.set("nested", js.eval("({ deep: [1, 2, 3] })")?)?;

    assert_eq!(object.get("name")?.as_string().as_deref(), Some("ant"));
    assert!(object.get("missing")?.is_undefined());
    assert!(object.has("count")?);
    assert!(object.delete("count")?);
    assert!(!object.has("count")?);
    assert_eq!(object.keys()?, ["name", "nested"]);
    assert_eq!(object.get("nested")?.get("deep")?.len(), 3);

    let symbol = js.eval("Symbol.for('key')")?;
    assert!(!object.has_value(&symbol)?);
    object.set_value(&symbol, 9)?;
    assert_eq!(object.get_value(&symbol)?.as_number(), Some(9.0));
    assert!(object.has_value(&symbol)?);
    assert!(object.delete_value(&symbol)?);
    assert!(!object.has_value(&symbol)?);
    assert!(js.number(1.0).has_value(&symbol).is_err());

    assert_eq!(js.string("quoted").inspect()?, "'quoted'");
    assert_eq!(format!("{:?}", js.eval("[1, 'two']")?), "[ 1, 'two' ]");
    assert_eq!(format!("{}", js.eval("[1, 'two']")?), "1,two");

    let array = js.array();
    for n in 0..4 {
        array.push(n * 10);
    }
    array.set_index(5, "tail")?;
    assert_eq!(array.len(), 6);
    assert_eq!(array.get_index(2)?.as_number(), Some(20.0));
    assert!(array.get_index(4)?.is_undefined());

    let items = array.to_vec()?;
    assert_eq!(items[5].as_string().as_deref(), Some("tail"));

    js.global().set("hostArray", &array)?;
    assert_eq!(js.eval("hostArray.filter(x => typeof x === 'number').length")?.as_number(), Some(4.0));
    assert!(object.is_empty());
    Ok(())
}

#[test]
fn errors_carry_the_thrown_value() -> Result<()> {
    let js = Isolate::new()?;

    let syntax = js.eval("let x = {").unwrap_err();
    assert!(syntax.is_thrown());
    assert!(syntax.message().starts_with("SyntaxError"), "{syntax}");
    assert_eq!(syntax.value(&js).unwrap().get("name")?.as_string().as_deref(), Some("SyntaxError"));

    let primitive = js.eval("throw 42").unwrap_err();
    assert_eq!(primitive.message(), "42");
    assert_eq!(primitive.value(&js).unwrap().as_number(), Some(42.0));

    for (source, message) in [
        ("throw 0.1", "0.1"),
        ("throw NaN", "NaN"),
        ("throw Infinity", "Infinity"),
        ("throw -Infinity", "-Infinity"),
        ("throw -0", "0"),
    ] {
        assert_eq!(js.eval(source).unwrap_err().message(), message, "{source}");
    }

    let getter = js.eval("({ get boom() { throw new RangeError('getter failed') } })")?;
    let error = getter.get("boom").unwrap_err();
    assert_eq!(error.to_string(), "RangeError: getter failed");

    let setter = js.eval("({ set boom(v) { throw new Error('setter failed') } })")?;
    assert_eq!(setter.set("boom", 1).unwrap_err().to_string(), "Error: setter failed");

    assert_eq!(js.null().get("x").unwrap_err().to_string(), "TypeError: Cannot read properties of null");
    assert!(js.undefined().set("x", 1).is_err());
    assert!(js.number(1.0).call(None, &[]).is_err());
    assert!(js.eval("(() => 1)")?.construct(&[]).is_err());
    assert_eq!(js.eval("2 + 2")?.as_number(), Some(4.0));

    let host = js.error(ErrorKind::Range, "out of range");
    assert!(host.is_error());
    assert_eq!(host.coerce_string()?, "RangeError: out of range");

    let other = Isolate::new()?;
    assert!(syntax.value(&other).is_none());
    Ok(())
}

#[test]
fn host_functions() -> Result<()> {
    let js = Isolate::new()?;
    let global = js.global();
    let calls = Rc::new(Cell::new(0));
    let seen = calls.clone();

    let add = js.function("add", 2, move |call| {
        seen.set(seen.get() + 1);
        match (call.arg(0).as_number(), call.arg(1).as_number()) {
            (Some(a), Some(b)) => Ok(call.isolate().number(a + b)),
            _ => Err(Error::type_error(format!("add() expects two numbers, got {}", call.len()))),
        }
    });

    global.set("add", &add)?;
    assert_eq!(js.eval("add(10, 32)")?.as_number(), Some(42.0));
    assert_eq!(js.eval("add.name + ':' + add.length")?.as_string().as_deref(), Some("add:2"));
    assert_eq!(add.call(None, &[&js.number(1.0), &js.number(2.0)])?.as_number(), Some(3.0));
    assert_eq!(calls.get(), 2);

    let caught = js.eval("try { add(1) } catch (e) { e.constructor.name + ': ' + e.message }")?;
    assert_eq!(caught.as_string().as_deref(), Some("TypeError: add() expects two numbers, got 1"));
    assert_eq!(add.call(None, &[]).unwrap_err().to_string(), "TypeError: add() expects two numbers, got 0");

    global.set(
        "readThis",
        js.function("readThis", 0, |call| {
            assert!(!call.is_construct());
            assert!(call.arg(7).is_undefined());
            call.this().get("name")
        }),
    )?;
    assert_eq!(js.eval("readThis.call({ name: 'receiver' })")?.as_string().as_deref(), Some("receiver"));

    global.set(
        "Point",
        js.function("Point", 1, |call| {
            assert!(call.is_construct());
            call.this().set("x", call.arg(0))?;
            Ok(call.isolate().undefined())
        }),
    )?;
    assert_eq!(js.eval("const p = new Point(5); p instanceof Point ? p.x : -1")?.as_number(), Some(5.0));

    global.set("relay", js.function("relay", 1, |call| call.arg(0).call(None, &[])))?;
    let identity = js.eval(
        "const marker = { tag: 'original' };
         try { relay(() => { throw marker }) } catch (e) { e === marker }",
    )?;
    assert_eq!(identity.as_bool(), Some(true));

    global.set("explode", js.function("explode", 0, |_| panic!("kaboom")))?;
    let panicked = js.eval("try { explode() } catch (e) { e.message }")?;
    assert_eq!(panicked.as_string().as_deref(), Some("host function panicked: kaboom"));
    assert_eq!(js.eval("add(1, 1)")?.as_number(), Some(2.0));
    Ok(())
}

#[test]
fn closures_are_dropped_with_their_function() -> Result<()> {
    let token = Rc::new(());

    {
        let js = Isolate::new()?;
        for _ in 0..8 {
            let captured = token.clone();
            js.function("temporary", 0, move |call| {
                let _ = &captured;
                Ok(call.isolate().undefined())
            });
        }
        assert_eq!(Rc::strong_count(&token), 9);

        churn(&js);
        let after_collection = Rc::strong_count(&token);
        assert!(after_collection < 9, "collected functions release their closures");

        let captured = token.clone();
        js.global().set("kept", js.function("kept", 0, move |call| {
            let _ = &captured;
            Ok(call.isolate().undefined())
        }))?;
        churn(&js);
        assert_eq!(Rc::strong_count(&token), after_collection + 1);
    }

    assert_eq!(Rc::strong_count(&token), 1);
    Ok(())
}

#[inline(never)]
fn build_graph<'js>(js: &'js Isolate, into: &mut Vec<Value<'js>>) -> Result<()> {
    for index in 0..256 {
        into.push(js.eval(&format!("({{ index: {index}, label: 'item-' + {index}, items: [{index}] }})"))?);
    }
    Ok(())
}

#[test]
fn heap_stored_values_survive_collection() -> Result<()> {
    let js = Isolate::new()?;
    let mut kept = Vec::new();
    build_graph(&js, &mut kept)?;

    for _ in 0..200_000 {
        drop(js.object());
    }
    churn(&js);

    for (index, value) in kept.iter().enumerate() {
        assert_eq!(value.get("label")?.as_string(), Some(format!("item-{index}")));
        assert_eq!(value.get("items")?.get_index(0)?.as_number(), Some(index as f64));
    }

    let copies: Vec<Value> = kept.to_vec();
    drop(kept);
    churn(&js);
    assert_eq!(copies[255].get("index")?.as_number(), Some(255.0));
    Ok(())
}

#[test]
fn persistent_values_outlive_scopes_and_isolates() -> Result<()> {
    let stored: Rc<RefCell<Option<Persistent>>> = Rc::new(RefCell::new(None));
    let leaked: Persistent;

    {
        let js = Isolate::new()?;
        let slot = stored.clone();

        js.global().set(
            "remember",
            js.function("remember", 1, move |call| {
                *slot.borrow_mut() = Some(call.arg(0).persist());
                Ok(call.isolate().undefined())
            }),
        )?;

        js.eval("remember({ secret: 'kept by rust' })")?;
        churn(&js);

        let persistent = stored.borrow().clone().unwrap();
        let value = persistent.get(&js).unwrap();
        assert_eq!(value.get("secret")?.as_string().as_deref(), Some("kept by rust"));

        let other = Isolate::new()?;
        assert!(persistent.get(&other).is_none());
        leaked = persistent;
    }

    let js = Isolate::new()?;
    assert!(leaked.get(&js).is_none());
    drop(leaked.clone());
    drop(leaked);
    stored.borrow_mut().take();
    Ok(())
}

#[test]
fn closures_may_own_persistent_values() -> Result<()> {
    let js = Isolate::new()?;

    for round in 0..16 {
        let held = js.eval(&format!("({{ round: {round} }})"))?.persist();
        let reader = js.function("reader", 0, move |call| held.get(call.isolate()).unwrap().get("round"));
        assert_eq!(reader.call(None, &[])?.as_number(), Some(round as f64));
        if round == 15 {
            js.global().set("lastReader", &reader)?;
        }
    }

    churn(&js);
    assert_eq!(js.eval("lastReader()")?.as_number(), Some(15.0));
    Ok(())
}

#[test]
fn promises_and_event_loop() -> Result<()> {
    let js = Isolate::new()?;

    let promise = js.promise();
    assert!(matches!(promise.promise_state(), Some(PromiseState::Pending)));
    assert!(js.number(1.0).promise_state().is_none());

    js.global().set("hostPromise", &promise)?;
    js.eval("globalThis.seen = []; hostPromise.then(v => seen.push(v))")?;
    promise.resolve("resolved");
    js.run_microtasks();
    assert_eq!(js.eval("seen.join()")?.as_string().as_deref(), Some("resolved"));
    assert!(matches!(promise.promise_state(), Some(PromiseState::Fulfilled(v)) if v.as_string().as_deref() == Some("resolved")));

    let rejected = js.promise();
    rejected.reject(7);
    let error = js.wait(&rejected).unwrap_err();
    assert_eq!(error.value(&js).unwrap().as_number(), Some(7.0));

    assert_eq!(js.wait(&js.number(5.0))?.as_number(), Some(5.0));

    let delayed = js.eval("new Promise(resolve => setTimeout(() => resolve('later'), 10))")?;
    assert_eq!(js.wait(&delayed)?.as_string().as_deref(), Some("later"));

    let failing = js.eval("(async () => { await null; throw new Error('async failure') })()")?;
    assert_eq!(js.wait(&failing).unwrap_err().to_string(), "Error: async failure");

    js.eval(
        "globalThis.order = [];
         setTimeout(() => order.push('b'), 20);
         setTimeout(() => order.push('a'), 5);
         queueMicrotask(() => order.push('micro'));
         order.push('sync')",
    )?;
    js.run_loop();
    assert_eq!(js.eval("order.join()")?.as_string().as_deref(), Some("sync,micro,a,b"));

    js.eval("globalThis.polled = false; setTimeout(() => { polled = true }, 5)")?;
    while js.poll() {}
    assert!(js.eval("polled")?.truthy());
    Ok(())
}

#[test]
fn modules() -> Result<()> {
    let js = Isolate::new()?;

    let counter = js.eval_module(
        "embed/counter.mjs",
        "let count = 0; export function increment() { return ++count } export const label = 'module';",
    )?;
    assert_eq!(counter.get("label")?.as_string().as_deref(), Some("module"));
    for _ in 0..3 {
        counter.call_method("increment", &[])?;
    }
    assert_eq!(counter.call_method("increment", &[])?.as_number(), Some(4.0));

    let traced = js.eval_module("embed/traced.mjs", "export function trace() {\n  return new Error('here').stack\n}")?;
    let stack = traced.call_method("trace", &[])?.as_string().unwrap();
    assert!(stack.contains("at trace (embed/traced.mjs:2:"), "{stack}");

    assert!(js.eval_module("embed/broken.mjs", "export const = 1").is_err());
    assert!(js.eval_module("bad\0name.mjs", "export {}").is_err());

    js.register_module("host:library", "export const answer = 42; export default 'host library';")?;
    assert!(js.register_module("host:library", "export {}").is_err());

    let consumer = js.eval_module(
        "embed/consumer.mjs",
        "import text, { answer } from 'host:library'; export const seen = text + ':' + answer;",
    )?;
    assert_eq!(consumer.get("seen")?.as_string().as_deref(), Some("host library:42"));

    assert!(js.import("node:path")?.get("join")?.is_function());
    assert!(js.import("host:missing").is_err());
    Ok(())
}

struct Sandbox {
    loads: Rc<Cell<u32>>,
}

impl ModuleLoader for Sandbox {
    fn resolve<'js>(&self, js: &'js Isolate, specifier: &str, referrer: &str) -> Result<Option<Value<'js>>> {
        assert!(referrer.starts_with("sandbox/"), "{referrer}");
        match specifier {
            "./math" => Ok(Some(js.string("app:math"))),
            "host:config" => Ok(Some(js.string("app:config"))),
            "host:denied" => Err(Error::new("denied by host")),
            _ => Ok(None),
        }
    }

    fn load<'js>(&self, js: &'js Isolate, key: &str) -> Result<Value<'js>> {
        self.loads.set(self.loads.get() + 1);
        match key {
            "app:math" => Ok(js.string("export const square = x => x * x;")),
            "app:config" => {
                let config = js.object();
                config.set("limit", 3)?;
                Ok(config)
            }
            _ => Err(Error::new(format!("unknown key {key}"))),
        }
    }
}

#[test]
fn web_isolate_has_web_globals_in_every_realm() -> Result<()> {
    let probe = "[typeof ReadableStream, typeof URL, typeof crypto.subtle, typeof process].join()";

    let js = Isolate::web()?;
    assert_eq!(js.eval(probe)?.as_string().as_deref(), Some("function,function,object,undefined"));
    assert!(js.eval_module("sandbox/untrusted.mjs", "import fs from 'node:fs';").is_err());

    let run = js.import("node:vm")?.get("runInNewContext")?;
    let inner = run.call(None, &[&js.string(probe)])?;
    assert_eq!(inner.as_string().as_deref(), Some("function,function,object,undefined"));

    let shared = "ReadableStream.prototype === globalThis.outer";
    let sandbox = js.eval("({ outer: ReadableStream.prototype })")?;
    assert_eq!(run.call(None, &[&js.string(shared), &sandbox])?.as_bool(), Some(false));

    let bare = Isolate::bare()?;
    assert_eq!(bare.eval("typeof ReadableStream")?.as_string().as_deref(), Some("undefined"));
    Ok(())
}

#[test]
fn bare_isolate_with_loader() -> Result<()> {
    let loads = Rc::new(Cell::new(0));

    {
        let js = Isolate::bare()?;
        assert_eq!(js.eval("typeof process")?.as_string().as_deref(), Some("undefined"));
        assert!(js.eval_module("sandbox/untrusted.mjs", "import fs from 'node:fs';").is_err());

        js.set_module_loader(Sandbox { loads: loads.clone() });

        let main = js.eval_module(
            "sandbox/main.mjs",
            "import { square } from './math'; import config from 'host:config'; export const area = square(config.limit);",
        )?;
        assert_eq!(main.get("area")?.as_number(), Some(9.0));
        assert_eq!(loads.get(), 2);

        let denied = js.eval_module("sandbox/denied.mjs", "import 'host:denied';").unwrap_err();
        assert_eq!(denied.to_string(), "Error: denied by host");
        assert!(js.eval_module("sandbox/missing.mjs", "import 'node:fs';").is_err());
    }

    assert_eq!(Rc::strong_count(&loads), 1);
    Ok(())
}

#[test]
fn uncaught_handler() -> Result<()> {
    if std::env::var_os("ANT_TEST_UNCAUGHT_CHILD").is_none() {
        let output = std::process::Command::new(std::env::current_exe().unwrap())
            .args(["--exact", "uncaught_handler"])
            .env("ANT_TEST_UNCAUGHT_CHILD", "1")
            .output()
            .unwrap();
        let stderr = String::from_utf8_lossy(&output.stderr);
        assert!(output.status.success(), "{}\n{stderr}", String::from_utf8_lossy(&output.stdout));
        assert!(stderr.contains("Error: expected on stderr"), "{stderr}");
        return Ok(());
    }

    let seen = Rc::new(RefCell::new(Vec::new()));

    {
        let js = Isolate::new()?;
        let log = seen.clone();
        js.set_uncaught_handler(move |js, promise, reason| {
            let message = reason.get("message").ok().and_then(|message| message.as_string());
            assert_eq!(js.eval("20 + 1").unwrap().as_number(), Some(21.0));
            log.borrow_mut().push((promise.is_some_and(|promise| promise.is_promise()), message));
        });

        js.eval("Promise.reject(new Error('oopsie')); 0")?;
        js.run_loop();
        assert_eq!(*seen.borrow(), [(true, Some(String::from("oopsie")))]);

        js.eval("Promise.reject(new Error('caught')).catch(() => {}); 0")?;
        js.run_loop();
        assert_eq!(seen.borrow().len(), 1);

        js.eval("setTimeout(() => { throw new Error('later') }, 0); 0")?;
        js.run_loop();
        assert_eq!(seen.borrow().len(), 2);
        assert_eq!(seen.borrow()[1], (false, Some(String::from("later"))));

        js.clear_uncaught_handler();
        assert_eq!(Rc::strong_count(&seen), 1);

        js.eval("Promise.reject(new Error('expected on stderr')); 0")?;
        js.run_loop();
        assert_eq!(seen.borrow().len(), 2);
        assert_eq!(js.eval("4 + 4")?.as_number(), Some(8.0));

        js.set_uncaught_handler(|_, _, _| panic!("handler panicked"));
        js.eval("Promise.reject(new Error('panics')); 0")?;
        js.run_loop();
        assert_eq!(js.eval("1 + 1")?.as_number(), Some(2.0));
    }

    Ok(())
}

struct Tracked {
    label: &'static str,
    dropped: Rc<Cell<u32>>,
}

impl Drop for Tracked {
    fn drop(&mut self) {
        self.dropped.set(self.dropped.get() + 1);
    }
}

#[test]
fn externals() -> Result<()> {
    let dropped = Rc::new(Cell::new(0));

    {
        let js = Isolate::new()?;
        let external = js.external(Tracked { label: "wrapped", dropped: dropped.clone() });

        assert_eq!(external.external::<Tracked>().unwrap().label, "wrapped");
        assert!(external.external::<String>().is_none());
        assert!(js.object().external::<Tracked>().is_none());
        assert!(js.number(1.0).external::<Tracked>().is_none());

        js.global().set("wrapped", &external)?;
        js.global().set(
            "labelOf",
            js.function("labelOf", 1, |call| match call.arg(0).external::<Tracked>() {
                Some(tracked) => Ok(call.isolate().string(tracked.label)),
                None => Err(Error::type_error("not a Tracked")),
            }),
        )?;

        assert_eq!(js.eval("labelOf(wrapped)")?.as_string().as_deref(), Some("wrapped"));
        assert!(js.eval("labelOf({})").is_err());
        assert_eq!(dropped.get(), 0);
    }

    assert_eq!(dropped.get(), 1);
    Ok(())
}

#[test]
#[should_panic(expected = "value belongs to another isolate")]
fn values_do_not_cross_isolates() {
    let first = Isolate::new().unwrap();
    let second = Isolate::new().unwrap();
    let foreign = second.object();
    let _ = first.object().set("foreign", &foreign);
}

#[test]
fn isolates_run_on_their_own_threads() {
    let workers: Vec<_> = (0..4)
        .map(|worker| {
            std::thread::spawn(move || {
                let js = Isolate::new().unwrap();
                js.global().set("worker", worker).unwrap();
                let total = js.eval("let t = 0; for (let i = 0; i < 100000; i++) t += i % (worker + 2); t").unwrap();
                let expected: f64 = (0..100000).map(|i| (i % (worker + 2)) as f64).sum();
                assert_eq!(total.as_number(), Some(expected));
            })
        })
        .collect();

    for worker in workers {
        worker.join().unwrap();
    }
}

#[test]
fn interrupt_stops_a_running_script() -> Result<()> {
    let js = Isolate::interruptible()?;

    let error = interrupted(&js, "while (true) {}");
    assert!(error.is_interrupt());
    assert!(!error.is_heap_limit());
    assert!(error.is_thrown());
    assert!(error.message().contains("Script execution interrupted"), "{error}");
    assert!(error.value(&js).unwrap().is_interrupt());
    assert_eq!(js.eval("1 + 1")?.as_number(), Some(2.0));

    let caught = "for (;;) { try { for (;;) {} } catch {} finally { globalThis.ranFinally = true } }";
    assert!(interrupted(&js, caught).is_interrupt());
    assert!(interrupted(&js, "function step(i) { return i + 1 } let total = 0; for (;;) total = step(total);")
        .is_interrupt());
    assert_eq!(js.eval("[1, 2, 3].length")?.as_number(), Some(3.0));

    let plain = js.eval("throw new Error('plain')").unwrap_err();
    assert!(!plain.is_interrupt());
    assert!(!js.eval("new Error('plain')")?.is_interrupt());
    assert!(!Error::new("host").is_interrupt());
    Ok(())
}

#[test]
fn interrupt_passes_through_host_functions() -> Result<()> {
    let js = Isolate::interruptible()?;
    let inner = Rc::new(Cell::new(false));
    let seen = inner.clone();

    js.global().set(
        "spin",
        js.function("spin", 0, move |call| {
            let error = call.isolate().eval("for (;;) {}").unwrap_err();
            seen.set(error.is_interrupt());
            Ok(call.isolate().number(1.0))
        }),
    )?;

    assert!(interrupted(&js, "spin(); globalThis.afterSpin = true").is_interrupt());
    assert!(inner.get());
    assert!(js.eval("globalThis.afterSpin")?.is_undefined());

    js.global().set("rethrow", js.function("rethrow", 0, |call| call.isolate().eval("for (;;) {}")))?;
    assert!(interrupted(&js, "try { rethrow() } catch {} globalThis.afterRethrow = true").is_interrupt());
    assert!(js.eval("globalThis.afterRethrow")?.is_undefined());

    js.eval("Promise.resolve().then(() => { for (;;) {} }); 0")?;
    let watchdog = interrupt_later(js.interrupt_handle());
    js.run_microtasks();
    assert!(watchdog.join().unwrap());
    assert_eq!(js.eval("2 + 2")?.as_number(), Some(4.0));
    Ok(())
}

#[test]
fn pending_interrupt_stops_the_next_script_unless_cleared() -> Result<()> {
    let js = Isolate::interruptible()?;
    let handle = js.interrupt_handle();

    assert!(handle.interrupt());
    assert!(js.eval("for (;;) {}").unwrap_err().is_interrupt());
    assert_eq!(js.eval("1 + 2")?.as_number(), Some(3.0));

    assert!(handle.interrupt());
    js.clear_interrupt();
    assert_eq!(js.eval("let n = 0; for (let i = 0; i < 1000; i++) n += i; n")?.as_number(), Some(499500.0));
    Ok(())
}

#[test]
fn interrupt_is_ignored_without_the_option() -> Result<()> {
    let js = Isolate::new()?;
    let handle = js.interrupt_handle();

    assert!(handle.interrupt());
    assert_eq!(js.eval("let n = 0; for (let i = 0; i < 10; i++) n += i; n")?.as_number(), Some(45.0));
    js.clear_interrupt();
    Ok(())
}

#[test]
fn bare_isolates_can_be_interruptible() -> Result<()> {
    let js = Isolate::with_options(Options { bare: true, interruptible: true, ..Options::default() })?;

    assert_eq!(js.eval("typeof process")?.as_string().as_deref(), Some("undefined"));
    assert!(interrupted(&js, "for (;;) {}").is_interrupt());
    assert_eq!(js.eval("6 * 7")?.as_number(), Some(42.0));
    Ok(())
}

#[test]
fn heap_limit_stops_a_script_that_outgrows_it() -> Result<()> {
    let js = Isolate::with_options(Options { heap_limit: 64 << 20, ..Options::default() })?;

    let error = js.eval("(() => { const keep = []; for (;;) keep.push(new Array(1024).fill(0)) })()").unwrap_err();
    assert!(error.is_interrupt());
    assert!(error.is_heap_limit());
    let thrown = error.value(&js).unwrap();
    assert!(thrown.is_heap_limit());
    assert_eq!(thrown.get("code")?.as_string().as_deref(), Some("ERR_HEAP_LIMIT_EXCEEDED"));
    assert_eq!(js.eval("1 + 1")?.as_number(), Some(2.0));

    let caught =
        "(() => { const keep = []; try { for (;;) keep.push([keep.length]) } catch { globalThis.caught = true } })()";
    assert!(js.eval(caught).unwrap_err().is_heap_limit());
    assert!(js.eval("globalThis.caught")?.is_undefined());
    assert_eq!(js.eval("1 + 1")?.as_number(), Some(2.0));

    assert!(!js.eval("throw new Error('plain')").unwrap_err().is_heap_limit());
    assert!(!Error::new("host").is_heap_limit());
    js.global().set("terminated", &thrown)?;
    js.eval("globalThis.reads = 0; Object.defineProperty(terminated, 'code', { get() { reads++; throw 0 } })")?;
    let saved = Error::throw(&thrown);
    assert!(saved.is_interrupt());
    assert!(!saved.is_heap_limit());
    assert_eq!(js.eval("reads")?.as_number(), Some(0.0));
    Ok(())
}

#[test]
fn interrupt_handle_is_inert_after_the_isolate_is_gone() -> Result<()> {
    let js = Isolate::interruptible()?;
    let handle = js.interrupt_handle();
    let copy = handle.clone();
    assert!(handle.is_alive());

    fn thread_safe<T: Send + Sync + Clone + 'static>(_: &T) {}
    thread_safe(&handle);

    let (ready, start) = std::sync::mpsc::channel::<()>();
    let hammer = thread::spawn(move || {
        start.recv().unwrap();
        let mut delivered = 0u32;
        while copy.interrupt() {
            delivered += 1;
        }
        delivered
    });

    ready.send(()).unwrap();
    thread::sleep(Duration::from_millis(10));
    drop(js);
    hammer.join().unwrap();

    assert!(!handle.is_alive());
    assert!(!handle.interrupt());

    let next = Isolate::interruptible()?;
    assert!(!handle.interrupt());
    assert_eq!(next.eval("let n = 0; for (let i = 0; i < 10; i++) n += i; n")?.as_number(), Some(45.0));
    Ok(())
}

#[test]
fn exception_diagnostics_do_not_execute_user_code() -> Result<()> {
    let js = Isolate::bare()?;
    js.eval(
        "globalThis.reads = 0; globalThis.poison = {\n\
         toString() { reads++; throw new Error('coercion'); },\n\
         get stack() { reads++; throw new Error('stack getter'); },\n\
         get message() { reads++; throw new Error('message getter'); },\n\
         get name() { reads++; throw new Error('name getter'); }\n\
         };",
    )?;
    let error = js.eval("throw poison").unwrap_err();
    assert!(error.value(&js).unwrap().strict_equals(&js.global().get("poison")?));
    assert_eq!(js.eval("reads")?.as_number(), Some(0.0));
    assert_eq!(js.eval("6 * 7")?.as_number(), Some(42.0));

    let proxy = js.eval("throw new Proxy({}, { get() { reads++; throw 0 }, getPrototypeOf() { reads++; throw 0 } })").unwrap_err();
    assert_eq!(proxy.message(), "uncaught exception");
    assert_eq!(js.eval("reads")?.as_number(), Some(0.0));
    Ok(())
}

#[test]
fn structured_frames_survive_stack_overrides_gc_and_isolate_destruction() -> Result<()> {
    let error = {
        let js = Isolate::bare()?;
        let module = js.eval_module(
            "embed/a:b(c)-λ.mjs",
            "export function inner() {\n  const error = new RangeError('broken');\n  error.stack = 'forged';\n  throw error;\n}\nexport function outer() { const value = inner(); return value + 1; }",
        )?;
        let error = module.call_method("outer", &[]).unwrap_err();
        assert_eq!(error.message(), "RangeError: broken");
        assert_eq!(error.frames()[0].function_name, "inner");
        assert_eq!(error.frames()[0].file_name, "embed/a:b(c)-λ.mjs");
        assert_eq!(error.frames()[0].line, 2);
        assert_eq!(error.frames()[1].function_name, "outer");
        let original_frames = error.frames().to_vec();
        let other = js.eval("(function different() { throw 17 })()").unwrap_err();
        js.collect_garbage();
        assert_eq!(error.frames(), original_frames);
        assert_eq!(error.value(&js).unwrap().get("stack")?.as_string().as_deref(), Some("forged"));
        assert_eq!(other.value(&js).unwrap().as_number(), Some(17.0));
        assert!(!error.diagnostics_truncated());
        error
    };
    assert_eq!(error.frames()[0].function_name, "inner");
    assert_eq!(error.message(), "RangeError: broken");
    Ok(())
}

#[test]
fn primitive_and_syntax_frames_use_saved_utf16_coordinates() -> Result<()> {
    let js = Isolate::bare()?;
    let module = js.eval_module("embed/unicode.mjs", "export function fail() {\n  '😀'; missingName();\n}")?;
    let error = module.call_method("fail", &[]).unwrap_err();
    let frame = &error.frames()[0];
    assert_eq!((&*frame.function_name, &*frame.file_name, frame.line, frame.column), ("fail", "embed/unicode.mjs", 2, 9));

    let primitive = js.eval("(function primitiveThrow() { throw undefined })()").unwrap_err();
    assert!(primitive.value(&js).unwrap().is_undefined());
    assert_eq!(primitive.frames()[0].function_name, "primitiveThrow");
    let hot = js.eval_module(
        "embed/hot.mjs",
        "export function heated(fail) { if (fail) throw 'heated'; return 1; }\nfor (let i = 0; i < 10000; i++) heated(false);",
    )?;
    let heated = hot.call_method("heated", &[&js.boolean(true)]).unwrap_err();
    assert_eq!(heated.message(), "heated");
    assert_eq!(heated.frames()[0].function_name, "heated");
    assert_eq!(heated.frames()[0].file_name, "embed/hot.mjs");
    let constructor = js.eval("(function BrokenConstructor() { throw new Error('constructor') })")?;
    let constructed = constructor.construct(&[]).unwrap_err();
    assert_eq!(constructed.frames()[0].function_name, "BrokenConstructor");
    assert!(constructed.frames()[0].is_constructor);
    let syntax = js.eval_module("embed/syntax.mjs", "export const x = ;").unwrap_err();
    assert_eq!(syntax.frames()[0].file_name, "embed/syntax.mjs");
    assert_eq!(syntax.frames()[0].line, 1);
    assert!(syntax.frames()[0].column > 1);
    Ok(())
}

#[test]
fn rethrows_and_promise_rejections_preserve_diagnostics() -> Result<()> {
    let js = Isolate::bare()?;
    let callback = js.function("forward", 0, |call| call.isolate().eval("(function original() { throw 'host' })()"));
    js.global().set("forward", callback)?;
    let error = js.eval("forward()").unwrap_err();
    assert_eq!(error.frames()[0].function_name, "original");
    assert_eq!(error.value(&js).unwrap().as_string().as_deref(), Some("host"));

    for (source, function, reason) in [
        ("new Promise(function executor() { throw 'executor' })", "executor", "executor"),
        ("Promise.resolve().then(function reaction() { throw 'reaction' })", "reaction", "reaction"),
        ("Promise.resolve({ then: function thenable() { throw 'thenable' } })", "thenable", "thenable"),
        ("(async function immediate() { throw 'immediate' })()", "immediate", "immediate"),
        ("(async function resumed() { await null; throw 'resumed' })()", "resumed", "resumed"),
    ] {
        let promise = js.eval(source)?;
        let error = js.wait(&promise).unwrap_err();
        assert_eq!(error.message(), reason, "{source}");
        assert_eq!(error.frames().first().map(|frame| frame.function_name.as_str()), Some(function), "{source}");
        assert!(matches!(promise.promise_state(), Some(PromiseState::Rejected(value)) if value.as_string().as_deref() == Some(reason)));
        js.collect_garbage();
        assert_eq!(promise.rejection_error().unwrap().frames(), error.frames());
    }
    let ordinary = js.eval("Promise.reject(undefined)")?;
    assert!(js.wait(&ordinary).unwrap_err().frames().is_empty());
    assert!(ordinary.rejection_error().unwrap().value(&js).unwrap().is_undefined());
    assert!(js.promise().rejection_error().is_none());
    assert!(js.number(1.0).rejection_error().is_none());
    assert_eq!(js.wait(&js.eval("new Promise(resolve => { resolve(23); throw 91 })")?)?.as_number(), Some(23.0));
    Ok(())
}

#[test]
fn diagnostics_are_bounded() -> Result<()> {
    let js = Isolate::bare()?;
    let deep = js.eval("Error.stackTraceLimit = 200; (function recurse(n) { if (n) { recurse(n - 1); } else throw new Error('deep'); })(150)").unwrap_err();
    assert_eq!(deep.frames().len(), 128);
    assert!(deep.diagnostics_truncated());
    let huge = js.eval("throw new Error('x'.repeat(100000))").unwrap_err();
    assert!(huge.message().len() <= 65536);
    assert!(huge.diagnostics_truncated());
    assert_eq!(huge.value(&js).unwrap().get("message")?.as_string().unwrap().len(), 100000);
    Ok(())
}
