import dev.ant.embed.Isolate;
import dev.ant.embed.JsException;
import dev.ant.embed.ModuleLoader;
import dev.ant.embed.Value;
import java.time.Duration;
import java.util.ArrayList;
import java.util.List;

public final class Example {
  private Example() {}

  private static void header(int number, String title) {
    System.out.println();
    System.out.println("════════════════════════════════════════════════════════════");
    System.out.println("  Example " + number + ": " + title);
    System.out.println("────────────────────────────────────────────────────────────");
    System.out.println();
  }

  private static void expect(boolean condition, String what) {
    if (!condition) throw new IllegalStateException("unexpected result: " + what);
  }

  private static void basicEval() {
    header(1, "Basic Evaluation");
    try (Isolate js = Isolate.create()) {
      Value result = js.eval("1 + 2 * 3");
      System.out.println("  Result: " + result);
      System.out.println("  Engine: " + Isolate.version());
      expect(result.asNumber() == 7.0, "1 + 2 * 3");
    }
  }

  private static void hostFunctions() {
    header(2, "Java Functions");
    try (Isolate js = Isolate.create()) {
      Value global = js.global();

      global.set("add", js.function("add", 2, call -> {
        Double a = call.arg(0).asNumber();
        Double b = call.arg(1).asNumber();
        if (a == null || b == null) throw JsException.typeError("add() expects two numbers");
        return call.isolate().number(a + b);
      }));

      global.set("greet", js.function("greet", 1, call -> {
        String name = call.arg(0).asString();
        if (name == null) throw JsException.typeError("greet() expects a string");
        return call.isolate().string("Hello, " + name + "!");
      }));

      int[] calls = {0};
      global.set("createPoint", js.function("createPoint", 2, call -> {
        calls[0]++;
        Value point = call.isolate().object();
        point.set("x", call.arg(0));
        point.set("y", call.arg(1));
        return point;
      }));

      Value sum = js.eval("add(10, 32)");
      Value greeting = js.eval("greet('World')");
      Value distance = js.eval("let p = createPoint(3, 4); p.x * p.x + p.y * p.y");
      Value rejected = js.eval("try { add('one', 2) } catch (e) { e.constructor.name + ': ' + e.message }");

      System.out.println("  add(10, 32) = " + sum);
      System.out.println("  greet('World') = " + greeting);
      System.out.println("  distance² = " + distance);
      System.out.println("  add('one', 2) -> " + rejected);
      System.out.println("  createPoint was called " + calls[0] + " time(s)");

      expect(sum.asNumber() == 42.0, "add");
      expect("Hello, World!".equals(greeting.asString()), "greet");
      expect(distance.asNumber() == 25.0, "distance");
      expect("TypeError: add() expects two numbers".equals(rejected.asString()), "error mapping");
      expect(calls[0] == 1, "call count");
    }
  }

  private static void objectsAndArrays() {
    header(3, "Objects and Arrays");
    try (Isolate js = Isolate.create()) {
      Value global = js.global();

      Value config = js.object();
      config.set("debug", true);
      config.set("version", 1.0);
      config.set("name", "MyApp");
      global.set("config", config);

      Value numbers = js.array();
      for (int n : new int[] {10, 20, 30}) numbers.push(n);
      global.set("numbers", numbers);

      Value summary = js.eval("config.name + ' v' + config.version + ' - sum: ' + numbers.reduce((a, b) => a + b, 0)");
      System.out.println("  Result: " + summary);
      System.out.println("  config keys: " + config.keys());
      System.out.println("  numbers[1]: " + numbers.get(1));
      System.out.println("  inspect: " + config.inspect());

      expect("MyApp v1 - sum: 60".equals(summary.asString()), "summary");
      expect(config.keys().equals(List.of("debug", "version", "name")), "keys");
      expect(numbers.get(1).asNumber() == 20.0, "index");
    }
  }

