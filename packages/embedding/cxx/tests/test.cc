#include <ant.hpp>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

int failures = 0;
int checks = 0;

void check(bool ok, const char *expression, const char *file, int line) {
  checks++;
  if (ok) return;
  failures++;
  std::fprintf(stderr, "%s:%d: check failed: %s\n", file, line, expression);
}

#define CHECK(expression) check(static_cast<bool>(expression), #expression, __FILE__, __LINE__)

template <class Body>
std::string thrown_message(Body &&body) {
  try {
    body();
  } catch (const ant::Exception &error) {
    return error.what();
  }
  return "<no exception>";
}

[[gnu::noinline]] void churn(ant::Isolate &isolate) {
  volatile char scrub[4096];
  std::memset(const_cast<char *>(scrub), 0, sizeof(scrub));
  isolate.eval("for (let i = 0; i < 20000; i++) ({ junk: [i, 'x' + i] })");
  isolate.collect_garbage();
}

void test_values() {
  ant::Isolate isolate;
  CHECK(!ant::Isolate::version().empty());

  ant::Value number = isolate.eval("1 + 2 * 3");
  CHECK(number.type() == ant::Type::Number);
  CHECK(number.is_number());
  CHECK(number.as_number() == 7);
  CHECK(std::isnan(isolate.undefined().as_number()));

  CHECK(isolate.undefined().is_undefined());
  CHECK(isolate.null().is_null());
  CHECK(isolate.boolean(true).is_boolean());
  CHECK(isolate.boolean(true).to_boolean());
  CHECK(!isolate.boolean(false).to_boolean());
  CHECK(isolate.eval("10n").type() == ant::Type::BigInt);
  CHECK(isolate.eval("Symbol('s')").type() == ant::Type::Symbol);
  CHECK(isolate.eval("new Map()").is_object());
  CHECK(isolate.eval("class A {}; A").is_function());
  CHECK(isolate.eval("[1, 2]").is_array());
  CHECK(!isolate.eval("({ length: 2 })").is_array());
  CHECK(isolate.eval("Promise.resolve(1)").is_promise());
  CHECK(isolate.eval("new RangeError('x')").is_error());
  CHECK(!isolate.eval("({ message: 'x' })").is_error());
  CHECK(isolate.eval("new Proxy({}, {})").is_proxy());
  CHECK(!isolate.eval("({})").is_proxy());

  ant::Value text = isolate.string("h\xc3\xa9llo");
  CHECK(text.is_string());
  CHECK(text.string_view() == "h\xc3\xa9llo");
  CHECK(text.as_string() == "h\xc3\xa9llo");
  CHECK(text.get("length").as_number() == 5);
  CHECK(number.string_view().empty());

  std::string embedded("a\0b", 3);
  ant::Value with_nul = isolate.string(embedded);
  CHECK(with_nul.string_view() == std::string_view(embedded));
  CHECK(with_nul.get("length").as_number() == 3);

  CHECK(isolate.string("42").to_number() == 42);
  CHECK(isolate.eval("[1, [2, 3]]").to_string() == "1,2,3");
  CHECK(isolate.number(1.5).to_string() == "1.5");
  CHECK(isolate.string("ab").strict_equals(isolate.eval("'a' + 'b'")));
  CHECK(!isolate.number(1).strict_equals(isolate.string("1")));
  CHECK(isolate.eval("'x'").to_boolean());
  CHECK(!isolate.eval("''").to_boolean());

  ant::Value object = isolate.object();
  object.set("name", "ant");
  object.set("count", 3);
  object.set("ratio", 0.5);
  object.set("enabled", true);
  object.set("nothing", nullptr);
  object.set("nested", isolate.array());

  CHECK(object.get("name").string_view() == "ant");
  CHECK(object["count"].as_number() == 3);
  CHECK(object["ratio"].as_number() == 0.5);
  CHECK(object["enabled"].is_boolean() && object["enabled"].to_boolean());
  CHECK(object["nothing"].is_null());
  CHECK(object["nested"].is_array());
  CHECK(object["missing"].is_undefined());
  CHECK(object["toString"].is_function());

  CHECK(object.has("count"));
  CHECK(!object.has("missing"));
  CHECK(object.remove("count"));
  CHECK(!object.has("count"));

  std::vector<std::string> keys = object.keys();
  CHECK((keys == std::vector<std::string>{"name", "ratio", "enabled", "nothing", "nested"}));

  ant::Value symbol = isolate.eval("Symbol.for('embed')");
  object.set(symbol, 9);
  CHECK(object.get(symbol).as_number() == 9);
  CHECK(object.has(symbol));
  CHECK(isolate.string("quoted").inspect() == "'quoted'");
  CHECK(isolate.eval("[1, 'two']").inspect() == "[ 1, 'two' ]");

  ant::Value scratch = isolate.object();
  scratch.set(symbol, 1);
  CHECK(scratch.remove(symbol));
  CHECK(!scratch.has(symbol));
  CHECK(object[isolate.string("name")].string_view() == "ant");
  CHECK(object.keys().size() == 5);

  ant::Value array = isolate.array();
  for (int i = 0; i < 4; i++) array.push(i * 10);
  array.push("tail");
  CHECK(array.length() == 5);
  CHECK(array[2].as_number() == 20);
  CHECK(array.get(4).string_view() == "tail");
  CHECK(array[9].is_undefined());
  array.set(6, 60);
  CHECK(array.length() == 7);
  CHECK(object.length() == 0);
  CHECK(thrown_message([&] { object.push(1); }) == "value is not an array");

  isolate.global().set("hostArray", array);
  CHECK(isolate.eval("hostArray.filter(x => typeof x === 'number').reduce((a, b) => a + b, 0)").as_number() == 120);

  ant::Value multiply = isolate.eval("(function (a, b) { return a * b * (this?.scale ?? 1) })");
  CHECK(multiply(6, 7).as_number() == 42);
  CHECK(multiply.call(isolate.eval("({ scale: 2 })"), 6, 7).as_number() == 84);
  CHECK(multiply.call(nullptr, 2, 3).as_number() == 6);

  std::vector<ant::Value> dynamic = {isolate.number(3), isolate.number(5)};
  CHECK(multiply.apply(isolate.undefined(), dynamic).as_number() == 15);

  ant::Value concat = isolate.eval("((...parts) => parts.map(p => typeof p + ':' + p).join('|'))");
  CHECK(concat("a", std::string("b"), std::string_view("c"), 1, true, nullptr).string_view() ==
        "string:a|string:b|string:c|number:1|boolean:true|object:null");

  ant::Value box = isolate.eval("(class Box { constructor(v, w) { this.v = v; this.w = w } })");
  ant::Value made = box.construct(6, "wide");
  CHECK(made["v"].as_number() == 6);
  CHECK(made["w"].string_view() == "wide");
  CHECK(isolate.eval("Date").construct(0).get("getTime").call(isolate.eval("new Date(0)")).as_number() == 0);

  ant::Value detached;
  CHECK(detached.is_undefined());
  CHECK(!detached.to_boolean());
  bool logic = false;
  try {
    detached.get("x");
  } catch (const std::logic_error &) {
    logic = true;
  }
  CHECK(logic);
}

