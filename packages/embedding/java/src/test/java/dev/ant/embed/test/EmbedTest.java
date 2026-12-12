package dev.ant.embed.test;

import dev.ant.embed.CallInfo;
import dev.ant.embed.ErrorKind;
import dev.ant.embed.Isolate;
import dev.ant.embed.JsException;
import dev.ant.embed.JsType;
import dev.ant.embed.ModuleLoader;
import dev.ant.embed.PromiseState;
import dev.ant.embed.Value;
import java.io.IOException;
import java.time.Duration;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicReference;

public final class EmbedTest {
  private static final Map<String, Check.Action> TESTS = new LinkedHashMap<>();

  private EmbedTest() {}

  private static void churn(Isolate js) {
    for (int round = 0; round < 3; round++) {
      js.eval("for (let i = 0; i < 20000; i++) ({ junk: [i, 'x' + i] })");
      js.collectGarbage();
    }
  }

  private static void valuesRoundTrip() {
    try (Isolate js = Isolate.create()) {
      Check.number(7, js.eval("1 + 2 * 3").asNumber());
      Check.equal("ab", js.eval("'a' + 'b'").asString());
      Check.equal(Boolean.TRUE, js.eval("true").asBoolean());
      Check.equal(null, js.eval("'x'").asNumber());
      Check.equal(null, js.eval("1").asString());
      Check.equal(null, js.eval("1").asBoolean());

      Check.equal(JsType.UNDEFINED, js.undefined().type());
      Check.equal(JsType.NULL, js.nullValue().type());
      Check.equal(JsType.BOOLEAN, js.bool(false).type());
      Check.equal(JsType.NUMBER, js.number(1.5).type());
      Check.equal(JsType.STRING, js.string("").type());
      Check.equal(JsType.BIGINT, js.eval("10n").type());
      Check.equal(JsType.SYMBOL, js.eval("Symbol()").type());
      Check.equal(JsType.OBJECT, js.eval("new Map()").type());
      Check.equal(JsType.FUNCTION, js.eval("Math.max").type());
      Check.that(js.eval("[1]").isArray(), "array");
      Check.that(js.eval("Promise.resolve()").isPromise(), "promise");
      Check.that(js.eval("new TypeError('x')").isError(), "error");
      Check.that(js.eval("void 0").isUndefined() && js.eval("null").isNull(), "nullish");
      Check.that(js.eval("null").isNullish() && !js.eval("0").isNullish(), "nullish check");

      Value text = js.string("héllo 🐜");
      Check.equal("héllo 🐜", text.asString());
      Check.number(8, text.get("length").asNumber());
      Check.equal("", js.string("").asString());
      Check.number(0, js.string("").get("length").asNumber());

      Check.number(42, js.eval("'42'").toNumber());
      Check.thrown(JsException.class, () -> js.eval("Symbol()").toNumber());
      Check.equal("1,2,3", js.eval("[1, [2, 3]]").coerceString());
      Check.equal("custom", js.eval("({ toString() { return 'custom' } })").toString());
      Check.that(js.eval("({ toString() { throw new Error('no') } })").toString().equals("[Error: no]"), "toString never throws");

      Check.that(js.string("same").strictEquals(js.eval("'sa' + 'me'")), "equal strings");
      Check.that(!js.number(1).strictEquals(js.string("1")), "number is not string");
      Check.that(js.value(3).strictEquals(js.number(3)), "converted number");
      Check.that(js.value(null).isNull(), "null converts to null");
      Check.that(js.value("text").isString() && js.value(true).truthy(), "converted string and boolean");
      Check.that(!js.eval("''").truthy() && js.eval("[]").truthy(), "truthiness");
      Check.thrown(IllegalArgumentException.class, () -> js.value(new Object()));
      Check.that(Isolate.version().length() > 0, "version");
    }
  }

  private static void objectsAndArrays() {
    try (Isolate js = Isolate.create()) {
      Value object = js.object();
      object.set("name", "ant");
      object.set("count", 3);
      object.set("nested", js.eval("({ deep: [1, 2, 3] })"));

      Check.equal("ant", object.get("name").asString());
      Check.that(object.get("missing").isUndefined(), "missing key");
      Check.that(object.has("count"), "has count");
      Check.that(object.delete("count"), "delete count");
      Check.that(!object.has("count"), "count is gone");
      Check.equal(List.of("name", "nested"), object.keys());
      Check.equal(3, object.get("nested").get("deep").length());

      Value symbol = js.eval("Symbol.for('key')");
      Check.that(!object.has(symbol), "symbol absent");
      object.set(symbol, 9);
      Check.number(9, object.get(symbol).asNumber());
      Check.that(object.has(symbol), "symbol present");
      Check.that(object.delete(symbol), "symbol deleted");
      Check.that(!object.has(symbol), "symbol absent again");
      Check.thrown(JsException.class, () -> js.number(1).has(symbol));

      Check.equal("'quoted'", js.string("quoted").inspect());
      Check.equal("[ 1, 'two' ]", js.eval("[1, 'two']").inspect());
      Check.equal("1,two", js.eval("[1, 'two']").toString());

      Value array = js.array();
      for (int n = 0; n < 4; n++) array.push(n * 10);
      array.set(5, "tail");
      Check.equal(6, array.length());
      Check.number(20, array.get(2).asNumber());
      Check.that(array.get(4).isUndefined(), "hole reads undefined");
      Check.equal(0, object.length());
      Check.thrown(IllegalStateException.class, () -> object.push(1));

      List<Value> items = array.toList();
      Check.equal(6, items.size());
      Check.equal("tail", items.get(5).asString());

      js.global().set("hostArray", array);
      Check.number(4, js.eval("hostArray.filter(x => typeof x === 'number').length").asNumber());

      Value indexed = js.object();
      indexed.set(7, "seven");
      Check.equal("seven", indexed.get(7).asString());
      Check.equal("seven", indexed.get("7").asString());
    }
  }