  private static void errorHandling() {
    header(4, "Error Handling");
    try (Isolate js = Isolate.create()) {
      for (String source : new String[] {"let x = {", "undefinedVariable + 1", "throw { code: 42 }", "null.property"}) {
        try {
          Value value = js.eval(source);
          throw new IllegalStateException("unexpected success: " + value);
        } catch (JsException error) {
          System.out.println(String.format("  %-24s -> %s", source, error.getMessage()));
        }
      }

      try {
        js.eval("throw new RangeError('too far')");
        throw new IllegalStateException("unexpected success");
      } catch (JsException error) {
        Value thrown = error.value();
        System.out.println("  thrown name: " + thrown.get("name") + ", message: " + thrown.get("message"));
        expect("RangeError".equals(thrown.get("name").asString()), "thrown name");
      }
    }
  }

  private static void callJsFromJava() {
    header(5, "Calling JS from Java");
    try (Isolate js = Isolate.create()) {
      Value module = js.evalModule(
        "embed/call.mjs",
        "export function multiply(a, b) { return a * b }\n"
          + "export function formatName(first, last) { return last + ', ' + first }\n"
          + "export class Counter { count = 0; increment() { return ++this.count } }"
      );

      Value product = module.get("multiply").call(null, 6, 7);
      System.out.println("  multiply(6, 7) = " + product);

      Value name = module.callMethod("formatName", "John", "Doe");
      System.out.println("  formatName('John', 'Doe') = " + name);

      Value counter = module.get("Counter").construct();
      for (int round = 0; round < 3; round++) counter.callMethod("increment");
      System.out.println("  counter.count = " + counter.get("count"));

      expect(product.asNumber() == 42.0, "multiply");
      expect("Doe, John".equals(name.asString()), "formatName");
      expect(counter.get("count").asNumber() == 3.0, "counter");
    }
  }

  private static void rootedValues() {
    header(6, "Values Survive Garbage Collection");
    try (Isolate js = Isolate.create()) {
      List<Value> kept = new ArrayList<>();
      for (int index = 0; index < 1000; index++) {
        kept.add(js.eval("({ index: " + index + ", label: 'item-' + " + index + " })"));
      }

      js.eval("for (let i = 0; i < 200000; i++) ({ junk: [i, 'x' + i] })");
      js.collectGarbage();

      Value label = kept.get(999).get("label");
      System.out.println("  kept " + kept.size() + " objects, last label: " + label);
      expect("item-999".equals(label.asString()), "last label");
    }
  }

  private static void asyncAndEventLoop() {
    header(7, "Async & Event Loop");
    try (Isolate js = Isolate.create()) {
      Value module = js.evalModule(
        "embed/async.mjs",
        "export const results = [];\n"
          + "setTimeout(() => results.push('timer 1 (50ms)'), 50);\n"
          + "setTimeout(() => results.push('timer 2 (10ms)'), 10);\n"
          + "Promise.resolve('promise 1').then(v => results.push(v));\n"
          + "queueMicrotask(() => results.push('microtask'));\n"
          + "results.push('sync');\n"
          + "export const later = () => new Promise(resolve => setTimeout(() => resolve('awaited'), 5));"
      );

      Value awaited = js.await(module.callMethod("later"));
      System.out.println("  await(): " + awaited);
      expect("awaited".equals(awaited.asString()), "await");

      js.runLoop();
      System.out.println("  Execution order:");
      List<Value> results = module.get("results").toList();
      for (int index = 0; index < results.size(); index++) {
        System.out.println("    " + (index + 1) + ". " + results.get(index));
      }
      expect(results.size() == 5, "five results");
      expect("sync".equals(results.get(0).asString()), "sync first");
      expect("timer 1 (50ms)".equals(results.get(4).asString()), "slow timer last");

      Value promise = js.promise();
      js.global().set("hostPromise", promise);
      js.eval("hostPromise.then(v => { globalThis.delivered = v })");
      promise.resolve("a value from Java");
      js.runMicrotasks();
      System.out.println("  host promise resolved with " + js.eval("delivered"));
      expect("a value from Java".equals(js.eval("delivered").asString()), "host promise");
    }
  }

