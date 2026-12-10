using Ant;

static void Header(int number, string title)
{
    Console.WriteLine();
    Console.WriteLine("════════════════════════════════════════════════════════════");
    Console.WriteLine($"  Example {number}: {title}");
    Console.WriteLine("────────────────────────────────────────────────────────────");
    Console.WriteLine();
}

static void Expect(bool condition, string what)
{
    if (!condition) throw new InvalidOperationException($"unexpected result: {what}");
}

static void BasicEval()
{
    Header(1, "Basic Evaluation");
    using Isolate js = new();

    Value result = js.Eval("1 + 2 * 3");
    Console.WriteLine($"  Result: {result}");
    Console.WriteLine($"  Engine: {Isolate.Version}");
    Console.WriteLine($"  Library: {AntLibrary.Path}");
    Expect(result.AsNumber() == 7, "1 + 2 * 3");
}

static void HostFunctions()
{
    Header(2, "C# Functions");
    using Isolate js = new();
    Value global = js.Global;

    global["add"] = js.Function("add", 2, call =>
    {
        if (call[0].AsNumber() is double a && call[1].AsNumber() is double b) return call.Isolate.Number(a + b);
        throw JsException.TypeError("add() expects two numbers");
    });

    global["greet"] = js.Function("greet", 1, call =>
    {
        string name = call[0].AsString() ?? throw JsException.TypeError("greet() expects a string");
        return call.Isolate.String($"Hello, {name}!");
    });

    int calls = 0;
    global["createPoint"] = js.Function("createPoint", 2, call =>
    {
        calls++;
        Value point = call.Isolate.Object();
        point["x"] = call[0];
        point["y"] = call[1];
        return point;
    });

    Value sum = js.Eval("add(10, 32)");
    Value greeting = js.Eval("greet('World')");
    Value distance = js.Eval("let p = createPoint(3, 4); p.x * p.x + p.y * p.y");
    Value rejected = js.Eval("try { add('a') } catch (e) { e.constructor.name + ': ' + e.message }");

    Console.WriteLine($"  add(10, 32) = {sum}");
    Console.WriteLine($"  greet('World') = {greeting}");
    Console.WriteLine($"  distance² = {distance}");
    Console.WriteLine($"  add('a') -> {rejected}");
    Console.WriteLine($"  createPoint was called {calls} time(s)");

    Expect(sum.AsNumber() == 42, "add");
    Expect(greeting.AsString() == "Hello, World!", "greet");
    Expect(distance.AsNumber() == 25 && calls == 1, "createPoint");
    Expect(rejected.AsString() == "TypeError: add() expects two numbers", "add error");
}

static void ObjectsAndArrays()
{
    Header(3, "Objects and Arrays");
    using Isolate js = new();
    Value global = js.Global;

    Value config = js.Object();
    config.Set("debug", true);
    config.Set("version", 1.0);
    config.Set("name", "MyApp");
    global["config"] = config;

    Value numbers = js.Array();
    foreach (int n in new[] { 10, 20, 30 }) numbers.Push(n);
    global["numbers"] = numbers;

    Value summary = js.Eval("config.name + ' v' + config.version + ' - sum: ' + numbers.reduce((a, b) => a + b, 0)");
    Console.WriteLine($"  Result: {summary}");
    Console.WriteLine($"  config keys: [{string.Join(", ", config.Keys())}]");
    Console.WriteLine($"  numbers[1]: {numbers[1]}");
    Console.WriteLine($"  inspect: {config.Inspect()}");

    Expect(summary.AsString() == "MyApp v1 - sum: 60", "summary");
    Expect(config.Keys().Length == 3 && numbers[1].AsNumber() == 20, "keys and index");
}