  private static void errorsCarryTheThrownValue() {
    try (Isolate js = Isolate.create(); Isolate other = Isolate.create()) {
      JsException syntax = Check.thrown(JsException.class, () -> js.eval("let x = {"));
      Check.that(syntax.isThrown(), "syntax error carries a value");
      Check.that(syntax.getMessage().startsWith("SyntaxError"), syntax.getMessage());
      Check.equal("SyntaxError", syntax.value().get("name").asString());
      Check.that(syntax.value().isError(), "thrown value is an error");

      JsException primitive = Check.thrown(JsException.class, () -> js.eval("throw 42"));
      Check.equal("42", primitive.getMessage());
      Check.number(42, primitive.value().asNumber());

      Value thrownObject = js.eval("globalThis.payload = { code: 7 }; payload");
      JsException custom = Check.thrown(JsException.class, () -> js.eval("throw payload"));
      Check.that(custom.value().strictEquals(thrownObject), "thrown object keeps its identity");

      Value getter = js.eval("({ get boom() { throw new RangeError('getter failed') } })");
      Check.equal("RangeError: getter failed", Check.thrown(JsException.class, () -> getter.get("boom")).getMessage());

      Value setter = js.eval("({ set boom(v) { throw new Error('setter failed') } })");
      Check.equal("Error: setter failed", Check.thrown(JsException.class, () -> setter.set("boom", 1)).getMessage());

      JsException nullRead = Check.thrown(JsException.class, () -> js.nullValue().get("x"));
      Check.equal("TypeError: Cannot read properties of null", nullRead.getMessage());
      Check.thrown(JsException.class, () -> js.undefined().set("x", 1));
      Check.thrown(JsException.class, () -> js.number(1).call(null));
      Check.thrown(JsException.class, () -> js.eval("(() => 1)").construct());
      Check.number(4, js.eval("2 + 2").asNumber());

      Value host = js.error(ErrorKind.RANGE, "out of range");
      Check.that(host.isError(), "host error");
      Check.equal("RangeError: out of range", host.coerceString());
      Check.equal("TypeError", js.error(ErrorKind.TYPE, "t").get("name").asString());
      Check.equal("ReferenceError", js.error(ErrorKind.REFERENCE, "r").get("name").asString());
      Check.equal("SyntaxError", js.error(ErrorKind.SYNTAX, "s").get("name").asString());
      Check.equal("Error", js.error(ErrorKind.ERROR, "e").get("name").asString());

      Check.thrown(IllegalArgumentException.class, () -> other.global().set("foreign", syntax.value()));
    }
  }

  private static void hostFunctions() {
    try (Isolate js = Isolate.create(); Isolate other = Isolate.create()) {
      Value global = js.global();
      int[] calls = {0};

      Value add = js.function("add", 2, call -> {
        calls[0]++;
        Double a = call.arg(0).asNumber();
        Double b = call.arg(1).asNumber();
        if (a == null || b == null) {
          throw JsException.typeError("add() expects two numbers, got " + call.length());
        }
        return call.isolate().number(a + b);
      });

      global.set("add", add);
      Check.number(42, js.eval("add(10, 32)").asNumber());
      Check.equal("add:2", js.eval("add.name + ':' + add.length").asString());
      Check.number(3, add.call(null, 1, 2).asNumber());
      Check.equal(2, calls[0]);

      Value caught = js.eval("try { add(1) } catch (e) { e.constructor.name + ': ' + e.message }");
      Check.equal("TypeError: add() expects two numbers, got 1", caught.asString());
      JsException direct = Check.thrown(JsException.class, () -> add.call(null));
      Check.equal("TypeError: add() expects two numbers, got 0", direct.getMessage());

      CallInfo[] leaked = {null};
      global.set("readThis", js.function("readThis", 0, call -> {
        leaked[0] = call;
        Check.that(!call.isConstruct(), "plain call");
        Check.that(call.arg(7).isUndefined(), "missing argument");
        Check.equal(call.length(), call.args().size());
        return call.thisValue().get("name");
      }));
      Check.equal("receiver", js.eval("readThis.call({ name: 'receiver' }, 1, 2)").asString());
      Check.thrown(IllegalStateException.class, () -> leaked[0].newTarget());

      global.set("Point", js.function("Point", 1, call -> {
        Check.that(call.isConstruct(), "construct call");
        Check.that(call.newTarget().isFunction(), "new.target");
        call.thisValue().set("x", call.arg(0));
        return null;
      }));
      Check.number(5, js.eval("const p = new Point(5); p instanceof Point ? p.x : -1").asNumber());
      Check.number(6, global.get("Point").construct(6).get("x").asNumber());

      global.set("relay", js.function("relay", 1, call -> call.arg(0).call(null)));
      Value identity = js.eval(
        "globalThis.marker = { tag: 'original' };"
          + "try { relay(() => { throw marker }) } catch (e) { e === marker }"
      );
      Check.equal(Boolean.TRUE, identity.asBoolean());

      global.set("raise", js.function("raise", 1, call -> {
        throw JsException.of(call.arg(0));
      }));
      Check.equal(Boolean.TRUE, js.eval("try { raise(marker) } catch (e) { e === marker }").asBoolean());
      Check.equal(Boolean.TRUE, js.eval("try { raise(17) } catch (e) { e === 17 }").asBoolean());

      global.set("explode", js.function("explode", 0, call -> {
        throw new IllegalStateException("kaboom");
      }));
      Check.equal("Error: kaboom", js.eval("try { explode() } catch (e) { e.constructor.name + ': ' + e.message }").asString());

      global.set("checked", js.function("checked", 0, call -> {
        throw new IOException("disk on fire");
      }));
      Check.equal("disk on fire", js.eval("try { checked() } catch (e) { e.message }").asString());

      global.set("silent", js.function("silent", 0, call -> {
        throw new UnsupportedOperationException();
      }));
      Check.equal(
        "java.lang.UnsupportedOperationException",
        js.eval("try { silent() } catch (e) { e.message }").asString()
      );

      global.set("overflow", js.function("overflow", 0, call -> {
        throw new StackOverflowError("simulated");
      }));
      Check.equal("simulated", js.eval("try { overflow() } catch (e) { e.message }").asString());

      global.set("range", js.function("range", 0, call -> {
        throw JsException.rangeError("too far");
      }));
      Check.equal(Boolean.TRUE, js.eval("try { range() } catch (e) { e instanceof RangeError }").asBoolean());

      Value foreign = other.object();
      global.set("smuggle", js.function("smuggle", 0, call -> foreign));
      Check.equal(
        "value belongs to another isolate",
        js.eval("try { smuggle() } catch (e) { e.message }").asString()
      );

      global.set("nothing", js.function("nothing", 0, call -> null));
      Check.that(js.eval("nothing()").isUndefined(), "null result is undefined");

      global.set("nest", js.function("nest", 1, call -> {
        double depth = call.arg(0).toNumber();
        if (depth <= 0) return call.isolate().string("bottom");
        call.isolate().collectGarbage();
        return call.isolate().eval("nest(" + (int) (depth - 1) + ")");
      }));
      Check.equal("bottom", js.eval("nest(12)").asString());

      global.set("closer", js.function("closer", 0, call -> {
        call.isolate().close();
        return null;
      }));
      Check.that(
        js.eval("try { closer() } catch (e) { e.message }").asString().contains("cannot be closed"),
        "closing inside a callback is rejected"
      );

      Check.number(2, js.eval("add(1, 1)").asNumber());
      Check.equal("joined:a-1-true", js.eval("((...p) => 'joined:' + p.join('-'))").call(null, "a", 1, true).asString());
    }
  }

