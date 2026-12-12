use std::cell::Cell;
use std::rc::Rc;
use std::thread;
use std::time::Duration;
use rusty_ant::{Error, Isolate, ModuleLoader, Result, Value};

fn header(number: u32, title: &str) {
    println!("\n════════════════════════════════════════════════════════════");
    println!("  Example {number}: {title}");
    println!("────────────────────────────────────────────────────────────\n");
}

fn basic_eval() -> Result<()> {
    header(1, "Basic Evaluation");
    let js = Isolate::new()?;

    let result = js.eval("1 + 2 * 3")?;
    println!("  Result: {result}");
    println!("  Engine: {}", Isolate::version());
    Ok(())
}

fn host_functions() -> Result<()> {
    header(2, "Rust Functions");
    let js = Isolate::new()?;
    let global = js.global();

    global.set(
        "add",
        js.function("add", 2, |call| {
            let (a, b) = (call.arg(0).as_number(), call.arg(1).as_number());
            match (a, b) {
                (Some(a), Some(b)) => Ok(call.isolate().number(a + b)),
                _ => Err(Error::type_error("add() expects two numbers")),
            }
        }),
    )?;

    global.set(
        "greet",
        js.function("greet", 1, |call| {
            let name = call.arg(0).as_string().ok_or_else(|| Error::type_error("greet() expects a string"))?;
            Ok(call.isolate().string(&format!("Hello, {name}!")))
        }),
    )?;

    let calls = Rc::new(Cell::new(0u32));
    let counter = calls.clone();
    global.set(
        "createPoint",
        js.function("createPoint", 2, move |call| {
            counter.set(counter.get() + 1);
            let point = call.isolate().object();
            point.set("x", call.arg(0))?;
            point.set("y", call.arg(1))?;
            Ok(point)
        }),
    )?;

    println!("  add(10, 32) = {}", js.eval("add(10, 32)")?);
    println!("  greet('World') = {}", js.eval("greet('World')")?);
    println!("  distance² = {}", js.eval("let p = createPoint(3, 4); p.x * p.x + p.y * p.y")?);
    println!("  createPoint was called {} time(s)", calls.get());
    Ok(())
}

fn objects_and_arrays() -> Result<()> {
    header(3, "Objects and Arrays");
    let js = Isolate::new()?;
    let global = js.global();

    let config = js.object();
    config.set("debug", true)?;
    config.set("version", 1.0)?;
    config.set("name", "MyApp")?;
    global.set("config", &config)?;

    let numbers = js.array();
    for n in [10, 20, 30] {
        numbers.push(n);
    }
    global.set("numbers", &numbers)?;

    let summary = js.eval("config.name + ' v' + config.version + ' - sum: ' + numbers.reduce((a, b) => a + b, 0)")?;
    println!("  Result: {summary}");
    println!("  config keys: {:?}", config.keys()?);
    println!("  numbers[1]: {}", numbers.get_index(1)?);
    Ok(())
}

fn error_handling() -> Result<()> {
    header(4, "Error Handling");
    let js = Isolate::new()?;

    for source in ["let x = {", "undefinedVariable + 1", "throw { code: 42 }", "null.property"] {
        match js.eval(source) {
            Ok(value) => println!("  unexpected success: {value}"),
            Err(error) => println!("  {source:<24} -> {error}"),
        }
    }

    let error = js.eval("throw new RangeError('too far')").unwrap_err();
    let thrown = error.value(&js).expect("thrown value");
    println!("  thrown name: {}, message: {}", thrown.get("name")?, thrown.get("message")?);
    Ok(())
}

fn call_js_from_rust() -> Result<()> {
    header(5, "Calling JS from Rust");
    let js = Isolate::new()?;

    let module = js.eval_module(
        "embed/call.mjs",
        "export function multiply(a, b) { return a * b }
         export function formatName(first, last) { return last + ', ' + first }
         export class Counter { count = 0; increment() { return ++this.count } }",
    )?;

    let product = module.get("multiply")?.call(None, &[&js.number(6.0), &js.number(7.0)])?;
    println!("  multiply(6, 7) = {product}");

    let name = module.call_method("formatName", &[&js.string("John"), &js.string("Doe")])?;
    println!("  formatName('John', 'Doe') = {name}");

    let counter = module.get("Counter")?.construct(&[])?;
    for _ in 0..3 {
        counter.call_method("increment", &[])?;
    }
    println!("  counter.count = {}", counter.get("count")?);
    Ok(())
}

