#include <ant.hpp>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

void header(int number, const char *title) {
  std::printf("\n============================================================\n");
  std::printf("  Example %d: %s\n", number, title);
  std::printf("------------------------------------------------------------\n\n");
}

void expect(bool ok, const char *what) {
  if (ok) return;
  throw std::runtime_error(std::string("unexpected result: ") + what);
}

void basic_evaluation() {
  header(1, "Basic Evaluation");
  ant::Isolate isolate;

  ant::Value result = isolate.eval("1 + 2 * 3");
  std::printf("  1 + 2 * 3 = %g\n", result.as_number());
  expect(result.as_number() == 7, "1 + 2 * 3");

  std::string greeting = isolate.eval("`ant ${typeof globalThis}`").to_string();
  std::printf("  template   = %s\n", greeting.c_str());
  std::printf("  version    = %s\n", std::string(ant::Isolate::version()).c_str());
}

void host_functions() {
  header(2, "Host Functions");
  ant::Isolate isolate;
  ant::Value global = isolate.global();

  int calls = 0;
  std::string salutation = "Hello";

  global.set("add", isolate.function("add", 2, [&calls](const ant::CallInfo &info) -> ant::Value {
    calls++;
    if (info.size() < 2 || !info[0].is_number() || !info[1].is_number())
      throw ant::Exception(info.isolate().error(ant::ErrorKind::Type, "add() expects two numbers"));
    return info.isolate().number(info[0].as_number() + info[1].as_number());
  }));

  global.set("greet", isolate.function("greet", 1, [salutation](const ant::CallInfo &info) -> ant::Value {
    return info.isolate().string(salutation + ", " + info[0].to_string() + "!");
  }));

  global.set("createPoint", isolate.function("createPoint", 2, [](const ant::CallInfo &info) -> ant::Value {
    ant::Value point = info.isolate().object();
    point.set("x", info[0]);
    point.set("y", info[1]);
    return point;
  }));

  std::printf("  add(10, 32)     = %g\n", isolate.eval("add(10, 32)").as_number());
  std::printf("  greet('World')  = %s\n", isolate.eval("greet('World')").to_string().c_str());
  std::printf("  distance^2      = %g\n", isolate.eval("let p = createPoint(3, 4); p.x * p.x + p.y * p.y").as_number());
  std::printf("  host calls seen = %d\n", calls);
  expect(calls == 1, "host call count");
}

void objects_and_arrays() {
  header(3, "Objects and Arrays");
  ant::Isolate isolate;

  ant::Value config = isolate.object();
  config.set("debug", true);
  config.set("version", 1.5);
  config.set("name", "MyApp");
  isolate.global().set("config", config);

  ant::Value numbers = isolate.array();
  for (int value : {10, 20, 30}) numbers.push(value);
  isolate.global().set("numbers", numbers);

  ant::Value summary = isolate.eval("config.name + ' v' + config.version + ' - sum: ' + numbers.reduce((a, b) => a + b, 0)");
  std::printf("  summary: %s\n", summary.to_string().c_str());
  expect(summary.string_view() == "MyApp v1.5 - sum: 60", "summary");

  ant::Value person = isolate.eval("({ name: 'Alice', age: 30, city: 'NYC' })");
  std::printf("  properties:\n");
  for (const std::string &key : person.keys())
    std::printf("    %s = %s\n", key.c_str(), person[key].to_string().c_str());
}

void error_handling() {
  header(4, "Error Handling");
  ant::Isolate isolate;

  isolate.global().set("fail", isolate.function("fail", [](const ant::CallInfo &) -> ant::Value {
    throw std::runtime_error("a C++ exception became a JS Error");
  }));

  const char *sources[] = {
    "let x = {",
    "undefinedVariable + 1",
    "null.property",
    "throw 42",
    "fail()",
  };

  int caught = 0;
  for (const char *source : sources) {
    try {
      isolate.eval(source);
    } catch (const ant::Exception &error) {
      caught++;
      std::string name = error.value().is_error() ? error.value()["name"].to_string() : "(not an Error)";
      std::printf("  %-22s -> %s: %s\n", source, name.c_str(), error.what());
    }
  }
  expect(caught == 5, "every source throws");

  ant::Value handled = isolate.eval("try { fail() } catch (e) { 'JS caught: ' + e.message }");
  std::printf("  %s\n", handled.to_string().c_str());
}