  private static void callablesAreReleasedWithTheirFunction() {
    Isolate js = Isolate.create();
    try {
      int baseline = js.bindingCount();
      for (int index = 0; index < 8; index++) {
        js.function("temporary", 0, call -> null).close();
      }
      Check.equal(baseline + 8, js.bindingCount());

      churn(js);
      int afterCollection = js.bindingCount();
      Check.that(afterCollection < baseline + 8, "collected functions release their callables: " + afterCollection);

      js.global().set("kept", js.function("kept", 0, call -> call.isolate().string("still here")));
      churn(js);
      int afterKeeping = js.bindingCount();
      Check.that(afterKeeping >= 1 && afterKeeping <= afterCollection + 1, "a reachable function keeps its callable: " + afterKeeping);
      Check.equal("still here", js.eval("kept()").asString());
    } finally {
      js.close();
    }

    Check.equal(0, js.bindingCount());
    Check.equal(0, js.handleCount());
  }

  private static void fill(Isolate js, List<Value> into) {
    for (int index = 0; index < 256; index++) {
      into.add(js.eval("({ index: " + index + ", label: 'item-' + " + index + ", items: [" + index + "] })"));
    }
  }

  private static void storedValuesSurviveCollection() {
    try (Isolate js = Isolate.create()) {
      List<Value> kept = new ArrayList<>();
      fill(js, kept);

      for (int index = 0; index < 200_000; index++) js.object().close();
      churn(js);

      for (int index = 0; index < kept.size(); index++) {
        Check.equal("item-" + index, kept.get(index).get("label").asString());
        Check.number(index, kept.get(index).get("items").get(0).asNumber());
      }

      Value held = js.eval("({ secret: 'kept by java' })");
      js.global().set("remember", js.function("remember", 1, call -> {
        kept.add(call.arg(0));
        return null;
      }));
      js.eval("remember({ secret: 'from a callback' })");
      churn(js);
      Check.equal("kept by java", held.get("secret").asString());
      Check.equal("from a callback", kept.get(256).get("secret").asString());
      Check.number(255, kept.get(255).get("index").asNumber());
    }
  }

  private static void valuesAreInertAfterClose() {
    Isolate js = Isolate.create();
    Value object = js.eval("({ a: 1 })");
    Value number = js.number(4);
    JsException error = Check.thrown(JsException.class, () -> js.eval("throw new Error('late')"));

    Value closed = js.object();
    closed.close();
    closed.close();
    Check.that(closed.isClosed(), "closed flag");
    Check.thrown(IllegalStateException.class, () -> closed.get("x"));
    Check.thrown(IllegalStateException.class, () -> js.global().set("closed", closed));
    number.close();
    Check.number(4, number.asNumber());

    js.close();
    js.close();
    Check.that(js.isClosed(), "isolate reports closed");

    Check.thrown(IllegalStateException.class, () -> object.get("a"));
    Check.thrown(IllegalStateException.class, object::type);
    Check.thrown(IllegalStateException.class, number::asNumber);
    Check.thrown(IllegalStateException.class, () -> js.eval("1"));
    Check.thrown(IllegalStateException.class, () -> error.value().get("message"));
    Check.equal("Error: late", error.getMessage());
    Check.that(object.toString().startsWith("Value@"), "toString of an inert value");
    object.close();
    error.value().close();
  }

  private static void promisesAndEventLoop() {
    try (Isolate js = Isolate.create()) {
      Value promise = js.promise();
      Check.equal(PromiseState.PENDING, promise.promiseState());
      Check.equal(PromiseState.NOT_A_PROMISE, js.number(1).promiseState());
      Check.thrown(IllegalStateException.class, () -> js.object().resolve(1));

      js.global().set("hostPromise", promise);
      js.eval("globalThis.seen = []; hostPromise.then(v => seen.push(v))");
      promise.resolve("resolved");
      js.runMicrotasks();
      Check.equal("resolved", js.eval("seen.join()").asString());
      Check.equal(PromiseState.FULFILLED, promise.promiseState());
      Check.equal("resolved", promise.promiseResult().asString());

      Value rejected = js.promise();
      rejected.reject(7);
      Check.equal(PromiseState.REJECTED, rejected.promiseState());
      JsException error = Check.thrown(JsException.class, () -> js.await(rejected));
      Check.number(7, error.value().asNumber());

      Check.number(5, js.await(js.number(5)).asNumber());
      Check.equal("plain", js.await("plain").asString());

      Value delayed = js.eval("new Promise(resolve => setTimeout(() => resolve('later'), 10))");
      Check.equal("later", js.await(delayed).asString());

      Value failing = js.eval("(async () => { await null; throw new Error('async failure') })()");
      Check.equal("Error: async failure", Check.thrown(JsException.class, () -> js.await(failing)).getMessage());

      Value hostAsync = js.function("hostAsync", 1, call -> {
        Value pending = call.isolate().promise();
        call.arg(0).call(null, pending);
        return pending;
      });
      js.global().set("hostAsync", hostAsync);
      Value chained = js.eval("hostAsync(p => setTimeout(() => globalThis.settle(p), 5)).then(v => v + '!')");
      js.global().set("settle", js.function("settle", 1, call -> {
        call.arg(0).resolve("from java");
        return null;
      }));
      Check.equal("from java!", js.await(chained).asString());

      js.eval(
        "globalThis.order = [];"
          + "setTimeout(() => order.push('b'), 20);"
          + "setTimeout(() => order.push('a'), 5);"
          + "queueMicrotask(() => order.push('micro'));"
          + "order.push('sync')"
      );
      js.runLoop();
      Check.equal("sync,micro,a,b", js.eval("order.join()").asString());

      js.eval("globalThis.polled = false; setTimeout(() => { polled = true }, 5)");
      long turns = 0;
      while (js.poll()) Check.that(++turns < 100_000_000L, "poll terminates");
      Check.that(js.eval("polled").truthy(), "timer ran under poll");
    }
  }