static void ErrorHandling()
{
    Header(4, "Error Handling");
    using Isolate js = new();

    foreach (string source in new[] { "let x = {", "undefinedVariable + 1", "throw { code: 42 }", "null.property" })
    {
        try
        {
            Value value = js.Eval(source);
            throw new InvalidOperationException($"unexpected success: {value}");
        }
        catch (JsException error)
        {
            Console.WriteLine($"  {source,-24} -> {error.Message}");
        }
    }

    try
    {
        js.Eval("throw new RangeError('too far')");
        throw new InvalidOperationException("unexpected success");
    }
    catch (JsException error)
    {
        Value thrown = error.Value ?? throw new InvalidOperationException("missing thrown value");
        Console.WriteLine($"  thrown name: {thrown["name"]}, message: {thrown["message"]}");
        Expect(thrown["name"].AsString() == "RangeError", "thrown name");
    }
}

static void CallJsFromHost()
{
    Header(5, "Calling JS from C#");
    using Isolate js = new();

    Value module = js.EvalModule(
        "embed/call.mjs",
        """
        export function multiply(a, b) { return a * b }
        export function formatName(first, last) { return last + ', ' + first }
        export class Counter { count = 0; increment() { return ++this.count } }
        """);

    Value product = module["multiply"].Call(js.Number(6), js.Number(7));
    Console.WriteLine($"  multiply(6, 7) = {product}");

    Value name = module.CallMethod("formatName", js.String("John"), js.String("Doe"));
    Console.WriteLine($"  formatName('John', 'Doe') = {name}");

    Value counter = module["Counter"].Construct();
    for (int round = 0; round < 3; round++) counter.CallMethod("increment");
    Console.WriteLine($"  counter.count = {counter["count"]}");

    Expect(product.AsNumber() == 42, "multiply");
    Expect(name.AsString() == "Doe, John", "formatName");
    Expect(counter["count"].AsNumber() == 3, "counter");
}

static void RootedValues()
{
    Header(6, "Values Survive Garbage Collection");
    using Isolate js = new();

    List<Value> kept = [];
    for (int index = 0; index < 1000; index++)
        kept.Add(js.Eval($"({{ index: {index}, label: 'item-' + {index} }})"));

    js.Eval("for (let i = 0; i < 200000; i++) ({ junk: [i, 'x' + i] })");
    js.CollectGarbage();

    Console.WriteLine($"  kept {kept.Count} objects, last label: {kept[999]["label"]}");
    for (int index = 0; index < kept.Count; index++)
        Expect(kept[index]["label"].AsString() == $"item-{index}", $"label {index}");
}

static void AsyncAndEventLoop()
{
    Header(7, "Async & Event Loop");
    using Isolate js = new();

    Value module = js.EvalModule(
        "embed/async.mjs",
        """
        export const results = [];
        setTimeout(() => results.push('timer 1 (50ms)'), 50);
        setTimeout(() => results.push('timer 2 (10ms)'), 10);
        Promise.resolve('promise 1').then(v => results.push(v));
        queueMicrotask(() => results.push('microtask'));
        results.push('sync');
        export const later = () => new Promise(resolve => setTimeout(() => resolve('awaited'), 5));
        """);

    Value awaited = js.Wait(module.CallMethod("later"));
    Console.WriteLine($"  Wait(): {awaited}");
    Expect(awaited.AsString() == "awaited", "wait");

    js.RunLoop();
    Console.WriteLine("  Execution order:");
    Value[] results = module["results"].ToArray();
    for (int index = 0; index < results.Length; index++) Console.WriteLine($"    {index + 1}. {results[index]}");
    Expect(
        string.Join("|", results.Select(item => item.ToString())) == "sync|promise 1|microtask|timer 2 (10ms)|timer 1 (50ms)",
        "execution order");

    Value promise = js.Promise();
    string? delivered = null;
    js.Global["hostPromise"] = promise;
    js.Global["deliver"] = js.Function("deliver", 1, call =>
    {
        delivered = call[0].AsString();
        return null;
    });

    js.Eval("hostPromise.then(deliver)");
    promise.Resolve(js.String("a value from C#"));
    js.RunMicrotasks();
    Console.WriteLine($"  host promise resolved with: {delivered}");
    Expect(delivered == "a value from C#" && promise.PromiseState == PromiseState.Fulfilled, "host promise");
}

