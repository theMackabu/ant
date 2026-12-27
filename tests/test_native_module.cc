#include "native.hh"

extern "C" {
#ifndef _WIN32
#include "fixtures/foreign-frames/frame_pointer.h"
#endif
#include "bootstrap.h"
#include "runtime.h"
#include "gc.h"
#include "esm/loader.h"
#include "modules/microtasks.h"
}

#include <cassert>
#include <string>

using namespace ant::native;

static int accounts_alive = 0;
static int counters_alive = 0;
static int notes = 0;

struct Account {
  static constexpr uint32_t native_tag = Ant_NativeTag("TACC");

  std::string owner;
  double balance;

  Account(std::string_view name, double opening) : owner(name), balance(opening) { accounts_alive++; }
  ~Account() { accounts_alive--; }
};

struct Counter {
  static constexpr uint32_t native_tag = Ant_NativeTag("TCNT");

  double step;
  double total = 0;

  explicit Counter(double amount) : step(amount) { counters_alive++; }
  ~Counter() { counters_alive--; }
};

static Value Account_Deposit(Call &call) {
  Account *account = call.receiver<Account>();
  if (!account) return call.type_error("deposit() needs an account");

  auto amount = call.number(0);
  if (!amount) return call.type_error("deposit() expects a number");
  if (*amount <= 0) return call.range_error("deposit() expects a positive amount");

  account->balance += *amount;
  return Value::number(account->balance);
}

static Value Account_Describe(Call &call) {
  Account *account = call.receiver<Account>();
  if (!account) return call.type_error("describe() needs an account");
  return call.string(account->owner + ": " + std::to_string(static_cast<long>(account->balance)));
}

static Value Bank_Open(Call &call) {
  auto owner = call.text(0);
  if (!owner) return call.type_error("open() expects an owner name");

  Value account = call.object();
  Roots roots(call.js, account);

  attach<Account>(account, *owner, call.number(1).value_or(0));
  Ant_Try(method<Account_Deposit, "deposit", 1>(call.js, account));
  Ant_Try(method<Account_Describe, "describe">(call.js, account));

  return account;
}

static Value Bank_Total(Call &call) {
  Value list = call[0];
  Value project = call[1];
  if (!list.is_array() || !project.is_callable()) return call.type_error("total() expects an array and a function");

  double total = 0;
  ant_offset_t length = js_arr_len(call.js, list);

  for (ant_offset_t index = 0; index < length; index++) {
    Value item = js_arr_get(call.js, list, index);
    Value projected = Ant_Try(project.call(call.js, Value::undefined(), item, Value::number(static_cast<double>(index))));
    total += projected.as_number().value_or(0);
  }

  return Value::number(total);
}

static Value Bank_Labels(Call &call) {
  double count = call.number(0).value_or(0);
  Value labels = call.array();
  Roots roots(call.js, labels);

  for (int index = 0; index < static_cast<int>(count); index++) {
    js_arr_push(call.js, labels, call.string("label-" + std::to_string(index)));
    if (index % 64 == 0) gc_run(call.js);
  }

  return labels;
}

static Value Counter_Next(Call &call) {
  Counter *counter = call.state<Counter>();
  counter->total += counter->step;
  return Value::number(counter->total);
}

static Value Bank_Counter(Call &call) {
  auto step = call.number(0);
  if (!step) return call.type_error("counter() expects a step");
  return closure<Counter_Next, "next", Counter>(call.js, *step);
}

static void Bank_Note(Call &call) {
  if (call.text(0)) notes++;
}

static void Bank_Reject(Call &call) {
  call.raise(call.string("rejected"));
}

#ifndef _WIN32
static void InvokeCallback(void *data) {
  auto &call = *static_cast<Call *>(data);
  Value result = call[0].call(call.js, Value::undefined());
  assert(!result.is_error());
}

static void Bank_Through(Call &call) {
  call_with_frame_pointer(InvokeCallback, &call, 0);
}
#endif

static Value Bank_Initialize(ant_t *js) {
  Value exports = object(js);
  Roots roots(js, exports);

  expose<Bank_Open, "open", 2>(js, exports);
  expose<Bank_Total, "total", 2>(js, exports);
  expose<Bank_Labels, "labels", 1>(js, exports);
  expose<Bank_Counter, "counter", 1>(js, exports);
  expose<Bank_Note, "note", 1>(js, exports);
  expose<Bank_Reject, "reject">(js, exports);
#ifndef _WIN32
  expose<Bank_Through, "through", 1>(js, exports);
#endif
  exports.set(js, "currency", string(js, "ANT"));

  return exports;
}

static char *argv0[] = {const_cast<char *>("test-native-module"), nullptr};

static ant_t *Create() {
  ant_t *js = Ant_Create(nullptr);
  assert(js);
  js_setstackbase(js, os_thread_stack_top());
  ant_runtime_init(js, 1, argv0, nullptr);
  ant_bootstrap_modules(js);
  assert(!Ant_Exception_Pending(js));
  return js;
}

static Value Run(ant_t *js, const char *name, std::string_view source) {
  Value ns = Ant_Object_CreateBare(js);
  Roots roots(js, ns);
  Value result = js_esm_eval_module_source(js, name, source.data(), source.size(), ns);
  process_microtasks(js);
  return result.is_error() ? result : ns;
}