  private static void modules() {
    try (Isolate js = Isolate.create()) {
      Value counter = js.evalModule(
        "embed/counter.mjs",
        "let count = 0; export function increment() { return ++count } export const label = 'module';"
      );
      Check.equal("module", counter.get("label").asString());
      for (int round = 0; round < 3; round++) counter.callMethod("increment");
      Check.number(4, counter.callMethod("increment").asNumber());

      Value traced = js.evalModule(
        "embed/traced.mjs",
        "export function trace() {\n  return new Error('here').stack\n}"
      );
      String stack = traced.callMethod("trace").asString();
      Check.that(stack.contains("at trace (embed/traced.mjs:2:"), stack);

      Check.thrown(JsException.class, () -> js.evalModule("embed/broken.mjs", "export const = 1"));
      Check.thrown(JsException.class, () -> js.evalModule("bad\0name.mjs", "export {}"));

      js.registerModule("host:library", "export const answer = 42; export default 'host library';");
      Check.thrown(IllegalArgumentException.class, () -> js.registerModule("host:library", "export {}"));

      Value consumer = js.evalModule(
        "embed/consumer.mjs",
        "import text, { answer } from 'host:library'; export const seen = text + ':' + answer;"
      );
      Check.equal("host library:42", consumer.get("seen").asString());

      Check.that(js.importModule("node:path").get("join").isFunction(), "node:path is importable");
      Check.thrown(JsException.class, () -> js.importModule("host:missing"));
    }
  }

  private static final class Sandbox implements ModuleLoader {
    int resolved;
    int loaded;

    @Override
    public Value resolve(Isolate js, String specifier, String referrer) {
      resolved++;
      Check.that(referrer.startsWith("sandbox/"), referrer);
      return switch (specifier) {
        case "./math" -> js.string("app:math");
        case "host:config" -> js.string("app:config");
        case "host:direct" -> {
          Value exports = js.object();
          exports.set("direct", true);
          yield exports;
        }
        case "host:denied" -> throw new JsException("denied by host");
        default -> null;
      };
    }

    @Override
    public Value load(Isolate js, String key) throws IOException {
      loaded++;
      switch (key) {
        case "app:math":
          return js.string("export const square = x => x * x;");
        case "app:config":
          Value config = js.object();
          config.set("limit", 3);
          return config;
        default:
          throw new IOException("unknown key " + key);
      }
    }
  }

  private static void bareIsolateWithLoader() {
    try (Isolate js = Isolate.bare()) {
      Check.that(js.isBare(), "bare flag");
      Check.equal("undefined", js.eval("typeof process").asString());
      Check.number(6, js.eval("[1, 2, 3].map(x => x * 2).at(-1)").asNumber());

      JsException untrusted = Check.thrown(
        JsException.class,
        () -> js.evalModule("sandbox/untrusted.mjs", "import fs from 'node:fs'; export const leaked = fs.readFileSync('/etc/passwd', 'utf8');")
      );
      Check.that(untrusted.value().isError(), "sealed import fails with an error");

      Sandbox sandbox = new Sandbox();
      js.setModuleLoader(sandbox);

      Value main = js.evalModule(
        "sandbox/main.mjs",
        "import { square } from './math'; import config from 'host:config'; export const area = square(config.limit);"
      );
      Check.number(9, main.get("area").asNumber());
      Check.equal(2, sandbox.resolved);
      Check.equal(2, sandbox.loaded);

      JsException denied = Check.thrown(
        JsException.class,
        () -> js.evalModule("sandbox/denied.mjs", "import 'host:denied';")
      );
      Check.equal("Error: denied by host", denied.getMessage());
      Check.equal("denied by host", denied.value().get("message").asString());

      sandbox.resolved = 0;
      sandbox.loaded = 0;
      Value dynamic = js.evalModule(
        "sandbox/dynamic.mjs",
        "export let seen = [];"
          + "import('./math').then(m => seen.push(m.square(4)));"
          + "import('host:unknown').catch(e => seen.push(e.constructor.name));"
      );
      for (int turn = 0; turn < 8; turn++) js.runMicrotasks();

      Value seen = dynamic.get("seen");
      Check.equal(2, seen.length());
      Check.that(js.global().get("JSON").callMethod("stringify", seen).asString().contains("16"), "dynamic import ran");
      Check.equal(2, sandbox.resolved);
      Check.equal(0, sandbox.loaded);

      Value direct = js.evalModule("sandbox/direct.mjs", "import host from 'host:direct'; export const ok = host.direct;");
      Check.equal(Boolean.TRUE, direct.get("ok").asBoolean());

      Check.thrown(JsException.class, () -> js.evalModule("sandbox/missing.mjs", "import 'node:fs';"));

      js.setModuleLoader(null);
      Check.thrown(JsException.class, () -> js.evalModule("sandbox/after.mjs", "import 'host:config2';"));
    }
  }