static void SandboxedModules()
{
    Header(8, "Sandboxed Modules");
    using Isolate js = Isolate.CreateBare();

    try
    {
        js.EvalModule(
            "sandbox/untrusted.mjs",
            "import fs from 'node:fs'; export const leaked = fs.readFileSync('/etc/passwd', 'utf8');");
        throw new InvalidOperationException("the sandbox let node:fs through");
    }
    catch (JsException error)
    {
        Console.WriteLine($"  No loader:   {error.Message}");
        Console.WriteLine();
    }

    js.SetModuleLoader(new Sandbox());

    Value module = js.EvalModule(
        "sandbox/main.mjs",
        """
        import { square } from './math';
        import config from 'host:config';
        import { readFileSync } from 'node:fs';
        export const area = square(config.limit);
        export const tenant = config.tenant;
        export let fsError;
        try { readFileSync('/etc/passwd') } catch (e) { fsError = e.message }
        """);

    Console.WriteLine();
    Console.WriteLine($"  area:        {module["area"]}");
    Console.WriteLine($"  tenant:      {module["tenant"]}");
    Console.WriteLine($"  node:fs:     {module["fsError"]}");

    Expect(module["area"].AsNumber() == 9, "area");
    Expect(module["tenant"].AsString() == "acme", "tenant");
    Expect(module["fsError"].AsString() == "no filesystem in the sandbox", "fs shim");
}

static void StoppingAScript()
{
    Header(9, "Stopping a Script");
    using Isolate js = new(new IsolateOptions { Interruptible = true });

    try
    {
        js.Eval("try { for (;;) {} } catch { globalThis.swallowed = true }", TimeSpan.FromMilliseconds(50));
        throw new InvalidOperationException("the loop returned");
    }
    catch (JsException error)
    {
        Console.WriteLine($"  Timed out:   {error.Message} (interrupt: {error.IsInterrupt})");
        Expect(error.IsInterrupt, "timeout is an interrupt");
    }

    Value after = js.Eval("typeof swallowed + ', ' + (20 + 22)");
    Console.WriteLine($"  Afterwards:  {after}");
    Expect(after.AsString() == "undefined, 42", "usable after an interrupt");

    using CancellationTokenSource source = new(TimeSpan.FromMilliseconds(50));

    try
    {
        js.Eval("globalThis.spins = 0; for (;;) spins++", source.Token);
        throw new InvalidOperationException("the loop returned");
    }
    catch (JsException error)
    {
        Console.WriteLine($"  Cancelled:   stopped after {js.Eval("spins")} iterations");
        Expect(error.IsInterrupt, "cancellation is an interrupt");
    }
}

try
{
    BasicEval();
    HostFunctions();
    ObjectsAndArrays();
    ErrorHandling();
    CallJsFromHost();
    RootedValues();
    AsyncAndEventLoop();
    SandboxedModules();
    StoppingAScript();
    return 0;
}
catch (Exception error)
{
    Console.Error.WriteLine($"example failed: {error}");
    return 1;
}

internal sealed class Sandbox : IModuleLoader
{
    public Value? Resolve(Isolate isolate, string specifier, string referrer)
    {
        Console.WriteLine($"  resolve: '{specifier}' from {referrer}");

        return specifier switch
        {
            "./math" => isolate.String("app:math"),
            "node:fs" => isolate.String("app:fs"),
            "host:config" => isolate.String("app:config"),
            _ => null,
        };
    }

    public Value Load(Isolate isolate, string key)
    {
        Console.WriteLine($"  load:    {key}");

        switch (key)
        {
            case "app:math":
                return isolate.String("export const square = x => x * x;");
            case "app:fs":
                return isolate.String("export function readFileSync() { throw new Error('no filesystem in the sandbox') }");
            case "app:config":
                Value config = isolate.Object();
                config.Set("tenant", "acme");
                config.Set("limit", 3);
                return config;
            default:
                throw new JsException($"Cannot load '{key}'");
        }
    }
}