void test_exceptions() {
  ant::Isolate isolate;

  try {
    isolate.eval("let x = {");
    CHECK(false);
  } catch (const ant::Exception &error) {
    CHECK(error.value().is_error());
    CHECK(error.value().get("name").string_view() == "SyntaxError");
    CHECK(std::strlen(error.what()) > 0);
  }

  try {
    isolate.eval("missing + 1");
    CHECK(false);
  } catch (const ant::Exception &error) {
    CHECK(error.value().get("name").string_view() == "ReferenceError");
  }

  CHECK(thrown_message([&] { isolate.null().get("anything"); }) == "Cannot read properties of null");
  CHECK(thrown_message([&] { isolate.undefined().set("anything", 1.0); }) == "Cannot set properties of undefined");

  try {
    isolate.eval("throw 42");
    CHECK(false);
  } catch (const ant::Exception &error) {
    CHECK(error.value().is_number());
    CHECK(error.value().as_number() == 42);
    CHECK(std::string_view(error.what()) == "42");
  }

  try {
    isolate.eval("throw { code: 'E_HOST' }");
    CHECK(false);
  } catch (const ant::Exception &error) {
    CHECK(error.value().get("code").string_view() == "E_HOST");
    CHECK(error.message() == "[object Object]");
  }

  ant::Value getter = isolate.eval("({ get boom() { throw new Error('getter failed') } })");
  CHECK(thrown_message([&] { getter.get("boom"); }) == "getter failed");
  CHECK(thrown_message([&] { getter["boom"]; }) == "getter failed");

  ant::Value setter = isolate.eval("({ set boom(v) { throw new TypeError('setter failed') } })");
  CHECK(thrown_message([&] { setter.set("boom", 1); }) == "setter failed");

  CHECK(thrown_message([&] { isolate.eval("Symbol()").to_number(); }) != "<no exception>");
  CHECK(thrown_message([&] { isolate.eval("({ toString() { throw new Error('no text') } })").to_string(); }) == "no text");
  CHECK(thrown_message([&] { isolate.number(1)(); }) == "value is not a function");
  CHECK(thrown_message([&] { isolate.eval("(() => 1)").construct(); }) == "value is not a constructor");

  ant::Value hostile = isolate.eval("({ toString() { throw 1 } })");
  try {
    isolate.global().set("hostile", hostile);
    isolate.eval("throw hostile");
    CHECK(false);
  } catch (const ant::Exception &error) {
    CHECK(error.value().strict_equals(hostile));
    CHECK(std::string_view(error.what()) == "JavaScript exception");
  }

  ant::Value range = isolate.error(ant::ErrorKind::Range, "out of range");
  CHECK(range.is_error());
  CHECK(range["name"].string_view() == "RangeError");
  CHECK(range["message"].string_view() == "out of range");
  CHECK(isolate.error("plain")["name"].string_view() == "Error");
  CHECK(isolate.error(ant::ErrorKind::Type, "t")["name"].string_view() == "TypeError");
  CHECK(isolate.error(ant::ErrorKind::Syntax, "s")["name"].string_view() == "SyntaxError");
  CHECK(isolate.error(ant::ErrorKind::Reference, "r")["name"].string_view() == "ReferenceError");

  CHECK(isolate.eval("2 + 2").as_number() == 4);

  ant::Exception copied = [&] {
    try {
      isolate.eval("throw new Error('copy me')");
    } catch (const ant::Exception &error) {
      return error;
    }
    return ant::Exception(isolate.undefined());
  }();
  CHECK(std::string_view(copied.what()) == "copy me");
  CHECK(copied.value()["message"].string_view() == "copy me");
}

