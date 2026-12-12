using System.Diagnostics;
using System.Runtime.CompilerServices;

namespace Ant.Tests;

internal static class Tests
{
    private static void Churn(Isolate js)
    {
        for (int round = 0; round < 3; round++)
        {
            js.Eval("for (let i = 0; i < 20000; i++) ({ junk: [i, 'x' + i] })").Dispose();
            js.CollectGarbage();
        }
    }

    private static void CollectManaged()
    {
        for (int round = 0; round < 3; round++)
        {
            GC.Collect();
            GC.WaitForPendingFinalizers();
        }
    }

    public static void LibraryIsResolved()
    {
        string path = AntLibrary.Load();
        Check.True(File.Exists(path));
        Check.True(AntLibrary.IsLoaded);
        Check.Equal(path, AntLibrary.Path);
        Check.True(Isolate.Version.Length > 0);

        AntLibrary.Use(path);
        Check.Throws<InvalidOperationException>(() => AntLibrary.Use(path + ".other"));
    }

    public static void ValuesRoundTrip()
    {
        using Isolate js = new();

        Check.Equal(7.0, js.Eval("1 + 2 * 3").AsNumber());
        Check.Equal("ab", js.Eval("'a' + 'b'").AsString());
        Check.Equal(true, js.Eval("true").AsBoolean());
        Check.Equal(null, js.Eval("'x'").AsNumber());
        Check.Equal(null, js.Eval("1").AsString());
        Check.Equal(null, js.Eval("1").AsBoolean());

        Check.Equal(JsType.Undefined, js.Undefined.Type);
        Check.Equal(JsType.Null, js.Null.Type);
        Check.Equal(JsType.Boolean, js.Boolean(false).Type);
        Check.Equal(JsType.Number, js.Number(1.5).Type);
        Check.Equal(JsType.String, js.String("s").Type);
        Check.Equal(JsType.BigInt, js.Eval("10n").Type);
        Check.Equal(JsType.Symbol, js.Eval("Symbol()").Type);
        Check.Equal(JsType.Object, js.Eval("new Map()").Type);
        Check.Equal(JsType.Function, js.Eval("Math.max").Type);
        Check.True(js.Eval("[1]").IsArray);
        Check.False(js.Object().IsArray);
        Check.True(js.Eval("Promise.resolve()").IsPromise);
        Check.True(js.Eval("new TypeError('x')").IsError);
        Check.True(js.Null.IsNullish && js.Undefined.IsNullish && !js.Number(0).IsNullish);

        Value text = js.String("héllo \U0001f41c");
        Check.Equal("héllo \U0001f41c", text.AsString());
        Check.Equal(8.0, text["length"].AsNumber());
        Check.Equal("", js.String("").AsString());
        Check.Equal("a\0b", js.String("a\0b").AsString());

        string large = new('z', 100_000);
        Check.Equal(large, js.String(large).AsString());
        Check.Equal(100_000.0, js.Eval("'" + large + "'.length").AsNumber());

        Check.Equal(42.0, js.Eval("'42'").ToNumber());
        Check.Throws<JsException>(() => js.Eval("Symbol()").ToNumber());
        Check.Equal("1,2,3", js.Eval("[1, [2, 3]]").ToJsString());
        Check.Equal("custom", js.Eval("({ toString() { return 'custom' } })").ToString());
        Check.Throws<JsException>(() => js.Eval("({ toString() { throw new Error('no') } })").ToJsString());

        Check.True(js.String("same").StrictEquals(js.Eval("'sa' + 'me'")));
        Check.False(js.Number(1).StrictEquals(js.String("1")));
        Check.True(js.Number(3).StrictEquals(js.Eval("3")));
        Check.False(js.Number(double.NaN).StrictEquals(js.Number(double.NaN)));

        Check.True(js.Number(1).Truthy && js.String("x").Truthy && js.Object().Truthy);
        Check.False(js.Number(0).Truthy || js.String("").Truthy || js.Null.Truthy || js.Undefined.Truthy);
        Check.Equal(double.NegativeInfinity, js.Number(double.NegativeInfinity).AsNumber());
        Check.Equal(-0.5, js.Eval("-0.5").AsNumber());
    }

    public static void ObjectsAndArrays()
    {
        using Isolate js = new();
        Value target = js.Object();

        target.Set("name", "ant");
        target.Set("count", 3);
        target.Set("enabled", true);
        target["nested"] = js.Eval("({ deep: [1, 2, 3] })");

        Check.Equal("ant", target.Get("name").AsString());
        Check.Equal(true, target["enabled"].AsBoolean());
        Check.True(target.Get("missing").IsUndefined);
        Check.True(target.Has("count"));
        Check.True(target.Delete("count"));
        Check.False(target.Has("count"));
        Check.Sequence(["name", "enabled", "nested"], target.Keys());
        Check.Equal(3, target["nested"]["deep"].Length);

        Value symbol = js.Eval("Symbol.for('key')");
        Check.False(target.Has(symbol));
        target[symbol] = js.Number(9);
        Check.Equal(9.0, target[symbol].AsNumber());
        Check.True(target.Has(symbol));
        Check.True(target.Delete(symbol));
        Check.False(target.Has(symbol));
        Check.Throws<JsException>(() => js.Number(1).Has(symbol));

        Value computed = js.String("computed key");
        target.Set(computed, js.String("by value"));
        Check.Equal("by value", target.Get("computed key").AsString());
        Check.Equal("by value", target.Get(js.Eval("'computed' + ' key'")).AsString());

        Check.Equal("'quoted'", js.String("quoted").Inspect());
        Check.Equal("[ 1, 'two' ]", js.Eval("[1, 'two']").Inspect());
        Check.Equal("1,two", js.Eval("[1, 'two']").ToString());

        Value array = js.Array();
        for (int n = 0; n < 4; n++) array.Push(n * 10);
        array[5] = js.String("tail");
        Check.Equal(6, array.Length);
        Check.Equal(20.0, array[2].AsNumber());
        Check.True(array[4].IsUndefined);
        Check.Throws<ArgumentOutOfRangeException>(() => array.Get(-1));

        Value[] items = array.ToArray();
        Check.Equal(6, items.Length);
        Check.Equal("tail", items[5].AsString());

        js.Global["hostArray"] = array;
        Check.Equal(4.0, js.Eval("hostArray.filter(x => typeof x === 'number').length").AsNumber());
        Check.Equal(0, target.Length);

        Value built = js.Array(js.Number(1), js.String("two"), js.Boolean(true));
        Check.Equal("1,two,true", built.ToString());

        Value mixed = js.Array();
        mixed.Push("text");
        mixed.Push(false);
        mixed.Push(js.Null);
        Check.Equal("[\"text\",false,null]", js.Global["JSON"].CallMethod("stringify", mixed).AsString());
    }