fn rooted_values() -> Result<()> {
    header(6, "Values Survive Garbage Collection");
    let js = Isolate::new()?;

    let mut kept: Vec<Value> = Vec::new();
    for index in 0..1000 {
        kept.push(js.eval(&format!("({{ index: {index}, label: 'item-' + {index} }})"))?);
    }

    js.eval("for (let i = 0; i < 200000; i++) ({ junk: [i, 'x' + i] })")?;
    js.collect_garbage();

    println!("  kept {} objects, last label: {}", kept.len(), kept[999].get("label")?);
    Ok(())
}

fn async_and_event_loop() -> Result<()> {
    header(7, "Async & Event Loop");
    let js = Isolate::new()?;

    let module = js.eval_module(
        "embed/async.mjs",
        "export const results = [];
         setTimeout(() => results.push('timer 1 (50ms)'), 50);
         setTimeout(() => results.push('timer 2 (10ms)'), 10);
         Promise.resolve('promise 1').then(v => results.push(v));
         queueMicrotask(() => results.push('microtask'));
         results.push('sync');
         export const later = () => new Promise(resolve => setTimeout(() => resolve('awaited'), 5));",
    )?;

    let awaited = js.wait(&module.call_method("later", &[])?)?;
    println!("  wait(): {awaited}");

    js.run_loop();
    println!("  Execution order:");
    for (index, item) in module.get("results")?.to_vec()?.iter().enumerate() {
        println!("    {}. {item}", index + 1);
    }

    let promise = js.promise();
    js.global().set("hostPromise", &promise)?;
    js.eval("hostPromise.then(v => console.log('  host promise resolved with', v))")?;
    promise.resolve("a value from Rust");
    js.run_microtasks();
    Ok(())
}

struct Sandbox;

impl ModuleLoader for Sandbox {
    fn resolve<'js>(&self, js: &'js Isolate, specifier: &str, referrer: &str) -> Result<Option<Value<'js>>> {
        println!("  resolve: '{specifier}' from {referrer}");
        Ok(match specifier {
            "./math" => Some(js.string("app:math")),
            "node:fs" => Some(js.string("app:fs")),
            "host:config" => Some(js.string("app:config")),
            _ => None,
        })
    }

    fn load<'js>(&self, js: &'js Isolate, key: &str) -> Result<Value<'js>> {
        println!("  load:    {key}");
        match key {
            "app:math" => Ok(js.string("export const square = x => x * x;")),
            "app:fs" => Ok(js.string(
                "export function readFileSync() { throw new Error('no filesystem in the sandbox') }",
            )),
            "app:config" => {
                let config = js.object();
                config.set("tenant", "acme")?;
                config.set("limit", 3)?;
                Ok(config)
            }
            _ => Err(Error::new(format!("Cannot load '{key}'"))),
        }
    }
}

fn sandboxed_modules() -> Result<()> {
    header(8, "Sandboxed Modules");
    let js = Isolate::bare()?;

    let denied = js.eval_module(
        "sandbox/untrusted.mjs",
        "import fs from 'node:fs'; export const leaked = fs.readFileSync('/etc/passwd', 'utf8');",
    );
    println!("  No loader:   {}\n", denied.unwrap_err());

    js.set_module_loader(Sandbox);

    let module = js.eval_module(
        "sandbox/main.mjs",
        "import { square } from './math';
         import config from 'host:config';
         import { readFileSync } from 'node:fs';
         export const area = square(config.limit);
         export const tenant = config.tenant;
         export let fsError;
         try { readFileSync('/etc/passwd') } catch (e) { fsError = e.message }",
    )?;

    println!("\n  area:        {}", module.get("area")?);
    println!("  tenant:      {}", module.get("tenant")?);
    println!("  node:fs:     {}", module.get("fsError")?);
    Ok(())
}

fn stopping_a_script() -> Result<()> {
    header(9, "Stopping a Script");
    let js = Isolate::interruptible()?;
    let handle = js.interrupt_handle();

    js.clear_interrupt();
    let watchdog = thread::spawn(move || {
        thread::sleep(Duration::from_millis(50));
        handle.interrupt()
    });

    let error = js.eval("globalThis.spins = 0; for (;;) spins++").unwrap_err();
    watchdog.join().unwrap();

    println!("  Stopped:     {error}");
    println!("  Interrupt:   {}", error.is_interrupt());
    println!("  Still alive: {}", js.eval("spins > 0")?);
    Ok(())
}

fn main() -> Result<()> {
    basic_eval()?;
    host_functions()?;
    objects_and_arrays()?;
    error_handling()?;
    call_js_from_rust()?;
    rooted_values()?;
    async_and_event_loop()?;
    sandboxed_modules()?;
    stopping_a_script()?;
    Ok(())
}