void test_host_functions() {
  ant::Isolate isolate;
  ant::Value global = isolate.global();

  int calls = 0;
  double bias = 100;

  ant::Value add = isolate.function("add", 2, [&calls, bias](const ant::CallInfo &info) -> ant::Value {
    calls++;
    if (info.size() < 2) throw ant::Exception(info.isolate().error(ant::ErrorKind::Type, "add expects two numbers"));
    return info.isolate().number(info[0].as_number() + info[1].as_number() + bias);
  });

  CHECK(add.is_function());
  global.set("add", add);

  CHECK(isolate.eval("add(1, 2)").as_number() == 103);
  CHECK(isolate.eval("add.name + ':' + add.length").string_view() == "add:2");
  CHECK(add(6, 7).as_number() == 113);
  CHECK(calls == 2);

  CHECK(isolate.eval("try { add(1) } catch (e) { e.constructor.name + ':' + e.message }").string_view() ==
        "TypeError:add expects two numbers");
  CHECK(thrown_message([&] { add(1); }) == "add expects two numbers");

  global.set("fail", isolate.function("fail", [](const ant::CallInfo &) -> ant::Value {
    throw std::runtime_error("native failure");
  }));
  CHECK(isolate.eval("try { fail() } catch (e) { (e instanceof Error) + ':' + e.message }").string_view() ==
        "true:native failure");
  CHECK(thrown_message([&] { isolate.eval("fail()"); }) == "native failure");

  global.set("odd", isolate.function("odd", [](const ant::CallInfo &) -> ant::Value { throw 7; }));
  CHECK(isolate.eval("try { odd() } catch (e) { e.message }").string_view() == "unknown C++ exception");

  global.set("throwValue", isolate.function("throwValue", 1, [](const ant::CallInfo &info) -> ant::Value {
    throw ant::Exception(info[0]);
  }));
  CHECK(isolate.eval("try { throwValue(42) } catch (e) { e }").as_number() == 42);
  CHECK(isolate.eval("const token = {}; try { throwValue(token) } catch (e) { e === token }").to_boolean());

  global.set("describe", isolate.function("describe", [](const ant::CallInfo &info) -> ant::Value {
    std::string text = std::to_string(info.size()) + ":" + (info[5].is_undefined() ? "undefined" : "defined");
    return info.isolate().string(text);
  }));
  CHECK(isolate.eval("describe(1, 2, 3)").string_view() == "3:undefined");

  ant::Value receiver = isolate.eval("({ name: 'receiver' })");
  receiver.set("read", isolate.function("read", [](const ant::CallInfo &info) -> ant::Value {
    return info.this_value().get("name");
  }));
  global.set("receiver", receiver);
  CHECK(isolate.eval("receiver.read()").string_view() == "receiver");

  global.set("Point", isolate.function("Point", 1, [](const ant::CallInfo &info) -> ant::Value {
    if (!info.new_target().is_function()) throw ant::Exception(info.isolate().error(ant::ErrorKind::Type, "use new"));
    info.this_value().set("x", info[0]);
    return {};
  }));
  CHECK(isolate.eval("const p = new Point(5); p instanceof Point ? p.x : -1").as_number() == 5);
  CHECK(isolate.eval("try { Point(1) } catch (e) { e.message }").string_view() == "use new");

  global.set("nested", isolate.function("nested", 1, [](const ant::CallInfo &info) -> ant::Value {
    return info[0](info.isolate().number(20));
  }));
  CHECK(isolate.eval("nested(x => x + 1)").as_number() == 21);
  CHECK(isolate.eval("try { nested(() => { throw new RangeError('deep') }) } catch (e) { e.name + ':' + e.message }")
          .string_view() == "RangeError:deep");
  CHECK(isolate.eval("try { nested(() => fail()) } catch (e) { e.message }").string_view() == "native failure");

  std::vector<ant::Value> seen;
  global.set("remember", isolate.function("remember", 1, [&seen](const ant::CallInfo &info) -> ant::Value {
    for (std::size_t i = 0; i < info.size(); i++) seen.push_back(info[i]);
    return info.isolate().number(static_cast<double>(seen.size()));
  }));
  CHECK(isolate.eval("remember({ id: 1 }, 'two', 3)").as_number() == 3);
  churn(isolate);
  CHECK(seen.size() == 3);
  CHECK(seen[0]["id"].as_number() == 1);
  CHECK(seen[1].string_view() == "two");
  CHECK(seen[2].as_number() == 3);

  auto owned = std::make_unique<int>(11);
  ant::Value move_only = isolate.function("moveOnly", [owned = std::move(owned)](const ant::CallInfo &info) {
    return info.isolate().number(*owned);
  });
  CHECK(move_only().as_number() == 11);
}

struct Tracker {
  explicit Tracker(int *counter) : counter_(counter) {}
  Tracker(const Tracker &) = delete;
  Tracker &operator=(const Tracker &) = delete;
  ~Tracker() { ++*counter_; }
  int *counter_;
};