    public static void ErrorsCarryTheThrownValue()
    {
        using Isolate js = new();

        JsException syntax = Check.Throws<JsException>(() => js.Eval("let x = {"));
        Check.True(syntax.Message.StartsWith("SyntaxError", StringComparison.Ordinal));
        Check.True(syntax.Value is not null && syntax.Value.IsError);
        Check.Equal("SyntaxError", syntax.Value!["name"].AsString());

        JsException primitive = Check.Throws<JsException>(() => js.Eval("throw 42"));
        Check.Equal("42", primitive.Message);
        Check.Equal(42.0, primitive.Value!.AsNumber());

        Value marker = js.Eval("globalThis.marker = { tag: 'original' }");
        JsException thrown = Check.Throws<JsException>(() => js.Eval("throw marker"));
        Check.True(thrown.Value!.StrictEquals(marker));

        Value getter = js.Eval("({ get boom() { throw new RangeError('getter failed') } })");
        Check.Equal("RangeError: getter failed", Check.Throws<JsException>(() => getter.Get("boom")).Message);

        Value setter = js.Eval("({ set boom(v) { throw new Error('setter failed') } })");
        Check.Equal("Error: setter failed", Check.Throws<JsException>(() => setter.Set("boom", 1)).Message);

        Check.Equal(
            "TypeError: Cannot read properties of null",
            Check.Throws<JsException>(() => js.Null.Get("x")).Message);
        Check.Throws<JsException>(() => js.Undefined.Set("x", 1));
        Check.Throws<JsException>(() => js.Number(1).Call());
        Check.Throws<JsException>(() => js.Eval("(() => 1)").Construct());
        Check.Throws<JsException>(() => js.Eval("undefinedVariable + 1"));
        Check.Equal(4.0, js.Eval("2 + 2").AsNumber());

        Value host = js.Error(ErrorKind.Range, "out of range");
        Check.True(host.IsError);
        Check.Equal("RangeError: out of range", host.ToJsString());
        Check.Equal("TypeError", js.Error(ErrorKind.Type, "t")["name"].AsString());
        Check.Equal("SyntaxError", js.Error(ErrorKind.Syntax, "s")["name"].AsString());
        Check.Equal("ReferenceError", js.Error(ErrorKind.Reference, "r")["name"].AsString());
        Check.Equal("Error", js.Error(ErrorKind.Error, "e")["name"].AsString());

        JsException wrapped = new(host);
        Check.Equal("RangeError: out of range", wrapped.Message);
        Check.True(ReferenceEquals(host, wrapped.Value));
    }