  private static void uncaughtHandler() {
    try (Isolate js = Isolate.create()) {
      List<Value> promises = new ArrayList<>();
      List<String> messages = new ArrayList<>();

      js.setUncaughtHandler((isolate, promise, reason) -> {
        promises.add(promise);
        messages.add(reason.get("message").asString());
        Check.number(21, isolate.eval("20 + 1").asNumber());
      });

      js.eval("Promise.reject(new Error('oopsie')); 0");
      js.runLoop();
      Check.equal(List.of("oopsie"), messages);
      Check.that(promises.get(0) != null && promises.get(0).isPromise(), "an unhandled rejection passes its promise");

      js.eval("Promise.reject(new Error('caught')).catch(() => {}); 0");
      js.runLoop();
      Check.equal(1, messages.size());

      js.eval("setTimeout(() => { throw new Error('later') }, 0); 0");
      js.runLoop();
      Check.equal(List.of("oopsie", "later"), messages);
      Check.equal(null, promises.get(1));

      js.setUncaughtHandler(null);
      js.eval("Promise.reject(new Error('expected on stderr')); 0");
      js.runLoop();
      Check.equal(2, messages.size());
      Check.number(8, js.eval("4 + 4").asNumber());
    }
  }

  private record Tracked(String label) {}

  private static void externals() {
    Isolate js = Isolate.create();
    try {
      int baseline = js.bindingCount();
      Tracked tracked = new Tracked("wrapped");
      Value external = js.external(tracked);

      Check.that(external.external() == tracked, "payload identity");
      Check.equal("wrapped", external.external(Tracked.class).label());
      Check.equal(null, external.external(String.class));
      Check.equal(null, js.object().external());
      Check.equal(null, js.number(1).external(Tracked.class));
      Check.equal(JsType.OBJECT, external.type());

      js.global().set("wrapped", external);
      js.global().set("labelOf", js.function("labelOf", 1, call -> {
        Tracked found = call.arg(0).external(Tracked.class);
        if (found == null) throw JsException.typeError("not a Tracked");
        return call.isolate().string(found.label());
      }));

      Check.equal("wrapped", js.eval("labelOf(wrapped)").asString());
      Check.thrown(JsException.class, () -> js.eval("labelOf({})"));

      for (int index = 0; index < 8; index++) js.external(new Tracked("temporary")).close();
      Check.equal(baseline + 10, js.bindingCount());
      churn(js);
      Check.that(js.bindingCount() < baseline + 10, "collected externals release their payloads");
      Check.equal("wrapped", js.eval("labelOf(wrapped)").asString());
    } finally {
      js.close();
    }

    Check.equal(0, js.bindingCount());
  }

  private static void valuesDoNotCrossIsolates() {
    try (Isolate first = Isolate.create(); Isolate second = Isolate.create()) {
      Value foreign = second.object();
      Check.thrown(IllegalArgumentException.class, () -> first.object().set("foreign", foreign));
      Check.thrown(IllegalArgumentException.class, () -> first.global().call(null, foreign));
      Check.thrown(IllegalArgumentException.class, () -> first.await(foreign));
      Check.thrown(IllegalArgumentException.class, () -> first.object().strictEquals(foreign));
      Check.equal(null, first.eval("1").external());
      Check.number(3, second.eval("1 + 2").asNumber());
    }
  }

  private static Throwable on(Thread.Builder builder, Check.Action action) throws InterruptedException {
    AtomicReference<Throwable> failure = new AtomicReference<>();
    Thread thread = builder.start(() -> {
      try {
        action.run();
      } catch (Throwable error) {
        failure.set(error);
      }
    });
    thread.join();
    return failure.get();
  }

  private static void threadRules() throws InterruptedException {
    try (Isolate js = Isolate.create()) {
      Value object = js.eval("({ a: 1 })");
      Check.that(js.thread() == Thread.currentThread(), "owner thread");

      Throwable wrong = on(Thread.ofPlatform().name("intruder"), () -> js.eval("1"));
      Check.that(wrong instanceof IllegalStateException, "wrong thread eval: " + wrong);
      Check.that(wrong.getMessage().contains("intruder"), wrong.getMessage());

      Check.that(on(Thread.ofPlatform(), () -> object.get("a")) instanceof IllegalStateException, "wrong thread get");
      Check.that(on(Thread.ofPlatform(), object::type) instanceof IllegalStateException, "wrong thread type");
      Check.that(on(Thread.ofPlatform(), js::close) instanceof IllegalStateException, "wrong thread close");
      Check.that(on(Thread.ofPlatform(), js::collectGarbage) instanceof IllegalStateException, "wrong thread gc");
      Check.that(on(Thread.ofPlatform(), object::toString) == null, "toString is safe anywhere");

      Throwable virtualUse = on(Thread.ofVirtual(), () -> js.eval("1"));
      Check.that(virtualUse instanceof IllegalStateException, "virtual thread use: " + virtualUse);
      Check.that(virtualUse.getMessage().contains("virtual"), virtualUse.getMessage());

      Throwable virtualCreate = on(Thread.ofVirtual(), () -> Isolate.create().close());
      Check.that(virtualCreate instanceof IllegalStateException, "virtual thread create: " + virtualCreate);
      Check.that(virtualCreate.getMessage().contains("virtual"), virtualCreate.getMessage());
      Check.that(on(Thread.ofVirtual(), () -> Isolate.bare().close()) instanceof IllegalStateException, "virtual bare");

      int before = js.handleCount();
      Check.that(on(Thread.ofPlatform(), object::close) == null, "close from another thread is queued");
      Check.equal(before - 1, js.handleCount());
      Check.thrown(IllegalStateException.class, () -> object.get("a"));
      Check.number(2, js.eval("1 + 1").asNumber());
    }
  }