void calling_js() {
  header(5, "Calling JS from C++");
  ant::Isolate isolate;

  ant::Value module = isolate.eval_module(
    "example/functions.mjs",
    "export function multiply(a, b) { return a * b }"
    "export function formatName(first, last) { return last + ', ' + first }"
    "export class Counter { constructor(start) { this.n = start } next() { return ++this.n } }"
  );

  ant::Value product = module["multiply"](6, 7);
  ant::Value name = module["formatName"]("John", "Doe");
  ant::Value counter = module["Counter"].construct(10);
  ant::Value next = counter["next"].call(counter);

  std::printf("  multiply(6, 7)            = %g\n", product.as_number());
  std::printf("  formatName('John', 'Doe') = %s\n", name.to_string().c_str());
  std::printf("  new Counter(10).next()    = %g\n", next.as_number());
  expect(product.as_number() == 42 && next.as_number() == 11, "calls into JS");
}

void stateful_module() {
  header(6, "Stateful Module");
  ant::Isolate isolate;

  isolate.register_module("host:settings", "export const step = 5;");

  ant::Value session = isolate.eval_module(
    "example/session.mjs",
    "import { step } from 'host:settings';"
    "let counter = 0;"
    "export function increment() { counter += step; return counter }"
    "export function getCount() { return counter }"
  );

  ant::Value increment = session["increment"];
  for (int i = 0; i < 3; i++) increment();

  double count = session["getCount"]().as_number();
  std::printf("  final count: %g\n", count);
  expect(count == 15, "module state");
}

void async_event_loop() {
  header(7, "Async and Event Loop");
  ant::Isolate isolate;

  std::vector<std::string> log;
  isolate.global().set("record", isolate.function("record", 1, [&log](const ant::CallInfo &info) -> ant::Value {
    log.push_back(info[0].to_string());
    return {};
  }));

  isolate.eval(
    "setTimeout(() => record('timer 1 (50ms)'), 50);"
    "setTimeout(() => record('timer 2 (10ms)'), 10);"
    "Promise.resolve('promise').then(record);"
    "queueMicrotask(() => record('microtask'));"
    "record('sync');"
  );
  isolate.run_loop();

  std::printf("  execution order:\n");
  for (std::size_t i = 0; i < log.size(); i++) std::printf("    %zu. %s\n", i + 1, log[i].c_str());
  expect(log.size() == 5 && log.front() == "sync" && log.back() == "timer 1 (50ms)", "event loop order");

  ant::Value delayed = isolate.eval("new Promise(resolve => setTimeout(() => resolve('awaited from C++'), 20))");
  std::printf("  await: %s\n", isolate.await(delayed).to_string().c_str());

  ant::Value deferred = isolate.promise();
  isolate.global().set("deferred", deferred);
  ant::Value chained = isolate.eval("deferred.then(v => v * 2)");
  deferred.resolve(21);
  std::printf("  host-resolved promise: %g\n", isolate.await(chained).as_number());
}

void rooted_values() {
  header(8, "Values in Containers across GC");
  ant::Isolate isolate;

  std::vector<ant::Value> listeners;
  isolate.global().set("subscribe", isolate.function("subscribe", 1, [&listeners](const ant::CallInfo &info) -> ant::Value {
    listeners.push_back(info[0]);
    return info.isolate().number(static_cast<double>(listeners.size()));
  }));

  isolate.eval(
    "for (let i = 0; i < 4; i++) {"
    "  const state = { id: i, hits: 0 };"
    "  subscribe(event => { state.hits++; return 'listener ' + state.id + ' got ' + event });"
    "}"
  );

  isolate.eval("for (let i = 0; i < 200000; i++) ({ junk: [i, 'x' + i] })");
  isolate.collect_garbage();

  for (const ant::Value &listener : listeners) std::printf("  %s\n", listener("ping").to_string().c_str());
  expect(listeners.size() == 4, "listener count");
}

struct Database {
  explicit Database(std::string name) : name(std::move(name)) {}
  ~Database() { std::printf("  ~Database(%s) after %d queries\n", name.c_str(), queries); }
  std::string name;
  int queries = 0;
};