[[gnu::noinline]] void make_garbage_functions(ant::Isolate &isolate, int *destroyed, int count) {
  for (int i = 0; i < count; i++) {
    auto tracker = std::make_shared<Tracker>(destroyed);
    ant::Value payload = isolate.eval("({ payload: 'captured' })");
    isolate.function("garbage", [tracker, payload](const ant::CallInfo &) -> ant::Value { return payload; });
  }
}

void test_callable_lifetime() {
  int destroyed = 0;
  auto shared = std::make_shared<int>(5);

  {
    ant::Isolate isolate;
    auto tracker = std::make_shared<Tracker>(&destroyed);
    ant::Value captured = isolate.eval("({ kept: 'by a closure' })");

    isolate.global().set("kept", isolate.function("kept", [shared, tracker, captured](const ant::CallInfo &info) {
      return info.isolate().number(*shared + static_cast<double>(captured["kept"].string_view().size()));
    }));

    tracker.reset();
    CHECK(shared.use_count() == 2);
    CHECK(isolate.eval("kept()").as_number() == 17);

    churn(isolate);
    CHECK(destroyed == 0);
    CHECK(shared.use_count() == 2);
    CHECK(isolate.eval("kept()").as_number() == 17);
  }

  CHECK(destroyed == 1);
  CHECK(shared.use_count() == 1);

  destroyed = 0;
  {
    ant::Isolate isolate;
    make_garbage_functions(isolate, &destroyed, 64);
    for (int i = 0; i < 3; i++) churn(isolate);

    int collected = destroyed;
    CHECK(collected > 0);

    ant::Value survivor = isolate.eval("({ still: 'usable' })");
    make_garbage_functions(isolate, &destroyed, 8);
    churn(isolate);
    CHECK(survivor["still"].string_view() == "usable");
    CHECK(isolate.eval("1 + 1").as_number() == 2);
  }

  CHECK(destroyed == 72);
}

[[gnu::noinline]] void build_graph(ant::Isolate &isolate, std::vector<ant::Value> &graph) {
  for (int i = 0; i < 256; i++) {
    ant::Value node = isolate.object();
    node.set("index", i);
    node.set("label", "node-" + std::to_string(i));
    node.set("items", isolate.eval("Array.from({ length: 8 }, (_, i) => ({ i }))"));
    if (!graph.empty()) node.set("previous", graph.back());
    graph.push_back(std::move(node));
  }
}

void test_rooting() {
  ant::Isolate isolate;

  std::vector<ant::Value> graph;
  build_graph(isolate, graph);

  std::map<std::string, ant::Value> named;
  named.emplace("text", isolate.string("a heap string that must stay alive"));
  named.emplace("closure", isolate.eval("(() => { let n = 0; return () => ++n })()"));

  for (int i = 0; i < 4; i++) churn(isolate);

  CHECK(graph.size() == 256);
  bool intact = true;
  for (int i = 0; i < 256; i++) {
    const ant::Value &node = graph[static_cast<std::size_t>(i)];
    intact = intact && node["index"].as_number() == i;
    intact = intact && node["label"].string_view() == "node-" + std::to_string(i);
    intact = intact && node["items"].length() == 8 && node["items"][7]["i"].as_number() == 7;
    if (i > 0) intact = intact && node["previous"].strict_equals(graph[static_cast<std::size_t>(i) - 1]);
  }
  CHECK(intact);

  CHECK(named.at("text").string_view() == "a heap string that must stay alive");
  CHECK(named.at("closure")().as_number() == 1);
  CHECK(named.at("closure")().as_number() == 2);

  std::vector<ant::Value> copies = graph;
  graph.clear();
  graph.shrink_to_fit();
  churn(isolate);
  CHECK(copies[255]["previous"]["previous"]["index"].as_number() == 253);

  copies.erase(copies.begin(), copies.begin() + 200);
  churn(isolate);
  CHECK(copies.size() == 56);
  CHECK(copies[0]["index"].as_number() == 200);
  CHECK(copies[0]["previous"]["label"].string_view() == "node-199");
}

void test_handle_accounting() {
  ant::Isolate isolate;

  ant::Value kept = isolate.eval("({ kept: 'intact' })");
  CHECK(kept.handle() != 0);
  CHECK(isolate.number(1).handle() == 0);
  CHECK(isolate.undefined().handle() == 0);
  CHECK(isolate.boolean(true).handle() == 0);

  for (int i = 0; i < 100000; i++) {
    ant::Value object = isolate.object();
    ant::Value copy = object;
    ant::Value moved = std::move(object);
    ant::Value assigned;
    assigned = copy;
    assigned = std::move(moved);
    ant::Value self = std::move(assigned);
    std::swap(self, copy);
    CHECK(object.is_undefined() && object.handle() == 0);
  }

  ant_embed_handle_t probe = Ant_Embed_Retain(isolate.raw(), kept.raw());
  CHECK(probe != 0);
  CHECK(probe < 64);
  Ant_Embed_Release(isolate.raw(), probe);

  {
    std::vector<ant::Value> batch;
    for (int i = 0; i < 1000; i++) batch.push_back(isolate.string("entry-" + std::to_string(i)));
    for (int i = 0; i < 1000; i += 2) batch[static_cast<std::size_t>(i)] = isolate.undefined();
    churn(isolate);

    bool intact = true;
    for (int i = 1; i < 1000; i += 2)
      intact = intact && batch[static_cast<std::size_t>(i)].string_view() == "entry-" + std::to_string(i);
    CHECK(intact);

    ant::Value first = batch[1];
    ant::Value second = first;
    batch.clear();
    churn(isolate);
    CHECK(first.string_view() == "entry-1");
    CHECK(second.strict_equals(first));
    CHECK(first.handle() != second.handle());
  }

  ant_embed_handle_t after = Ant_Embed_Retain(isolate.raw(), kept.raw());
  CHECK(after != 0);
  CHECK(after < 2048);
  Ant_Embed_Release(isolate.raw(), after);

  churn(isolate);
  CHECK(kept["kept"].string_view() == "intact");
}