  private static void isolatesRunOnTheirOwnThreads() throws InterruptedException {
    List<Thread> workers = new ArrayList<>();
    List<Throwable> failures = new ArrayList<>();

    for (int index = 0; index < 4; index++) {
      int worker = index;
      Thread thread = Thread.ofPlatform().name("ant-worker-" + worker).start(() -> {
        try (Isolate js = Isolate.create()) {
          int[] calls = {0};
          js.global().set("worker", worker);
          js.global().set("tick", js.function("tick", 1, call -> {
            calls[0]++;
            return call.isolate().number(call.arg(0).toNumber() % (worker + 2));
          }));

          for (int round = 0; round < 3; round++) {
            Value total = js.eval("let t = 0; for (let i = 0; i < 100000; i++) t += i % (worker + 2); t");
            double expected = 0;
            for (int i = 0; i < 100000; i++) expected += i % (worker + 2);
            Check.number(expected, total.asNumber());

            Value viaHost = js.eval("let h = 0; for (let i = 0; i < 2000; i++) h += tick(i); h");
            double hostExpected = 0;
            for (int i = 0; i < 2000; i++) hostExpected += i % (worker + 2);
            Check.number(hostExpected, viaHost.asNumber());
            js.collectGarbage();
          }

          Check.equal(6000, calls[0]);
          Check.equal("later", js.await(js.eval("new Promise(r => setTimeout(() => r('later'), 5))")).asString());
        } catch (Throwable error) {
          synchronized (failures) {
            failures.add(error);
          }
        }
      });
      workers.add(thread);
    }

    for (Thread worker : workers) worker.join();
    synchronized (failures) {
      if (!failures.isEmpty()) throw new AssertionError("worker failed: " + failures.get(0), failures.get(0));
    }
  }

  private static void allocate(Isolate js, int count) {
    for (int index = 0; index < count; index++) {
      Value value = js.eval("({ n: " + index + " })");
      Check.number(index, value.get("n").asNumber());
    }
  }

  private static void cleanerReleasesForgottenValues() throws InterruptedException {
    try (Isolate js = Isolate.create()) {
      Value kept = js.eval("({ kept: true })");
      int baseline = js.handleCount();

      allocate(js, 2000);
      Check.that(js.handleCount() > baseline, "handles are held until the values are collected");

      long deadline = System.nanoTime() + 20_000_000_000L;
      while (js.handleCount() != baseline && System.nanoTime() < deadline) {
        System.gc();
        Thread.sleep(20);
        js.runMicrotasks();
      }

      Check.equal(baseline, js.handleCount());
      churn(js);
      Check.equal(Boolean.TRUE, kept.get("kept").asBoolean());
    }
  }

  private static void deepRecursionIsARangeError() {
    try (Isolate js = Isolate.create()) {
      JsException error = Check.thrown(JsException.class, () -> js.eval("(function f() { return 1 + f() })()"));
      Check.that(error.getMessage().startsWith("RangeError"), error.getMessage());

      js.global().set("bounce", js.function("bounce", 1, call -> call.arg(0).call(null)));
      Value outcome = js.eval(
        "let depth = 0;"
          + "function down() { depth++; return bounce(down) }"
          + "try { down(); 'returned' } catch (e) { e.constructor.name }"
      );
      Check.that(!"returned".equals(outcome.asString()), "host recursion ends in an exception: " + outcome);
      Check.number(2, js.eval("1 + 1").asNumber());
    }
  }

  private static void isolateArguments() {
    try (Isolate js = Isolate.create("ant", "script.js", "--flag")) {
      Check.equal("--flag", js.eval("process.argv[process.argv.length - 1]").asString());
    }
    Check.thrown(IllegalArgumentException.class, () -> Isolate.create("bad\0arg"));
  }

  private static Isolate interruptible() {
    return Isolate.create(new Isolate.Options().interruptible());
  }

  private static JsException interrupted(Isolate js, Check.Action action) throws InterruptedException {
    Thread watchdog = Thread.ofPlatform().name("watchdog").start(() -> {
      try {
        Thread.sleep(30);
      } catch (InterruptedException error) {
        Thread.currentThread().interrupt();
      }
      js.interrupt();
    });

    try {
      JsException error = Check.thrown(JsException.class, action);
      Check.that(error.isInterrupt(), "expected an interrupt but caught " + error);
      return error;
    } finally {
      watchdog.join();
    }
  }

  private static void interruptStopsRunningScripts() throws InterruptedException {
    try (Isolate js = interruptible()) {
      Check.that(js.isInterruptible(), "interruptible");
      Check.that(!js.isBare(), "not bare");

      JsException error = interrupted(js, () -> js.eval("while (true) {}"));
      Check.that(error.getMessage().contains("Script execution interrupted"), error.getMessage());
      Check.that(error.isThrown(), "an interrupt carries its value");
      Check.number(2, js.eval("1 + 1").asNumber());

      interrupted(js, () -> js.eval(
        "for (;;) { try { for (;;) {} } catch {} finally { globalThis.ranFinally = true } }"
      ));
      interrupted(js, () -> js.eval("function step(i) { return i + 1 } let total = 0; for (;;) total = step(total);"));
      Check.number(3, js.eval("[1, 2, 3].length").asNumber());

      Value spin = js.eval("(function spin() { for (;;) {} })");
      interrupted(js, () -> spin.call(null));
      interrupted(js, () -> js.evalModule("embed/spin.mjs", "for (;;) {}"));

      js.eval("Promise.resolve().then(() => { for (;;) {} }); 0");
      Thread watchdog = Thread.ofPlatform().start(js::interrupt);
      js.runMicrotasks();
      watchdog.join();
      js.clearInterrupt();
      Check.number(4, js.eval("2 + 2").asNumber());

      JsException plain = Check.thrown(JsException.class, () -> js.eval("throw new Error('plain')"));
      Check.that(!plain.isInterrupt(), "an ordinary error is not an interrupt");
      Check.that(!JsException.of(js.eval("new Error('made')")).isInterrupt(), "a wrapped error is not an interrupt");
      Check.that(!JsException.typeError("host").isInterrupt(), "a host error is not an interrupt");
    }
  }

  private static void pendingInterrupts() {
    try (Isolate js = interruptible()) {
      js.interrupt();
      JsException error = Check.thrown(JsException.class, () -> js.eval("for (;;) {}"));
      Check.that(error.isInterrupt(), "a pending interrupt stops the next script");
      Check.number(6, js.eval("let a = 0; for (let i = 0; i < 4; i++) a += i; a").asNumber());

      js.interrupt();
      js.clearInterrupt();
      Check.number(45, js.eval("let n = 0; for (let i = 0; i < 10; i++) n += i; n").asNumber());
    }
  }