static std::string Text(ant_t *js, Value value) {
  return std::string(value.as_text(js).value_or("<not a string>"));
}

int main() {
  ant_t *js = Create();
  assert(register_module<Bank_Initialize>(js, "host:bank"));

#ifndef _WIN32
  Value trace = Run(js, "native/frames.mjs", R"js(
    import { through } from 'host:bank';
    let capture = false;
    export let stack = '';
    function leaf() { if (capture) stack = new Error().stack; }
    function inner(i) { through(leaf); return i; }
    function outer(i) { return inner(i) + 1; }
    for (let i = 0; i < 6000; i++) outer(i);
    capture = true;
    outer(0);
  )js");
  assert(!trace.is_error());
  auto stack = Text(js, trace.get(js, "stack"));
  assert(stack.contains("at inner (") && stack.contains("at outer ("));
#endif

  Value ns = Run(js, "native/bank.mjs", R"js(
    import bank, { open, total, labels, counter, note, reject, currency } from 'host:bank';

    const account = open('ada', 100);
    export const afterDeposit = account.deposit(50);
    export const described = account.describe();
    export const currencyName = currency;
    export const defaultSame = bank.open === open;
    export const meta = bank.open.name + ':' + bank.open.length + ':' + account.deposit.length + ':' + bank.reject.length;

    const caught = fn => { try { fn(); return 'no error' } catch (e) { return e.constructor.name + ': ' + (e.message ?? e) } };
    export const badAmount = caught(() => account.deposit('x'));
    export const negative = caught(() => account.deposit(-1));
    export const detached = caught(() => account.deposit.call({}, 1));
    export const badOwner = caught(() => open(42));
    export const rejected = caught(() => reject());

    export const summed = total([1, 2, 3, 4], (value, index) => value * 10 + index);
    export const propagated = caught(() => total([1, 2], () => { throw new RangeError('callback failed') }));
    export const marker = {};
    export let identity = false;
    try { total([1], () => { throw marker }) } catch (e) { identity = e === marker }

    const made = labels(300);
    export const labelCount = made.length;
    export const lastLabel = made[299];
    export const firstLabel = made[0];

    const byTwo = counter(2);
    const byFive = counter(5);
    byTwo(); byTwo(); byFive();
    export const counted = byTwo() + ':' + byFive() + ':' + byTwo.name + ':' + byTwo.length;

    note('one'); note(2); note('three');
    export const noteResult = String(note('four'));

    globalThis.keptAccount = open('grace', 7);
    for (let i = 0; i < 50; i++) open('temporary-' + i, i);
  )js");

  if (ns.is_error()) {
    fprintf(stderr, "module failed: %s\n", js_str(js, ns));
    return 1;
  }

  assert(ns.get(js, "afterDeposit").as_number() == 150);
  assert(Text(js, ns.get(js, "described")) == "ada: 150");
  assert(Text(js, ns.get(js, "currencyName")) == "ANT");
  assert(ns.get(js, "defaultSame").as_boolean() == true);
  assert(Text(js, ns.get(js, "meta")) == "open:2:1:0");

  assert(Text(js, ns.get(js, "badAmount")) == "TypeError: deposit() expects a number");
  assert(Text(js, ns.get(js, "negative")) == "RangeError: deposit() expects a positive amount");
  assert(Text(js, ns.get(js, "detached")) == "TypeError: deposit() needs an account");
  assert(Text(js, ns.get(js, "badOwner")) == "TypeError: open() expects an owner name");
  assert(Text(js, ns.get(js, "rejected")) == "String: rejected");

  assert(ns.get(js, "summed").as_number() == 106);
  assert(Text(js, ns.get(js, "propagated")) == "RangeError: callback failed");
  assert(ns.get(js, "identity").as_boolean() == true);

  assert(ns.get(js, "labelCount").as_number() == 300);
  assert(Text(js, ns.get(js, "firstLabel")) == "label-0");
  assert(Text(js, ns.get(js, "lastLabel")) == "label-299");

  assert(Text(js, ns.get(js, "counted")) == "6:10:next:0");
  assert(notes == 3);
  assert(Text(js, ns.get(js, "noteResult")) == "undefined");

  int before = accounts_alive;
  assert(before >= 2 && counters_alive == 2);

  Value kept = Value(js_glob(js)).get(js, "keptAccount");
  assert(unwrap<Account>(kept)->owner == "grace");
  assert(unwrap<Counter>(kept) == nullptr);
  assert(unwrap<Account>(Value::number(1)) == nullptr);

  Value direct = kept.get(js, "deposit").call(js, kept, Value::number(3));
  assert(direct.as_number() == 10);
  Value failed = kept.get(js, "deposit").call(js, kept, Value::null());
  assert(failed.is_error());
  Ant_Exception_Clear(js);

  for (int round = 0; round < 3; round++) {
    Value churn = js_eval_bytecode_eval(js, "for (let i = 0; i < 20000; i++) ({ junk: [i, 'x' + i] })", 56, false);
    assert(!churn.is_error());
    gc_run_complete(js);
  }

  assert(accounts_alive < before);
  assert(unwrap<Account>(Value(js_glob(js)).get(js, "keptAccount"))->balance == 10);

  Ant_Destroy(js);
  assert(accounts_alive == 0);
  assert(counters_alive == 0);

  puts("native-module: ok");
  return 0;
}