void test_async() {
  ant::Isolate isolate;

  ant::Value promise = isolate.promise();
  CHECK(promise.is_promise());
  CHECK(promise.promise_state() == ant::PromiseState::Pending);
  CHECK(isolate.null().promise_state() == ant::PromiseState::Invalid);

  isolate.global().set("hostPromise", promise);
  isolate.eval("globalThis.seen = []; hostPromise.then(v => seen.push(v))");
  promise.resolve("resolved");
  isolate.run_microtasks();

  CHECK(promise.promise_state() == ant::PromiseState::Fulfilled);
  CHECK(promise.promise_result().string_view() == "resolved");
  CHECK(isolate.eval("seen.join()").string_view() == "resolved");

  ant::Value rejected = isolate.promise();
  rejected.reject(7);
  CHECK(rejected.promise_state() == ant::PromiseState::Rejected);
  try {
    isolate.await(rejected);
    CHECK(false);
  } catch (const ant::Exception &error) {
    CHECK(error.value().as_number() == 7);
  }

  CHECK(isolate.await(isolate.number(5)).as_number() == 5);
  CHECK(isolate.await(isolate.eval("new Promise(resolve => setTimeout(() => resolve('later'), 10))")).string_view() ==
        "later");
  CHECK(thrown_message([&] {
    isolate.await(isolate.eval("(async () => { await null; throw new Error('async failure') })()"));
  }) == "async failure");
  CHECK(thrown_message([&] { isolate.number(1).resolve(1); }) == "value is not a promise");

  std::vector<ant::Value> pending;
  isolate.global().set("defer", isolate.function("defer", [&pending](const ant::CallInfo &info) -> ant::Value {
    pending.push_back(info.isolate().promise());
    return pending.back();
  }));

  ant::Value total = isolate.eval("(async () => (await defer()) + (await defer()))()");
  isolate.run_microtasks();
  CHECK(pending.size() == 1);
  pending[0].resolve(40);
  isolate.run_microtasks();
  CHECK(pending.size() == 2);
  CHECK(total.promise_state() == ant::PromiseState::Pending);
  pending[1].resolve(2);
  CHECK(isolate.await(total).as_number() == 42);

  isolate.eval(
    "globalThis.order = []; setTimeout(() => order.push('b'), 20); setTimeout(() => order.push('a'), 5);"
    "queueMicrotask(() => order.push('micro')); order.push('sync')"
  );
  isolate.run_loop();
  CHECK(isolate.eval("order.join()").string_view() == "sync,micro,a,b");

  int fired = 0;
  isolate.global().set("fire", isolate.function("fire", [&fired](const ant::CallInfo &) -> ant::Value {
    fired++;
    return {};
  }));
  isolate.eval("setTimeout(fire, 5); setTimeout(fire, 6)");
  long turns = 0;
  while (isolate.poll() && turns < 100000000) turns++;
  CHECK(fired == 2);
}

void test_modules() {
  ant::Isolate isolate;

  ant::Value counter = isolate.eval_module(
    "embed/counter.mjs",
    "let counter = 0;"
    "export function increment() { return ++counter }"
    "export const label = 'module';"
  );
  CHECK(counter["label"].string_view() == "module");

  ant::Value increment = counter["increment"];
  increment();
  increment();
  CHECK(increment().as_number() == 3);

  CHECK(thrown_message([&] { isolate.eval_module("embed/broken.mjs", "export const = 1"); }) != "<no exception>");

  std::string_view library = "export const answer = 42; export default 'host library';";
  CHECK(isolate.register_module("host:library", library));
  CHECK(!isolate.register_module("host:library", library));

  ant::Value consumer = isolate.eval_module(
    "embed/consumer.mjs", "import text, { answer } from 'host:library'; export const seen = text + ':' + answer;"
  );
  CHECK(consumer["seen"].string_view() == "host library:42");
  CHECK(isolate.import("host:library")["answer"].as_number() == 42);

  ant::Value path = isolate.import("node:path");
  CHECK(path["join"].is_function());
  CHECK(path["join"].call(path, "a", "b").string_view() == "a/b");
  CHECK(thrown_message([&] { isolate.import("host:missing"); }) != "<no exception>");

  ant::Value where = isolate.eval_module("embed/where.mjs", "export const url = import.meta.url;");
  CHECK(where["url"].string_view().find("embed/where.mjs") != std::string_view::npos);
}