  private static final class Sandbox implements ModuleLoader {
    @Override
    public Value resolve(Isolate js, String specifier, String referrer) {
      System.out.println("  resolve: '" + specifier + "' from " + referrer);
      return switch (specifier) {
        case "./math" -> js.string("app:math");
        case "node:fs" -> js.string("app:fs");
        case "host:config" -> js.string("app:config");
        default -> null;
      };
    }

    @Override
    public Value load(Isolate js, String key) {
      System.out.println("  load:    " + key);
      switch (key) {
        case "app:math":
          return js.string("export const square = x => x * x;");
        case "app:fs":
          return js.string("export function readFileSync() { throw new Error('no filesystem in the sandbox') }");
        case "app:config":
          Value config = js.object();
          config.set("tenant", "acme");
          config.set("limit", 3);
          return config;
        default:
          throw new JsException("Cannot load '" + key + "'");
      }
    }
  }

  private static void sandboxedModules() {
    header(8, "Sandboxed Modules");
    try (Isolate js = Isolate.bare()) {
      try {
        js.evalModule(
          "sandbox/untrusted.mjs",
          "import fs from 'node:fs'; export const leaked = fs.readFileSync('/etc/passwd', 'utf8');"
        );
        throw new IllegalStateException("a bare isolate imported node:fs");
      } catch (JsException denied) {
        System.out.println("  No loader:   " + denied.getMessage());
        System.out.println();
      }

      js.setModuleLoader(new Sandbox());

      Value module = js.evalModule(
        "sandbox/main.mjs",
        "import { square } from './math';\n"
          + "import config from 'host:config';\n"
          + "import { readFileSync } from 'node:fs';\n"
          + "export const area = square(config.limit);\n"
          + "export const tenant = config.tenant;\n"
          + "export let fsError;\n"
          + "try { readFileSync('/etc/passwd') } catch (e) { fsError = e.message }"
      );

      System.out.println();
      System.out.println("  area:        " + module.get("area"));
      System.out.println("  tenant:      " + module.get("tenant"));
      System.out.println("  node:fs:     " + module.get("fsError"));

      expect(module.get("area").asNumber() == 9.0, "area");
      expect("acme".equals(module.get("tenant").asString()), "tenant");
      expect("no filesystem in the sandbox".equals(module.get("fsError").asString()), "fs shim");
    }
  }

  private static void stoppingAScript() {
    header(9, "Stopping a Script");
    try (Isolate js = Isolate.create(new Isolate.Options().interruptible())) {
      try {
        js.eval("try { for (;;) {} } catch { globalThis.swallowed = true }", Duration.ofMillis(50));
        throw new IllegalStateException("the loop returned");
      } catch (JsException error) {
        System.out.println("  Timed out:   " + error.getMessage() + " (interrupt: " + error.isInterrupt() + ")");
        expect(error.isInterrupt(), "timeout is an interrupt");
      }

      Value after = js.eval("typeof swallowed + ', ' + (20 + 22)");
      System.out.println("  Afterwards:  " + after);
      expect("undefined, 42".equals(after.asString()), "usable after an interrupt");

      Thread watchdog = Thread.ofPlatform().daemon().start(() -> {
        try {
          Thread.sleep(50);
        } catch (InterruptedException ignored) {
          return;
        }
        js.interrupt();
      });

      try {
        js.eval("globalThis.spins = 0; for (;;) spins++");
        throw new IllegalStateException("the loop returned");
      } catch (JsException error) {
        System.out.println("  interrupt(): stopped after " + js.eval("spins") + " iterations");
        expect(error.isInterrupt(), "interrupt from another thread");
      }

      try {
        watchdog.join();
      } catch (InterruptedException ignored) {
        Thread.currentThread().interrupt();
      }
    }
  }

  public static void main(String[] args) {
    try {
      basicEval();
      hostFunctions();
      objectsAndArrays();
      errorHandling();
      callJsFromJava();
      rootedValues();
      asyncAndEventLoop();
      sandboxedModules();
      stoppingAScript();
    } catch (Throwable error) {
      error.printStackTrace();
      System.exit(1);
    }
  }
}