    public static void HostFunctions()
    {
        using Isolate js = new();
        Value global = js.Global;
        int calls = 0;

        Value add = js.Function("add", 2, call =>
        {
            calls++;
            if (call[0].AsNumber() is double a && call[1].AsNumber() is double b) return call.Isolate.Number(a + b);
            throw JsException.TypeError($"add() expects two numbers, got {call.Count}");
        });

        global["add"] = add;
        Check.Equal(42.0, js.Eval("add(10, 32)").AsNumber());
        Check.Equal("add:2", js.Eval("add.name + ':' + add.length").AsString());
        Check.Equal(3.0, add.Call(js.Number(1), js.Number(2)).AsNumber());
        Check.Equal(2, calls);

        Value caught = js.Eval("try { add(1) } catch (e) { e.constructor.name + ': ' + e.message }");
        Check.Equal("TypeError: add() expects two numbers, got 1", caught.AsString());
        Check.Equal(
            "TypeError: add() expects two numbers, got 0",
            Check.Throws<JsException>(() => add.Call()).Message);

        global["readThis"] = js.Function("readThis", call =>
        {
            Check.False(call.IsConstruct);
            Check.True(call[7].IsUndefined);
            Check.True(call[-1].IsUndefined);
            Check.Equal(0, call.Args.Length);
            return call.This["name"];
        });
        Check.Equal("receiver", js.Eval("readThis.call({ name: 'receiver' })").AsString());
        Check.Equal("direct", global["readThis"].CallWithThis(js.Eval("({ name: 'direct' })")).AsString());

        global["Point"] = js.Function("Point", 1, call =>
        {
            Check.True(call.IsConstruct);
            Check.True(call.NewTarget.IsFunction);
            call.This["x"] = call[0];
            return null;
        });
        Check.Equal(5.0, js.Eval("const p = new Point(5); p instanceof Point ? p.x : -1").AsNumber());
        Check.Equal(8.0, global["Point"].Construct(js.Number(8))["x"].AsNumber());

        global["count"] = js.Function("count", call => call.Isolate.Number(call.Args.Length));
        Check.Equal(20.0, js.Eval("count(...Array.from({ length: 20 }, (_, i) => i))").AsNumber());

        Value[] many = new Value[40];
        for (int index = 0; index < many.Length; index++) many[index] = js.Number(index);
        Check.Equal(40.0, global["count"].Call(many).AsNumber());
        Check.Equal(780.0, js.Eval("((...n) => n.reduce((a, b) => a + b, 0))").Call(many).AsNumber());

        global["relay"] = js.Function("relay", 1, call => call[0].Call());
        Value identity = js.Eval(
            """
            const marker = { tag: 'original' };
            try { relay(() => { throw marker }) } catch (e) { e === marker }
            """);
        Check.Equal(true, identity.AsBoolean());

        Value thrownValue = js.Eval("globalThis.payload = { code: 7 }");
        global["throwValue"] = js.Function("throwValue", _ => throw new JsException(thrownValue));
        Check.Equal(true, js.Eval("try { throwValue() } catch (e) { e === payload }").AsBoolean());
        JsException roundTrip = Check.Throws<JsException>(() => global["throwValue"].Call());
        Check.True(roundTrip.Value!.StrictEquals(thrownValue));

        global["explode"] = js.Function("explode", _ => throw new InvalidOperationException("kaboom"));
        Check.Equal("Error: kaboom", js.Eval("try { explode() } catch (e) { e.constructor.name + ': ' + e.message }").AsString());
        Check.Equal("Error: kaboom", Check.Throws<JsException>(() => global["explode"].Call()).Message);

        global["range"] = js.Function("range", _ => throw JsException.RangeError("too far"));
        Check.Equal(true, js.Eval("try { range() } catch (e) { e instanceof RangeError && e.message === 'too far' }").AsBoolean());

        using Isolate other = new();
        Value foreign = other.Object();
        global["leak"] = js.Function("leak", _ => foreign);
        Check.Equal(
            "The value belongs to another isolate.",
            js.Eval("try { leak() } catch (e) { e.message }").AsString());

        CallInfo? escaped = null;
        global["escape"] = js.Function("escape", call =>
        {
            escaped = call;
            return null;
        });
        js.Eval("escape(1)");
        Check.Throws<InvalidOperationException>(() => _ = escaped![0]);

        global["dispose"] = js.Function("dispose", call =>
        {
            call.Isolate.Dispose();
            return null;
        });
        Check.Contains("host callbacks", js.Eval("try { dispose() } catch (e) { e.message }").AsString());

        global["nested"] = js.Function("nested", call => call.Isolate.Eval("add(20, 1) * 2"));
        Check.Equal(42.0, js.Eval("nested()").AsNumber());
        Check.Equal(2.0, js.Eval("add(1, 1)").AsNumber());
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static WeakReference MakeTemporary(Isolate js)
    {
        object token = new();
        Value function = js.Function("temporary", _ =>
        {
            GC.KeepAlive(token);
            return null;
        });

        function.Dispose();
        return new WeakReference(token);
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static WeakReference MakeKept(Isolate js, string name)
    {
        object token = new();
        using Value function = js.Function(name, _ =>
        {
            GC.KeepAlive(token);
            return null;
        });

        using Value global = js.Global;
        global[name] = function;
        return new WeakReference(token);
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static (WeakReference[] Temporary, WeakReference Kept, int Released) FunctionLifetimes()
    {
        using Isolate js = new();
        WeakReference[] temporary = new WeakReference[8];
        for (int index = 0; index < temporary.Length; index++) temporary[index] = MakeTemporary(js);

        CollectManaged();
        Check.Equal(temporary.Length, temporary.Count(reference => reference.IsAlive));

        Churn(js);
        CollectManaged();
        int released = temporary.Count(reference => !reference.IsAlive);

        WeakReference kept = MakeKept(js, "kept");
        Churn(js);
        CollectManaged();
        Check.True(kept.IsAlive);
        js.Eval("kept()").Dispose();

        return (temporary, kept, released);
    }

    public static void DelegatesAreReleasedWithTheirFunction()
    {
        (WeakReference[] temporary, WeakReference kept, int released) = FunctionLifetimes();
        Check.True(released > 0, "collected functions release their delegates");

        CollectManaged();
        Check.Equal(0, temporary.Count(reference => reference.IsAlive));
        Check.False(kept.IsAlive);
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static void BuildGraph(Isolate js, List<Value> into)
    {
        for (int index = 0; index < 256; index++)
            into.Add(js.Eval($"({{ index: {index}, label: 'item-' + {index}, items: [{index}] }})"));
    }

    public static void HeapStoredValuesSurviveCollection()
    {
        using Isolate js = new();
        List<Value> kept = [];
        BuildGraph(js, kept);

        for (int round = 0; round < 200_000; round++) js.Object().Dispose();
        for (int round = 0; round < 20_000; round++) js.Object();
        Churn(js);
        CollectManaged();
        Churn(js);

        for (int index = 0; index < kept.Count; index++)
        {
            Check.Equal($"item-{index}", kept[index]["label"].AsString());
            Check.Equal((double)index, kept[index]["items"][0].AsNumber());
        }

        Value last = kept[255];
        kept.RemoveRange(0, 255);
        Churn(js);
        Check.Equal(255.0, last["index"].AsNumber());
    }

    public static void ValuesAreInertAfterTheirIsolate()
    {
        Value? remembered = null;
        Value leaked;
        Value primitive;

        using (Isolate js = new())
        {
            js.Global["remember"] = js.Function("remember", 1, call =>
            {
                remembered = call[0];
                return null;
            });

            js.Eval("remember({ secret: 'kept by dotnet' })");
            Churn(js);
            Check.Equal("kept by dotnet", remembered!["secret"].AsString());

            Value disposed = js.Object();
            disposed.Dispose();
            disposed.Dispose();
            Check.True(disposed.IsDisposed);
            Check.Throws<ObjectDisposedException>(() => disposed.Get("x"));
            Check.Throws<ObjectDisposedException>(() => js.Global.Set("x", disposed));

            leaked = js.Eval("({ still: 'here' })");
            primitive = js.Number(5);
        }

        Check.Throws<ObjectDisposedException>(() => leaked.Get("still"));
        Check.Throws<ObjectDisposedException>(() => _ = remembered!.Type);
        Check.Throws<ObjectDisposedException>(() => primitive.AsNumber());
        Check.Equal("Value", leaked.ToString());
        Check.True(leaked.Isolate.IsDisposed);
        leaked.Dispose();
        remembered!.Dispose();
        leaked.Isolate.Dispose();

        using Isolate next = new();
        Check.Equal(2.0, next.Eval("1 + 1").AsNumber());
        Check.Throws<ArgumentException>(() => next.Global.Set("old", primitive));
    }

    public static void DelegatesMayOwnValues()
    {
        using Isolate js = new();

        for (int round = 0; round < 16; round++)
        {
            Value held = js.Eval($"({{ round: {round} }})");
            Value reader = js.Function("reader", _ => held["round"]);
            Check.Equal((double)round, reader.Call().AsNumber());
            if (round == 15) js.Global["lastReader"] = reader;
        }

        Churn(js);
        CollectManaged();
        Churn(js);
        Check.Equal(15.0, js.Eval("lastReader()").AsNumber());
    }

    public static void PromisesAndEventLoop()
    {
        using Isolate js = new();

        Value promise = js.Promise();
        Check.Equal(PromiseState.Pending, promise.PromiseState);
        Check.True(promise.PromiseResult is null);
        Check.Equal(PromiseState.NotAPromise, js.Number(1).PromiseState);

        js.Global["hostPromise"] = promise;
        js.Eval("globalThis.seen = []; hostPromise.then(v => seen.push(v))");
        promise.Resolve(js.String("resolved"));
        js.RunMicrotasks();
        Check.Equal("resolved", js.Eval("seen.join()").AsString());
        Check.Equal(PromiseState.Fulfilled, promise.PromiseState);
        Check.Equal("resolved", promise.PromiseResult!.AsString());

        Value rejected = js.Promise();
        rejected.Reject(js.Number(7));
        Check.Equal(PromiseState.Rejected, rejected.PromiseState);
        Check.Equal(7.0, rejected.PromiseResult!.AsNumber());
        Check.Equal(7.0, Check.Throws<JsException>(() => js.Wait(rejected)).Value!.AsNumber());

        Check.Equal(5.0, js.Wait(js.Number(5)).AsNumber());

        Value delayed = js.Eval("new Promise(resolve => setTimeout(() => resolve('later'), 10))");
        Check.Equal("later", js.Wait(delayed).AsString());

        Value failing = js.Eval("(async () => { await null; throw new Error('async failure') })()");
        Check.Equal("Error: async failure", Check.Throws<JsException>(() => js.Wait(failing)).Message);

        int ticks = 0;
        js.Global["tick"] = js.Function("tick", _ =>
        {
            ticks++;
            return null;
        });
        Check.Equal("done", js.Wait(js.Eval("(async () => { for (let i = 0; i < 5; i++) { await null; tick() } return 'done' })()")).AsString());
        Check.Equal(5, ticks);

        js.Eval(
            """
            globalThis.order = [];
            setTimeout(() => order.push('b'), 20);
            setTimeout(() => order.push('a'), 5);
            queueMicrotask(() => order.push('micro'));
            order.push('sync')
            """);
        js.RunLoop();
        Check.Equal("sync,micro,a,b", js.Eval("order.join()").AsString());

        js.Eval("globalThis.polled = false; setTimeout(() => { polled = true }, 5)");
        int turns = 0;
        while (js.Poll()) Check.True(++turns < 100_000_000);
        Check.True(js.Eval("polled").Truthy);
    }

    public static void Modules()
    {
        using Isolate js = new();

        Value counter = js.EvalModule(
            "embed/counter.mjs",
            "let count = 0; export function increment() { return ++count } export const label = 'module';");
        Check.Equal("module", counter["label"].AsString());
        for (int round = 0; round < 3; round++) counter.CallMethod("increment");
        Check.Equal(4.0, counter.CallMethod("increment").AsNumber());

        Value traced = js.EvalModule(
            "embed/traced.mjs",
            "export function trace() {\n  return new Error('here').stack\n}");
        Check.Contains("at trace (embed/traced.mjs:2:", traced.CallMethod("trace").AsString());

        Check.Throws<JsException>(() => js.EvalModule("embed/broken.mjs", "export const = 1"));
        Check.Throws<JsException>(() => js.EvalModule("bad\0name.mjs", "export {}"));

        js.RegisterModule("host:library", "export const answer = 42; export default 'host library';");
        Check.Throws<ArgumentException>(() => js.RegisterModule("host:library", "export {}"));

        Value consumer = js.EvalModule(
            "embed/consumer.mjs",
            "import text, { answer } from 'host:library'; export const seen = text + ':' + answer;");
        Check.Equal("host library:42", consumer["seen"].AsString());

        Check.True(js.Import("node:path")["join"].IsFunction);
        Check.Equal("a/b", js.Import("node:path").CallMethod("join", js.String("a"), js.String("b")).AsString());
        Check.Throws<JsException>(() => js.Import("host:missing"));
    }

    private sealed class Sandbox : IModuleLoader
    {
        public int Resolved { get; set; }

        public int Loaded { get; set; }

        public Value? Resolve(Isolate isolate, string specifier, string referrer)
        {
            Resolved++;
            Check.True(referrer.StartsWith("sandbox/", StringComparison.Ordinal));

            return specifier switch
            {
                "./math" => isolate.String("app:math"),
                "host:config" => isolate.String("app:config"),
                "host:direct" => Direct(isolate),
                "host:denied" => throw new JsException("denied by host"),
                "host:broken" => throw new NotSupportedException("loader broke"),
                _ => null,
            };
        }

        public Value Load(Isolate isolate, string key)
        {
            Loaded++;

            switch (key)
            {
                case "app:math":
                    return isolate.String("export const square = x => x * x;");
                case "app:config":
                    Value config = isolate.Object();
                    config.Set("limit", 3);
                    return config;
                default:
                    throw new JsException($"unknown key {key}");
            }
        }

        private static Value Direct(Isolate isolate)
        {
            Value exports = isolate.Object();
            exports.Set("origin", "resolve");
            return exports;
        }
    }

    public static void BareIsolateWithLoader()
    {
        using Isolate js = Isolate.CreateBare();
        Check.Equal(6.0, js.Eval("[1, 2, 3].map(x => x * 2).at(-1)").AsNumber());
        Check.Equal("undefined", js.Eval("typeof process").AsString());

        JsException untrusted = Check.Throws<JsException>(() => js.EvalModule(
            "sandbox/untrusted.mjs",
            "import fs from 'node:fs'; export const leaked = fs.readFileSync('/etc/passwd', 'utf8');"));
        Check.True(untrusted.Value!.IsError);

        Sandbox sandbox = new();
        js.SetModuleLoader(sandbox);

        Value main = js.EvalModule(
            "sandbox/main.mjs",
            "import { square } from './math'; import config from 'host:config'; export const area = square(config.limit);");
        Check.Equal(9.0, main["area"].AsNumber());
        Check.Equal(2, sandbox.Resolved);
        Check.Equal(2, sandbox.Loaded);

        Value direct = js.EvalModule("sandbox/direct.mjs", "import exports from 'host:direct'; export const origin = exports.origin;");
        Check.Equal("resolve", direct["origin"].AsString());
        Check.Equal(2, sandbox.Loaded);

        JsException denied = Check.Throws<JsException>(() => js.EvalModule("sandbox/denied.mjs", "import 'host:denied';"));
        Check.Equal("Error: denied by host", denied.Message);
        Check.Equal("denied by host", denied.Value!["message"].AsString());

        JsException broken = Check.Throws<JsException>(() => js.EvalModule("sandbox/broken.mjs", "import 'host:broken';"));
        Check.Equal("Error: loader broke", broken.Message);

        sandbox.Resolved = 0;
        sandbox.Loaded = 0;
        Value dynamic = js.EvalModule(
            "sandbox/dynamic.mjs",
            """
            export let seen = [];
            import('./math').then(m => seen.push(m.square(4)));
            import('host:unknown').catch(e => seen.push(e.constructor.name));
            """);
        for (int round = 0; round < 8; round++) js.RunMicrotasks();

        Value seen = dynamic["seen"];
        Check.Equal(2, seen.Length);
        Check.Equal(2, sandbox.Resolved);
        Check.Equal(0, sandbox.Loaded);
        Check.Sequence(["16", "Error"], seen.ToArray().Select(item => item.ToString()).Order());

        Check.Throws<JsException>(() => js.EvalModule("sandbox/missing.mjs", "import 'node:fs';"));
    }

    public static void UncaughtHandler()
    {
        using Isolate js = new();
        List<Value?> promises = [];
        List<string?> messages = [];

        js.SetUncaughtHandler((promise, reason) =>
        {
            promises.Add(promise);
            messages.Add(reason["message"].AsString());
            Check.Equal(21.0, reason.Isolate.Eval("20 + 1").AsNumber());
        });

        js.Eval("Promise.reject(new Error('oopsie')); 0");
        js.RunLoop();
        Check.Sequence(["oopsie"], messages);
        Check.True(promises[0] is { IsPromise: true });

        js.Eval("Promise.reject(new Error('caught')).catch(() => {}); 0");
        js.RunLoop();
        Check.Equal(1, messages.Count);

        js.Eval("setTimeout(() => { throw new Error('later') }, 0); 0");
        js.RunLoop();
        Check.Sequence(["oopsie", "later"], messages);
        Check.True(promises[1] is null);

        js.SetUncaughtHandler(null);
        js.Eval("Promise.reject(new Error('expected on stderr')); 0");
        js.RunLoop();
        Check.Equal(2, messages.Count);
        Check.Equal(8.0, js.Eval("4 + 4").AsNumber());
    }

    private sealed class Tracked(string label)
    {
        public string Label { get; } = label;
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static WeakReference UseExternal(Isolate js)
    {
        Tracked tracked = new("wrapped");
        Value external = js.External(tracked);

        Check.True(ReferenceEquals(tracked, external.ExternalData));
        Check.Equal("wrapped", external.External<Tracked>()!.Label);
        Check.True(external.External<string>() is null);
        Check.True(js.Object().ExternalData is null);
        Check.True(js.Number(1).External<Tracked>() is null);
        Check.Equal(JsType.Object, external.Type);

        js.Global["wrapped"] = external;
        js.Global["labelOf"] = js.Function("labelOf", 1, call =>
            call[0].External<Tracked>() is { } found
                ? call.Isolate.String(found.Label)
                : throw JsException.TypeError("not a Tracked"));

        Check.Equal("wrapped", js.Eval("labelOf(wrapped)").AsString());
        Check.Equal("TypeError: not a Tracked", Check.Throws<JsException>(() => js.Eval("labelOf({})")).Message);

        Value text = js.External("a string payload");
        Check.Equal("a string payload", text.External<string>());
        Check.True(text.External<Tracked>() is null);

        return new WeakReference(tracked);
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static WeakReference ExternalLifetime()
    {
        using Isolate js = new();
        WeakReference tracked = UseExternal(js);

        Churn(js);
        CollectManaged();
        Check.True(tracked.IsAlive);
        Check.Equal("wrapped", js.Eval("labelOf(wrapped)").AsString());
        return tracked;
    }

    public static void Externals()
    {
        WeakReference tracked = ExternalLifetime();
        CollectManaged();
        Check.False(tracked.IsAlive);
    }

    public static void ValuesDoNotCrossIsolates()
    {
        using Isolate first = new();
        using Isolate second = new();
        Value foreign = second.Object();

        Check.Throws<ArgumentException>(() => first.Object().Set("foreign", foreign));
        Check.Throws<ArgumentException>(() => first.Array().Push(foreign));
        Check.Throws<ArgumentException>(() => first.Eval("(x => x)").Call(foreign));
        Check.Throws<ArgumentException>(() => first.Wait(foreign));
        Check.Throws<ArgumentException>(() => first.Object().StrictEquals(foreign));
        Check.Equal(1.0, second.Eval("1").AsNumber());
    }

    private static Exception? OnThread(Action action)
    {
        Exception? caught = null;
        Thread thread = new(() =>
        {
            try
            {
                action();
            }
            catch (Exception error)
            {
                caught = error;
            }
        });

        thread.Start();
        thread.Join();
        return caught;
    }

    public static void WrongThreadUseThrows()
    {
        using Isolate js = new();
        Value kept = js.Eval("({ answer: 42 })");
        Value spare = js.Object();

        Check.True(OnThread(() => js.Eval("1")) is InvalidOperationException);
        Check.True(OnThread(() => _ = js.Global) is InvalidOperationException);
        Check.True(OnThread(() => js.Number(1)) is InvalidOperationException);
        Check.True(OnThread(() => kept.Get("answer")) is InvalidOperationException);
        Check.True(OnThread(() => _ = kept.Type) is InvalidOperationException);
        Check.True(OnThread(() => js.CollectGarbage()) is InvalidOperationException);
        Check.True(OnThread(js.Dispose) is InvalidOperationException);
        Check.Equal("Value", RunOnThread(kept.ToString));

        Check.True(OnThread(spare.Dispose) is null);
        Check.Equal(1, js.PendingReleaseCount);
        Check.Equal(42.0, kept["answer"].AsNumber());
        Check.Equal(0, js.PendingReleaseCount);

        Task<Exception?> task = Task.Run(() =>
        {
            try
            {
                js.Eval("1");
                return null;
            }
            catch (Exception error)
            {
                return error;
            }
        });
        Check.True(task.GetAwaiter().GetResult() is InvalidOperationException);
        Check.False(js.IsDisposed);
    }

    private static string RunOnThread(Func<string> action)
    {
        string result = string.Empty;
        Thread thread = new(() => result = action());
        thread.Start();
        thread.Join();
        return result;
    }

    public static void IsolatesRunOnTheirOwnThreads()
    {
        Exception?[] failures = new Exception?[4];
        Thread[] workers = new Thread[failures.Length];

        for (int index = 0; index < workers.Length; index++)
        {
            int worker = index;
            workers[index] = new Thread(() =>
            {
                try
                {
                    using Isolate js = new();
                    js.Global.Set("worker", worker);
                    js.Global["host"] = js.Function("host", 1, call => call.Isolate.Number(call[0].AsNumber()!.Value + worker));

                    Value total = js.Eval("let t = 0; for (let i = 0; i < 100000; i++) t += i % (worker + 2); t");
                    double expected = 0;
                    for (int i = 0; i < 100000; i++) expected += i % (worker + 2);
                    Check.Equal(expected, total.AsNumber());

                    Check.Equal(4950.0 + 100 * worker, js.Eval("let h = 0; for (let i = 0; i < 100; i++) h += host(i); h").AsNumber());
                    Check.Equal("later", js.Wait(js.Eval("new Promise(r => setTimeout(() => r('later'), 5))")).AsString());
                    Check.Contains("RangeError", Check.Throws<JsException>(() => js.Eval("(function deep() { return deep() + 1 })()")).Message);
                    Churn(js);
                }
                catch (Exception error)
                {
                    failures[worker] = error;
                }
            });
        }

        foreach (Thread worker in workers) worker.Start();
        foreach (Thread worker in workers) worker.Join();
        foreach (Exception? failure in failures)
        {
            if (failure is not null) throw new CheckException($"worker failed: {failure}");
        }
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static WeakReference[] MakeExternals(Isolate js, int count, List<Value>? keep)
    {
        WeakReference[] payloads = new WeakReference[count];

        for (int index = 0; index < count; index++)
        {
            Tracked payload = new($"payload-{index}");
            Value external = js.External(payload);
            Check.Equal($"payload-{index}", external.External<Tracked>()!.Label);
            keep?.Add(external);
            payloads[index] = new WeakReference(payload);
        }

        return payloads;
    }

    private static int Alive(WeakReference[] references) => references.Count(reference => reference.IsAlive);

    public static void FinalizerQueuedHandlesAreDrained()
    {
        using Isolate js = new();
        const int count = 256;

        WeakReference[] dropped = MakeExternals(js, count, null);
        List<Value> held = [];
        WeakReference[] kept = MakeExternals(js, count, held);

        CollectManaged();
        int queued = js.PendingReleaseCount;
        Check.True(queued >= count, $"finalizers queued {queued} handles");
        Check.Equal(count, Alive(dropped));

        js.CollectGarbage();
        Check.Equal(0, js.PendingReleaseCount);

        Churn(js);
        CollectManaged();
        int alive = Alive(dropped);
        Check.True(alive < count / 4, $"{alive} of {count} externals survived after their handles were drained");

        Check.Equal(count, Alive(kept));
        for (int index = 0; index < count; index++)
            Check.Equal($"payload-{index}", held[index].External<Tracked>()!.Label);

        foreach (Value value in held) value.Dispose();
        held.Clear();
        Churn(js);
        CollectManaged();
        int remaining = Alive(kept);
        Check.True(remaining < count / 4, $"{remaining} of {count} externals survived after Dispose");
    }

    public static void HotLoopsAndHostCalls()
    {
        using Isolate js = new();
        int calls = 0;

        js.Global["bump"] = js.Function("bump", 1, call =>
        {
            calls++;
            return call[0];
        });

        Value result = js.Eval(
            """
            function fib(n) { return n < 2 ? n : fib(n - 1) + fib(n - 2) }
            let total = 0;
            for (let i = 0; i < 300000; i++) total += (i * 3) % 7;
            for (let i = 0; i < 20000; i++) total += bump(i) & 1;
            total + fib(24)
            """);

        double expected = 46368 + 10000;
        for (int i = 0; i < 300000; i++) expected += (i * 3) % 7;
        Check.Equal(expected, result.AsNumber());
        Check.Equal(20000, calls);

        Check.Contains("RangeError", Check.Throws<JsException>(() => js.Eval("(function deep() { return deep() + 1 })()")).Message);
        Check.Equal(3.0, js.Eval("1 + 2").AsNumber());
    }

    private static Isolate Interruptible() => new(new IsolateOptions { Interruptible = true });

    private static JsException Interrupted(Isolate js, Action action, [CallerLineNumber] int line = 0)
    {
        Thread watchdog = new(() =>
        {
            Thread.Sleep(30);
            js.Interrupt();
        });

        watchdog.Start();

        try
        {
            JsException error = Check.Throws<JsException>(action, line);
            if (!error.IsInterrupt) throw new CheckException($"line {line}: expected an interrupt, got {error.Message}");
            return error;
        }
        finally
        {
            watchdog.Join();
        }
    }

    public static void InterruptStopsRunningScripts()
    {
        using Isolate js = Interruptible();
        Check.True(js.IsInterruptible);

        JsException error = Interrupted(js, () => js.Eval("while (true) {}"));
        Check.Contains("Script execution interrupted", error.Message);
        Check.True(error.Value is not null);
        Check.Equal(2.0, js.Eval("1 + 1").AsNumber());

        Interrupted(js, () => js.Eval("for (;;) { try { for (;;) {} } catch {} finally { globalThis.ranFinally = true } }"));
        Interrupted(js, () => js.Eval("function step(i) { return i + 1 } let total = 0; for (;;) total = step(total);"));
        Check.Equal(3.0, js.Eval("[1, 2, 3].length").AsNumber());

        Value spin = js.Eval("(function spin() { for (;;) {} })");
        Interrupted(js, () => spin.Call());
        Interrupted(js, () => js.EvalModule("embed/spin.mjs", "for (;;) {}"));

        js.Eval("Promise.resolve().then(() => { for (;;) {} }); 0");
        Check.True(OnThread(js.Interrupt) is null);
        js.RunMicrotasks();
        js.ClearInterrupt();
        Check.Equal(4.0, js.Eval("2 + 2").AsNumber());

        Check.False(Check.Throws<JsException>(() => js.Eval("throw new Error('plain')")).IsInterrupt);
        Check.False(new JsException(js.Eval("new Error('made')")).IsInterrupt);
        Check.False(JsException.TypeError("host").IsInterrupt);
    }

    public static void PendingInterrupts()
    {
        using Isolate js = Interruptible();

        js.Interrupt();
        Check.True(Check.Throws<JsException>(() => js.Eval("for (;;) {}")).IsInterrupt);
        Check.Equal(6.0, js.Eval("let a = 0; for (let i = 0; i < 4; i++) a += i; a").AsNumber());

        js.Interrupt();
        js.ClearInterrupt();
        Check.Equal(45.0, js.Eval("let n = 0; for (let i = 0; i < 10; i++) n += i; n").AsNumber());
    }

    public static void InterruptNeedsAnInterruptibleIsolate()
    {
        using (Isolate js = new())
        {
            Check.False(js.IsInterruptible);
            js.Interrupt();
            Check.True(OnThread(js.Interrupt) is null);
            Check.Equal(45.0, js.Eval("let n = 0; for (let i = 0; i < 10; i++) n += i; n").AsNumber());
            js.ClearInterrupt();
            Check.Throws<InvalidOperationException>(() => js.Eval("1", TimeSpan.FromSeconds(1)));
            Check.Throws<InvalidOperationException>(() => js.Eval("1", CancellationToken.None));
            Check.True(OnThread(js.ClearInterrupt) is InvalidOperationException);
        }

        using (Isolate js = Isolate.CreateBare())
        {
            Check.False(js.IsInterruptible);
            js.Interrupt();
            Check.Equal(10.0, js.Eval("let b = 0; for (let i = 0; i < 5; i++) b += i; b").AsNumber());
        }

        using (Isolate js = new(new IsolateOptions { Bare = true, Interruptible = true }))
        {
            Check.True(js.IsInterruptible);
            Check.Equal("undefined", js.Eval("typeof process").AsString());
            Interrupted(js, () => js.Eval("for (;;) {}"));
            Check.Equal(2.0, js.Eval("1 + 1").AsNumber());
        }

        using (Isolate js = new(new IsolateOptions { Interruptible = true, Arguments = ["ant", "script.js", "--flag"] }))
        {
            Check.True(js.IsInterruptible);
            Check.Equal("--flag", js.Eval("process.argv[process.argv.length - 1]").AsString());
        }
    }

    public static void InterruptAfterDisposeDoesNothing()
    {
        Isolate disposed = Interruptible();
        disposed.Dispose();
        disposed.Interrupt();
        Check.True(OnThread(disposed.Interrupt) is null);
        Check.True(Task.Run(disposed.Interrupt).Wait(TimeSpan.FromSeconds(30)));
        Check.Throws<ObjectDisposedException>(disposed.ClearInterrupt);

        for (int round = 0; round < 40; round++)
        {
            Isolate js = Interruptible();
            Exception? failure = null;
            bool stop = false;
            bool started = false;

            Thread hammer = new(() =>
            {
                try
                {
                    while (!Volatile.Read(ref stop))
                    {
                        js.Interrupt();
                        Volatile.Write(ref started, true);
                    }
                }
                catch (Exception error)
                {
                    failure = error;
                }
            });

            hammer.Start();
            SpinWait.SpinUntil(() => Volatile.Read(ref started));

            try
            {
                js.Eval("let h = 0; for (let i = 0; i < 1000; i++) h += i; h");
            }
            catch (JsException error)
            {
                Check.True(error.IsInterrupt, error.Message);
            }

            js.Dispose();
            Thread.Sleep(1);
            Volatile.Write(ref stop, true);
            hammer.Join();
            Check.True(failure is null, $"interrupt racing dispose: {failure}");
        }
    }

    public static void HeapLimit()
    {
        using (Isolate js = new(new IsolateOptions { HeapLimit = 64L << 20 }))
        {
            JsException error = Check.Throws<JsException>(
                () => js.Eval("(() => { const keep = []; for (;;) keep.push(new Array(1024).fill(0)) })()"));
            Check.True(error.IsInterrupt);
            Check.True(error.IsHeapLimitExceeded);
            Check.Equal("ERR_HEAP_LIMIT_EXCEEDED", error.Value!.Get("code").AsString());
            Check.Equal(2.0, js.Eval("1 + 1").AsNumber());

            JsException caught = Check.Throws<JsException>(() => js.Eval(
                "(() => { const keep = []; try { for (;;) keep.push([keep.length]) } catch { globalThis.caught = true } })()"));
            Check.True(caught.IsHeapLimitExceeded);
            Check.True(js.Eval("globalThis.caught").IsUndefined);
            Check.Equal(2.0, js.Eval("1 + 1").AsNumber());
        }

        using (Isolate js = Interruptible())
        {
            js.Interrupt();
            JsException error = Check.Throws<JsException>(() => js.Eval("for (;;) {}"));
            Check.True(error.IsInterrupt);
            Check.False(error.IsHeapLimitExceeded);
            Check.False(JsException.TypeError("host").IsHeapLimitExceeded);
        }

        Check.Throws<ArgumentException>(() => new Isolate(new IsolateOptions { HeapLimit = -1 }));
    }

    public static void EvalWithATimeout()
    {
        using Isolate js = Interruptible();

        Stopwatch watch = Stopwatch.StartNew();
        JsException error = Check.Throws<JsException>(() => js.Eval("for (;;) {}", TimeSpan.FromMilliseconds(50)));
        long elapsed = watch.ElapsedMilliseconds;
        Check.True(error.IsInterrupt, error.Message);
        Check.True(elapsed >= 40 && elapsed < 20_000, $"timeout fired after {elapsed} ms");
        Check.Equal(2.0, js.Eval("1 + 1").AsNumber());

        Check.Equal(42.0, js.Eval("6 * 7", TimeSpan.FromSeconds(30)).AsNumber());
        Check.Equal(42.0, js.Eval("6 * 7", Timeout.InfiniteTimeSpan).AsNumber());
        Check.True(Check.Throws<JsException>(() => js.Eval("for (;;) {}", TimeSpan.Zero)).IsInterrupt);
        Check.Throws<ArgumentOutOfRangeException>(() => js.Eval("1", TimeSpan.FromMilliseconds(-5)));
        Check.Throws<ArgumentNullException>(() => js.Eval(null!, TimeSpan.FromSeconds(1)));
        Check.False(Check.Throws<JsException>(() => js.Eval("throw new TypeError('x')", TimeSpan.FromSeconds(30))).IsInterrupt);

        for (int round = 0; round < 300; round++)
        {
            try
            {
                js.Eval("let s = 0; for (let i = 0; i < 20000; i++) s += i; s", TimeSpan.FromMicroseconds(round * 10)).Dispose();
            }
            catch (JsException late)
            {
                Check.True(late.IsInterrupt, late.Message);
            }

            Check.Equal(190.0, js.Eval("let q = 0; for (let i = 0; i < 20; i++) q += i; q").AsNumber());
        }

        js.Interrupt();
        Check.Equal(1.0, js.Eval("1", TimeSpan.FromSeconds(30)).AsNumber());
        Check.True(Check.Throws<JsException>(() => js.Eval("for (;;) {}")).IsInterrupt);
        Check.Equal(2.0, js.Eval("1 + 1").AsNumber());
    }

    public static void EvalWithACancellationToken()
    {
        using Isolate js = Interruptible();

        using (CancellationTokenSource source = new(TimeSpan.FromMilliseconds(50)))
        {
            Check.True(Check.Throws<JsException>(() => js.Eval("for (;;) {}", source.Token)).IsInterrupt);
            Check.Equal(2.0, js.Eval("1 + 1").AsNumber());
            Check.True(Check.Throws<JsException>(() => js.Eval("for (;;) {}", source.Token)).IsInterrupt);
            Check.Equal(2.0, js.Eval("1 + 1").AsNumber());
        }

        using (CancellationTokenSource source = new())
        {
            Check.Equal(42.0, js.Eval("6 * 7", source.Token).AsNumber());
            Check.Equal(42.0, js.Eval("6 * 7", CancellationToken.None).AsNumber());

            Thread canceller = new(() =>
            {
                Thread.Sleep(30);
                source.Cancel();
            });

            canceller.Start();
            Check.True(Check.Throws<JsException>(() => js.Eval("for (;;) {}", source.Token)).IsInterrupt);
            canceller.Join();
            Check.Equal(2.0, js.Eval("1 + 1").AsNumber());
        }

        for (int round = 0; round < 200; round++)
        {
            using CancellationTokenSource source = new();
            Thread canceller = new(source.Cancel);
            canceller.Start();

            try
            {
                js.Eval("let s = 0; for (let i = 0; i < 20000; i++) s += i; s", source.Token).Dispose();
            }
            catch (JsException late)
            {
                Check.True(late.IsInterrupt, late.Message);
            }

            canceller.Join();
            Check.Equal(190.0, js.Eval("let q = 0; for (let i = 0; i < 20; i++) q += i; q").AsNumber());
        }
    }

    public static void HostFunctionsCannotSwallowAnInterrupt()
    {
        using Isolate js = Interruptible();
        bool inner = false;
        int calls = 0;

        js.Global["spin"] = js.Function("spin", call =>
        {
            calls++;

            try
            {
                call.Isolate.Eval("for (;;) {}");
            }
            catch (JsException error)
            {
                inner = error.IsInterrupt;
            }

            return call.Isolate.Number(1);
        });

        Interrupted(js, () => js.Eval("spin(); globalThis.afterSpin = true"));
        Check.True(inner);
        Check.Equal(1, calls);
        Check.True(js.Eval("globalThis.afterSpin").IsUndefined);

        inner = false;
        Interrupted(js, () => js.Eval("try { spin() } catch {} globalThis.afterSpin = true"));
        Check.True(inner);
        Check.True(js.Eval("globalThis.afterSpin").IsUndefined);

        js.Global["slow"] = js.Function("slow", call =>
        {
            try
            {
                return call.Isolate.Eval("for (;;) {}", TimeSpan.FromMilliseconds(30));
            }
            catch (JsException error)
            {
                inner = error.IsInterrupt;
                return null;
            }
        });

        inner = false;
        JsException outer = Check.Throws<JsException>(() => js.Eval("slow(); globalThis.afterSlow = true"));
        Check.True(outer.IsInterrupt && inner);
        Check.True(js.Eval("globalThis.afterSlow").IsUndefined);
        Check.Equal(2.0, js.Eval("1 + 1").AsNumber());
    }
}