void test_web_globals() {
  ant::Options options;
  options.web = true;
  ant::Isolate isolate(options);

  std::string_view probe = "[typeof ReadableStream, typeof URL, typeof crypto.subtle, typeof process].join()";
  CHECK(isolate.eval(probe).string_view() == "function,function,object,undefined");
  CHECK(thrown_message([&] { isolate.eval_module("sandbox/untrusted.mjs", "import fs from 'node:fs';"); }) != "<no exception>");

  ant::Options bare;
  bare.bare = true;
  ant::Isolate sealed(bare);
  CHECK(sealed.eval("typeof ReadableStream").string_view() == "undefined");
}

void test_bare_loader() {
  ant::Options options;
  options.bare = true;
  ant::Isolate isolate(options);

  CHECK(isolate.eval("[1, 2, 3].map(x => x * 2).at(-1)").as_number() == 6);
  CHECK(isolate.eval("typeof process").string_view() == "undefined");

  std::string_view untrusted = "import fs from 'node:fs'; export const leaked = fs.readFileSync('/etc/passwd', 'utf8');";
  CHECK(thrown_message([&] { isolate.eval_module("sandbox/untrusted.mjs", untrusted); }) != "<no exception>");

  int resolved = 0;
  int loaded = 0;
  std::vector<std::string> referrers;

  isolate.set_module_loader(
    [&](std::string_view specifier, std::string_view referrer) -> ant::Value {
      resolved++;
      referrers.emplace_back(referrer);
      if (specifier == "./math") return isolate.string("app:math");
      if (specifier == "host:config") return isolate.string("app:config");
      if (specifier == "host:broken") return isolate.string("app:broken");
      if (specifier == "host:denied") throw ant::Exception(isolate.error("denied by host"));
      if (specifier == "host:crash") throw std::runtime_error("resolver crashed");
      return {};
    },
    [&](std::string_view key) -> ant::Value {
      loaded++;
      if (key == "app:math") return isolate.string("export const square = x => x * x;");
      if (key == "app:config") {
        ant::Value config = isolate.object();
        config.set("limit", 3);
        return config;
      }
      throw std::out_of_range("unknown key " + std::string(key));
    }
  );

  ant::Value main = isolate.eval_module(
    "sandbox/main.mjs",
    "import { square } from './math';"
    "import config from 'host:config';"
    "export const area = square(config.limit);"
  );
  CHECK(main["area"].as_number() == 9);
  CHECK(resolved == 2);
  CHECK(loaded == 2);
  CHECK(referrers.size() == 2 && referrers[0].find("sandbox/main.mjs") != std::string::npos);

  CHECK(thrown_message([&] { isolate.eval_module("sandbox/denied.mjs", "import 'host:denied';"); }) == "denied by host");
  CHECK(thrown_message([&] { isolate.eval_module("sandbox/crash.mjs", "import 'host:crash';"); }) == "resolver crashed");
  CHECK(thrown_message([&] { isolate.eval_module("sandbox/broken.mjs", "import 'host:broken';"); }) ==
        "unknown key app:broken");
  CHECK(thrown_message([&] { isolate.eval_module("sandbox/missing.mjs", "import 'node:fs';"); }) != "<no exception>");
  CHECK(isolate.eval("1 + 1").as_number() == 2);
}

void test_uncaught() {
  ant::Isolate isolate;

  int calls = 0;
  bool promised = false;
  std::string message;

  isolate.set_uncaught_handler([&](std::optional<ant::Value> promise, ant::Value reason) {
    calls++;
    promised = promise && promise->is_promise();
    message = reason["message"].string_view();
    CHECK(isolate.eval("20 + 1").as_number() == 21);
  });

  isolate.eval("Promise.reject(new Error('oopsie')); 0");
  isolate.run_loop();
  CHECK(calls == 1);
  CHECK(promised);
  CHECK(message == "oopsie");

  isolate.eval("Promise.reject(new Error('caught')).catch(() => {}); 0");
  isolate.run_loop();
  CHECK(calls == 1);

  isolate.eval("setTimeout(() => { throw new Error('later') }, 0); 0");
  isolate.run_loop();
  CHECK(calls == 2);
  CHECK(!promised);
  CHECK(message == "later");

  isolate.set_uncaught_handler([&](std::optional<ant::Value>, ant::Value) -> void {
    calls++;
    throw std::runtime_error("handler failed");
  });
  isolate.eval("Promise.reject(new Error('throws')); 0");
  isolate.run_loop();
  CHECK(calls == 3);

  isolate.clear_uncaught_handler();
  isolate.eval("Promise.reject(new Error('expected on stderr')); 0");
  isolate.run_loop();
  CHECK(calls == 3);
  CHECK(isolate.eval("4 + 4").as_number() == 8);
}

struct Resource {
  Resource(int *destroyed, std::string name) : destroyed_(destroyed), name_(std::move(name)) {}
  ~Resource() { ++*destroyed_; }
  int *destroyed_;
  std::string name_;
  int uses_ = 0;
};

struct Other {
  int value = 0;
};

[[gnu::noinline]] void make_garbage_externals(ant::Isolate &isolate, int *destroyed, int count) {
  for (int i = 0; i < count; i++) isolate.make_external<Resource>(destroyed, "garbage");
}