  private static void interruptNeedsAnInterruptibleIsolate() throws InterruptedException {
    try (Isolate js = Isolate.create()) {
      Check.that(!js.isInterruptible(), "create() is not interruptible");
      js.interrupt();
      Check.that(on(Thread.ofPlatform(), js::interrupt) == null, "interrupt is safe from another thread");
      Check.number(45, js.eval("let n = 0; for (let i = 0; i < 10; i++) n += i; n").asNumber());
      js.clearInterrupt();
      Check.thrown(IllegalStateException.class, () -> js.eval("1", Duration.ofSeconds(1)));
      Check.that(on(Thread.ofPlatform(), js::clearInterrupt) instanceof IllegalStateException, "clear is owner only");
    }

    try (Isolate js = Isolate.bare()) {
      Check.that(!js.isInterruptible(), "bare() is not interruptible");
      js.interrupt();
      Check.number(10, js.eval("let b = 0; for (let i = 0; i < 5; i++) b += i; b").asNumber());
    }

    try (Isolate js = Isolate.create(new Isolate.Options().bare().interruptible())) {
      Check.that(js.isBare() && js.isInterruptible(), "bare and interruptible");
      Check.equal("undefined", js.eval("typeof process").asString());
      interrupted(js, () -> js.eval("for (;;) {}"));
      Check.number(2, js.eval("1 + 1").asNumber());
    }

    try (Isolate js = Isolate.create(new Isolate.Options().interruptible().args("ant", "script.js", "--flag"))) {
      Check.equal("--flag", js.eval("process.argv[process.argv.length - 1]").asString());
      Check.that(js.isInterruptible() && !js.isBare(), "options with arguments");
    }

    Check.thrown(NullPointerException.class, () -> Isolate.create((Isolate.Options) null));
    Check.thrown(IllegalArgumentException.class, () -> Isolate.create(new Isolate.Options().args("bad\0arg")));
  }

  private static void interruptAfterCloseDoesNothing() throws InterruptedException {
    Isolate closed = interruptible();
    closed.close();
    closed.interrupt();
    Check.that(on(Thread.ofPlatform(), closed::interrupt) == null, "interrupt after close from another thread");
    Check.that(on(Thread.ofVirtual(), closed::interrupt) == null, "interrupt after close from a virtual thread");
    Check.thrown(IllegalStateException.class, closed::clearInterrupt);

    for (int round = 0; round < 40; round++) {
      Isolate js = interruptible();
      AtomicBoolean stop = new AtomicBoolean();
      AtomicBoolean started = new AtomicBoolean();
      AtomicReference<Throwable> failure = new AtomicReference<>();

      Thread hammer = Thread.ofPlatform().start(() -> {
        try {
          while (!stop.get()) {
            js.interrupt();
            started.set(true);
          }
        } catch (Throwable error) {
          failure.set(error);
        }
      });

      while (!started.get()) Thread.onSpinWait();
      try {
        js.eval("let h = 0; for (let i = 0; i < 1000; i++) h += i; h");
      } catch (JsException error) {
        Check.that(error.isInterrupt(), "only an interrupt may stop the script: " + error);
      }

      js.close();
      Thread.sleep(1);
      stop.set(true);
      hammer.join();
      Check.that(failure.get() == null, "interrupt racing close: " + failure.get());
    }
  }

  private static void heapLimit() {
    try (Isolate js = Isolate.create(new Isolate.Options().heapLimit(64L << 20))) {
      JsException error = Check.thrown(
        JsException.class,
        () -> js.eval("(() => { const keep = []; for (;;) keep.push(new Array(1024).fill(0)) })()")
      );
      Check.that(error.isInterrupt(), "a heap limit stop is an interrupt: " + error);
      Check.that(error.isHeapLimitExceeded(), "a heap limit stop reports itself: " + error);
      Check.equal("ERR_HEAP_LIMIT_EXCEEDED", error.value().get("code").asString());
      Check.number(2, js.eval("1 + 1").asNumber());

      JsException caught = Check.thrown(JsException.class, () -> js.eval(
        "(() => { const keep = []; try { for (;;) keep.push([keep.length]) } catch { globalThis.caught = true } })()"
      ));
      Check.that(caught.isHeapLimitExceeded(), "try/catch cannot swallow a heap limit stop: " + caught);
      Check.that(js.eval("globalThis.caught").isUndefined(), "the script caught the heap limit stop");
      Check.number(2, js.eval("1 + 1").asNumber());
    }

    try (Isolate js = interruptible()) {
      js.interrupt();
      JsException error = Check.thrown(JsException.class, () -> js.eval("for (;;) {}"));
      Check.that(error.isInterrupt() && !error.isHeapLimitExceeded(), "a plain interrupt is not a heap limit stop");
      Check.that(!JsException.typeError("host").isHeapLimitExceeded(), "a host error is not a heap limit stop");
    }

    Check.thrown(IllegalArgumentException.class, () -> new Isolate.Options().heapLimit(-1));
  }