void externals() {
  header(9, "Externals");
  ant::Isolate isolate;

  isolate.global().set("db", isolate.make_external<Database>("main"));
  isolate.global().set("query", isolate.function("query", 2, [](const ant::CallInfo &info) -> ant::Value {
    Database *database = info[0].external_data<Database>();
    if (!database) throw ant::Exception(info.isolate().error(ant::ErrorKind::Type, "query() expects a Database"));
    database->queries++;
    return info.isolate().string(database->name + " <- " + info[1].to_string());
  }));

  std::printf("  %s\n", isolate.eval("query(db, 'select 1')").to_string().c_str());
  std::printf("  %s\n", isolate.eval("try { query({}, 'x') } catch (e) { e.message }").to_string().c_str());
}

void sandboxed_modules() {
  header(10, "Sandboxed Modules");

  ant::Options options;
  options.bare = true;
  ant::Isolate isolate(options);

  try {
    isolate.eval_module("sandbox/untrusted.mjs", "import fs from 'node:fs'; export const leaked = fs.readFileSync('/etc/passwd');");
    expect(false, "node:fs must not load in a bare isolate");
  } catch (const ant::Exception &error) {
    std::printf("  no loader:  %s\n\n", error.what());
  }

  isolate.set_module_loader(
    [&](std::string_view specifier, std::string_view referrer) -> ant::Value {
      std::printf("  resolve: '%s' from %s\n", std::string(specifier).c_str(), std::string(referrer).c_str());
      if (specifier == "./math") return isolate.string("app:math");
      if (specifier == "node:fs") return isolate.string("app:fs");
      if (specifier == "host:config") return isolate.string("app:config");
      return {};
    },
    [&](std::string_view key) -> ant::Value {
      std::printf("  load:    %s\n", std::string(key).c_str());
      if (key == "app:math") return isolate.string("export const square = x => x * x;");
      if (key == "app:fs")
        return isolate.string("export function readFileSync() { throw new Error('no filesystem in the sandbox') }");

      if (key == "app:config") {
        ant::Value config = isolate.object();
        config.set("tenant", "acme");
        config.set("limit", 3);
        return config;
      }

      throw std::runtime_error("cannot load " + std::string(key));
    }
  );

  ant::Value main = isolate.eval_module(
    "sandbox/main.mjs",
    "import { square } from './math';"
    "import config from 'host:config';"
    "import { readFileSync } from 'node:fs';"
    "export const area = square(config.limit);"
    "export const tenant = config.tenant;"
    "export let fsError;"
    "try { readFileSync('/etc/passwd') } catch (e) { fsError = e.message }"
  );

  std::printf("\n  area:     %g\n", main["area"].as_number());
  std::printf("  tenant:   %s\n", main["tenant"].to_string().c_str());
  std::printf("  node:fs:  %s\n", main["fsError"].to_string().c_str());
  expect(main["area"].as_number() == 9, "sandbox area");

  try {
    isolate.eval_module("sandbox/escape.mjs", "import 'node:child_process';");
    expect(false, "unresolved module must not load");
  } catch (const ant::Exception &error) {
    std::printf("  blocked:  %s\n", error.what());
  }
}

void stopping_a_script() {
  header(11, "Stopping a Script");
  ant::Options options;
  options.interruptible = true;
  ant::Isolate isolate(options);

  isolate.clear_interrupt();
  std::thread watchdog([handle = isolate.interrupt_handle()] {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    handle.interrupt();
  });

  bool stopped = false;
  try {
    isolate.eval("globalThis.spins = 0; for (;;) spins++");
  } catch (const ant::Exception &error) {
    stopped = error.is_interrupt();
    std::printf("  stopped:      %s\n", error.what());
  }
  watchdog.join();

  std::printf("  interrupt:    %s\n", stopped ? "true" : "false");
  std::printf("  still alive:  %s\n", isolate.eval("spins > 0").to_string().c_str());
  expect(stopped, "the script must be interrupted");
}

}

int main() {
  void (*examples[])() = {
    basic_evaluation, host_functions, objects_and_arrays, error_handling, calling_js,
    stateful_module, async_event_loop, rooted_values, externals, sandboxed_modules,
    stopping_a_script,
  };

  try {
    for (auto example : examples) example();
  } catch (const ant::Exception &error) {
    std::fprintf(stderr, "uncaught JavaScript exception: %s\n", error.what());
    return EXIT_FAILURE;
  } catch (const std::exception &error) {
    std::fprintf(stderr, "error: %s\n", error.what());
    return EXIT_FAILURE;
  }

  std::printf("\nall examples completed\n");
  return EXIT_SUCCESS;
}