void test_externals() {
  int destroyed = 0;
  auto shared = std::make_shared<Resource>(&destroyed, "shared");

  {
    ant::Isolate isolate;

    ant::Value external = isolate.make_external<Resource>(&destroyed, "owned");
    CHECK(external.is_object());
    CHECK(external.is_external());
    CHECK(!isolate.object().is_external());

    Resource *resource = external.external_data<Resource>();
    CHECK(resource != nullptr);
    CHECK(resource && resource->name_ == "owned");
    CHECK(external.external_data<Other>() == nullptr);
    CHECK(isolate.object().external_data<Resource>() == nullptr);
    CHECK(isolate.number(1).external_data<Resource>() == nullptr);

    isolate.global().set("resource", external);
    isolate.global().set("use", isolate.function("use", 1, [](const ant::CallInfo &info) -> ant::Value {
      Resource *target = info[0].external_data<Resource>();
      if (!target) throw ant::Exception(info.isolate().error(ant::ErrorKind::Type, "expected a Resource"));
      target->uses_++;
      return info.isolate().string(target->name_);
    }));

    CHECK(isolate.eval("use(resource) + use(resource)").string_view() == "ownedowned");
    CHECK(resource && resource->uses_ == 2);
    CHECK(isolate.eval("try { use({}) } catch (e) { e.message }").string_view() == "expected a Resource");

    isolate.global().set("shared", isolate.external(shared));
    CHECK(shared.use_count() == 2);
    CHECK(isolate.eval("use(shared)").string_view() == "shared");
    CHECK(shared->uses_ == 1);

    make_garbage_externals(isolate, &destroyed, 64);
    for (int i = 0; i < 3; i++) churn(isolate);
    CHECK(destroyed > 0);
    CHECK(destroyed <= 64);
    CHECK(isolate.eval("use(resource)").string_view() == "owned");
  }

  CHECK(destroyed == 65);
  CHECK(shared.use_count() == 1);
  shared.reset();
  CHECK(destroyed == 66);
}

void test_outliving_values() {
  auto isolate = std::make_unique<ant::Isolate>();
  ant::Value object = isolate->eval("({ a: 1 })");
  ant::Value copy = object;

  ant::Exception error = [&] {
    try {
      isolate->eval("throw new Error('kept')");
    } catch (const ant::Exception &caught) {
      return caught;
    }
    return ant::Exception(isolate->undefined());
  }();

  isolate.reset();

  CHECK(std::string_view(error.what()) == "kept");
  bool logic = false;
  try {
    object.get("a");
  } catch (const std::logic_error &) {
    logic = true;
  }
  CHECK(logic);

  ant::Value another = copy;
  copy = ant::Value();
  CHECK(another.handle() == 0);
}

ant::Options interruptible(bool bare = false) {
  ant::Options options;
  options.bare = bare;
  options.interruptible = true;
  return options;
}

template <class Body>
bool interrupted_in(ant::Isolate &isolate, Body &&body) {
  isolate.clear_interrupt();

  bool delivered = false;
  std::thread watchdog([handle = isolate.interrupt_handle(), &delivered] {
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    delivered = handle.interrupt();
  });

  bool stopped = false;
  try {
    body();
  } catch (const ant::Exception &error) {
    stopped = error.is_interrupt() && error.value().is_interrupt();
  }

  watchdog.join();
  return stopped && delivered;
}

bool interrupted(ant::Isolate &isolate, std::string_view source) {
  return interrupted_in(isolate, [&] { isolate.eval(source); });
}

void test_interrupt() {
  static_assert(std::is_copy_constructible_v<ant::InterruptHandle>);
  static_assert(std::is_nothrow_move_constructible_v<ant::InterruptHandle>);

  ant::Isolate isolate(interruptible());

  std::string message;
  CHECK(interrupted_in(isolate, [&] {
    try {
      isolate.eval("while (true) {}");
    } catch (const ant::Exception &error) {
      message = error.what();
      throw;
    }
  }));
  CHECK(message == "Script execution interrupted");
  CHECK(isolate.eval("1 + 1").as_number() == 2);

  CHECK(interrupted(isolate, "for (;;) { try { for (;;) {} } catch {} finally { globalThis.ranFinally = true } }"));
  CHECK(interrupted(isolate, "function step(i) { return i + 1 } let total = 0; for (;;) total = step(total);"));
  CHECK(isolate.eval("[1, 2, 3].length").as_number() == 3);

  bool inner = false;
  isolate.global().set("spin", isolate.function("spin", [&inner](const ant::CallInfo &info) -> ant::Value {
    try {
      info.isolate().eval("for (;;) {}");
    } catch (const ant::Exception &error) {
      inner = error.is_interrupt();
    }
    return info.isolate().number(1);
  }));

  CHECK(interrupted(isolate, "spin(); globalThis.afterSpin = true"));
  CHECK(inner);
  CHECK(isolate.eval("globalThis.afterSpin").is_undefined());

  isolate.global().set("rethrow", isolate.function("rethrow", [](const ant::CallInfo &info) -> ant::Value {
    return info.isolate().eval("for (;;) {}");
  }));

  CHECK(interrupted(isolate, "try { rethrow() } catch {} globalThis.afterRethrow = true"));
  CHECK(isolate.eval("globalThis.afterRethrow").is_undefined());

  isolate.eval("Promise.resolve().then(() => { for (;;) {} }); 0");
  {
    std::thread watchdog([handle = isolate.interrupt_handle()] {
      std::this_thread::sleep_for(std::chrono::milliseconds(30));
      handle.interrupt();
    });
    isolate.run_microtasks();
    watchdog.join();
  }
  CHECK(isolate.eval("2 + 2").as_number() == 4);

  CHECK(!isolate.eval("new Error('plain')").is_interrupt());
  CHECK(!isolate.number(1).is_interrupt());

  bool plain = true;
  try {
    isolate.eval("throw new Error('plain')");
  } catch (const ant::Exception &error) {
    plain = error.is_interrupt();
  }
  CHECK(!plain);
}