  private static void evalWithTimeout() {
    try (Isolate js = interruptible()) {
      long started = System.nanoTime();
      JsException error = Check.thrown(JsException.class, () -> js.eval("for (;;) {}", Duration.ofMillis(50)));
      long elapsed = (System.nanoTime() - started) / 1_000_000;
      Check.that(error.isInterrupt(), "a timeout is an interrupt: " + error);
      Check.that(elapsed >= 40 && elapsed < 20_000, "timeout fired after " + elapsed + "ms");
      Check.number(2, js.eval("1 + 1").asNumber());

      Check.number(42, js.eval("6 * 7", Duration.ofSeconds(30)).asNumber());
      Check.number(42, js.eval("6 * 7", Duration.ofSeconds(Long.MAX_VALUE)).asNumber());
      Check.that(
        Check.thrown(JsException.class, () -> js.eval("for (;;) {}", Duration.ZERO)).isInterrupt(), "zero timeout"
      );
      Check.that(
        Check.thrown(JsException.class, () -> js.eval("for (;;) {}", Duration.ofMillis(-5))).isInterrupt(),
        "negative timeout"
      );

      JsException plain = Check.thrown(JsException.class, () -> js.eval("throw new TypeError('x')", Duration.ofSeconds(30)));
      Check.that(!plain.isInterrupt(), "a script error inside a timeout is not an interrupt");
      Check.thrown(NullPointerException.class, () -> js.eval("1", null));

      for (int round = 0; round < 300; round++) {
        try {
          js.eval("let s = 0; for (let i = 0; i < 20000; i++) s += i; s", Duration.ofNanos(round * 2_000L));
        } catch (JsException late) {
          Check.that(late.isInterrupt(), "only the timeout may stop the script: " + late);
        }
        Check.number(190, js.eval("let q = 0; for (let i = 0; i < 20; i++) q += i; q").asNumber());
      }

      js.interrupt();
      Check.number(1, js.eval("1", Duration.ofSeconds(30)).asNumber());
      Check.that(
        Check.thrown(JsException.class, () -> js.eval("for (;;) {}")).isInterrupt(),
        "a timed call that did not fire leaves a requested interrupt pending"
      );
      Check.number(2, js.eval("1 + 1").asNumber());
    }
  }

  private static void hostFunctionsCannotSwallowAnInterrupt() throws InterruptedException {
    try (Isolate js = interruptible()) {
      boolean[] inner = {false};
      int[] calls = {0};

      js.global().set("spin", js.function("spin", 0, call -> {
        calls[0]++;
        try {
          call.isolate().eval("for (;;) {}");
        } catch (JsException error) {
          inner[0] = error.isInterrupt();
        }
        return call.isolate().number(1);
      }));

      interrupted(js, () -> js.eval("spin(); globalThis.afterSpin = true"));
      Check.that(inner[0], "the nested call saw the interrupt");
      Check.equal(1, calls[0]);
      Check.that(js.eval("globalThis.afterSpin").isUndefined(), "the outer script stopped");

      inner[0] = false;
      interrupted(js, () -> js.eval("try { spin() } catch {} globalThis.afterSpin = true"));
      Check.that(inner[0], "the nested call saw the second interrupt");
      Check.that(js.eval("globalThis.afterSpin").isUndefined(), "try/catch around the host call does not help");

      js.global().set("slow", js.function("slow", 0, call -> {
        try {
          return call.isolate().eval("for (;;) {}", Duration.ofMillis(30));
        } catch (JsException error) {
          inner[0] = error.isInterrupt();
          return null;
        }
      }));

      inner[0] = false;
      JsException outer = Check.thrown(JsException.class, () -> js.eval("slow(); globalThis.afterSlow = true"));
      Check.that(outer.isInterrupt() && inner[0], "a nested timeout ends the whole script");
      Check.that(js.eval("globalThis.afterSlow").isUndefined(), "the outer script stopped after the timeout");
      Check.number(2, js.eval("1 + 1").asNumber());
    }
  }

  static {
    TESTS.put("values round trip", EmbedTest::valuesRoundTrip);
    TESTS.put("objects and arrays", EmbedTest::objectsAndArrays);
    TESTS.put("errors carry the thrown value", EmbedTest::errorsCarryTheThrownValue);
    TESTS.put("host functions", EmbedTest::hostFunctions);
    TESTS.put("callables are released with their function", EmbedTest::callablesAreReleasedWithTheirFunction);
    TESTS.put("stored values survive collection", EmbedTest::storedValuesSurviveCollection);
    TESTS.put("values are inert after close", EmbedTest::valuesAreInertAfterClose);
    TESTS.put("promises and event loop", EmbedTest::promisesAndEventLoop);
    TESTS.put("modules", EmbedTest::modules);
    TESTS.put("bare isolate with loader", EmbedTest::bareIsolateWithLoader);
    TESTS.put("uncaught handler", EmbedTest::uncaughtHandler);
    TESTS.put("externals", EmbedTest::externals);
    TESTS.put("values do not cross isolates", EmbedTest::valuesDoNotCrossIsolates);
    TESTS.put("thread rules", EmbedTest::threadRules);
    TESTS.put("isolates run on their own threads", EmbedTest::isolatesRunOnTheirOwnThreads);
    TESTS.put("cleaner releases forgotten values", EmbedTest::cleanerReleasesForgottenValues);
    TESTS.put("deep recursion is a RangeError", EmbedTest::deepRecursionIsARangeError);
    TESTS.put("isolate arguments", EmbedTest::isolateArguments);
    TESTS.put("interrupt stops running scripts", EmbedTest::interruptStopsRunningScripts);
    TESTS.put("pending interrupts", EmbedTest::pendingInterrupts);
    TESTS.put("interrupt needs an interruptible isolate", EmbedTest::interruptNeedsAnInterruptibleIsolate);
    TESTS.put("interrupt after close does nothing", EmbedTest::interruptAfterCloseDoesNothing);
    TESTS.put("heap limit", EmbedTest::heapLimit);
    TESTS.put("eval with a timeout", EmbedTest::evalWithTimeout);
    TESTS.put("host functions cannot swallow an interrupt", EmbedTest::hostFunctionsCannotSwallowAnInterrupt);
  }

  public static void main(String[] args) {
    String filter = args.length > 0 ? args[0] : "";
    int rounds = args.length > 1 ? Integer.parseInt(args[1]) : 1;
    int passed = 0;
    int failed = 0;

    for (int round = 0; round < rounds; round++) {
      for (Map.Entry<String, Check.Action> test : TESTS.entrySet()) {
        if (!test.getKey().contains(filter)) continue;

        try {
          test.getValue().run();
          passed++;
          System.out.println("ok   " + test.getKey());
        } catch (Throwable error) {
          failed++;
          System.out.println("FAIL " + test.getKey());
          error.printStackTrace(System.out);
        }
      }
    }

    System.out.println();
    System.out.println(passed + " passed, " + failed + " failed");
    System.exit(failed == 0 && passed > 0 ? 0 : 1);
  }
}