void test_pending_interrupt() {
  ant::Isolate isolate(interruptible());
  ant::InterruptHandle handle = isolate.interrupt_handle();

  CHECK(handle.interrupt());
  bool stopped = false;
  try {
    isolate.eval("for (;;) {}");
  } catch (const ant::Exception &error) {
    stopped = error.is_interrupt();
  }
  CHECK(stopped);
  CHECK(isolate.eval("1 + 2").as_number() == 3);

  CHECK(handle.interrupt());
  isolate.clear_interrupt();
  CHECK(isolate.eval("let n = 0; for (let i = 0; i < 1000; i++) n += i; n").as_number() == 499500);

  ant::Isolate plain;
  CHECK(plain.interrupt_handle().interrupt());
  CHECK(plain.eval("let n = 0; for (let i = 0; i < 10; i++) n += i; n").as_number() == 45);
  plain.clear_interrupt();

  ant::Isolate sealed(interruptible(true));
  CHECK(sealed.eval("typeof process").as_string() == "undefined");
  CHECK(interrupted(sealed, "for (;;) {}"));
  CHECK(sealed.eval("6 * 7").as_number() == 42);
}

bool hits_heap_limit(ant::Isolate &isolate, std::string_view source) {
  try {
    isolate.eval(source);
  } catch (const ant::Exception &error) {
    return error.is_interrupt() && error.is_heap_limit() && error.value().is_heap_limit() &&
           error.value().get("code").as_string() == "ERR_HEAP_LIMIT_EXCEEDED";
  }
  return false;
}

void test_heap_limit() {
  ant::Options options;
  options.heap_limit = std::size_t{64} << 20;
  ant::Isolate isolate(options);

  CHECK(hits_heap_limit(isolate, "(() => { const keep = []; for (;;) keep.push(new Array(1024).fill(0)) })()"));
  CHECK(isolate.eval("1 + 1").as_number() == 2);

  CHECK(hits_heap_limit(
    isolate, "(() => { const keep = []; try { for (;;) keep.push([keep.length]) } catch { globalThis.caught = true } })()"));
  CHECK(isolate.eval("globalThis.caught").is_undefined());
  CHECK(isolate.eval("1 + 1").as_number() == 2);

  CHECK(!hits_heap_limit(isolate, "throw new Error('plain')"));
  CHECK(!isolate.eval("new Error('plain')").is_heap_limit());
}

void test_interrupt_handle_lifetime() {
  ant::InterruptHandle empty;
  CHECK(!empty.alive());
  CHECK(!empty.interrupt());

  ant::InterruptHandle handle;
  std::thread hammer;

  {
    ant::Isolate isolate(interruptible());
    handle = isolate.interrupt_handle();
    CHECK(handle.alive());

    hammer = std::thread([copy = handle] {
      while (copy.interrupt()) {}
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }

  hammer.join();
  CHECK(!handle.alive());
  CHECK(!handle.interrupt());

  ant::Isolate next(interruptible());
  CHECK(!handle.interrupt());
  CHECK(next.eval("let n = 0; for (let i = 0; i < 10; i++) n += i; n").as_number() == 45);
}

void test_options() {
  ant::Options options;
  options.argv = {"host-program", "--flag", "value"};
  ant::Isolate isolate(options);

  ant::Value argv = isolate.eval("process.argv");
  CHECK(argv.is_array());
  CHECK(isolate.eval("process.argv.includes('--flag') && process.argv.includes('value')").to_boolean());
}

}

int main() {
  struct {
    const char *name;
    void (*run)();
  } tests[] = {
    {"values", test_values},
    {"exceptions", test_exceptions},
    {"host functions", test_host_functions},
    {"callable lifetime", test_callable_lifetime},
    {"rooting", test_rooting},
    {"handle accounting", test_handle_accounting},
    {"async", test_async},
    {"modules", test_modules},
    {"web globals", test_web_globals},
    {"bare loader", test_bare_loader},
    {"uncaught", test_uncaught},
    {"externals", test_externals},
    {"outliving values", test_outliving_values},
    {"options", test_options},
    {"interrupt", test_interrupt},
    {"pending interrupt", test_pending_interrupt},
    {"interrupt handle lifetime", test_interrupt_handle_lifetime},
    {"heap limit", test_heap_limit},
  };

  for (const auto &test : tests) {
    int before = failures;
    try {
      test.run();
    } catch (const ant::Exception &error) {
      failures++;
      std::fprintf(stderr, "%s: uncaught JavaScript exception: %s\n", test.name, error.what());
    } catch (const std::exception &error) {
      failures++;
      std::fprintf(stderr, "%s: uncaught C++ exception: %s\n", test.name, error.what());
    }
    std::printf("%s %s\n", failures == before ? "ok  " : "FAIL", test.name);
  }

  std::printf("ant-cxx: %d checks, %d failures\n", checks, failures);
  return failures == 0 ? 0 : 1;
}
