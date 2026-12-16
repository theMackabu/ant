function assert(cond, msg) {
  if (!cond) throw new Error(msg);
}

function assertEq(actual, expected, msg) {
  if (actual !== expected) {
    throw new Error(msg + " (expected " + expected + ", got " + actual + ")");
  }
}

console.log("defineProperty shape-slot regression");

console.log("\nTest 1: repeated fresh data-property definitions on one object");
{
  const obj = {};
  for (let i = 0; i < 64; i++) {
    Object.defineProperty(obj, "p" + i, {
      value: i,
      writable: true,
      enumerable: true,
      configurable: true,
    });
  }

  let sum = 0;
  for (let i = 0; i < 64; i++) sum += obj["p" + i];
  assertEq(sum, (63 * 64) / 2, "all fresh data properties should be readable");
  assertEq(Object.keys(obj).length, 64, "all enumerable fresh properties should be visible");
}
console.log("PASS");

console.log("\nTest 2: fresh non-enumerable property should not leak into keys");
{
  const obj = {};
  Object.defineProperty(obj, "hidden", {
    value: 123,
    enumerable: false,
    configurable: true,
    writable: true,
  });
  obj.visible = 456;

  assertEq(obj.hidden, 123, "hidden property should be readable");
  assertEq(obj.visible, 456, "normal property should still work");
  assertEq(Object.keys(obj).length, 1, "only visible should appear in keys");
  assertEq(Object.keys(obj)[0], "visible", "visible key should be preserved");
}
console.log("PASS");

console.log("\nTest 3: fresh accessor descriptors should keep getter/setter semantics");
{
  const obj = {};
  let backing = 10;

  Object.defineProperty(obj, "value", {
    get() { return backing + 1; },
    set(v) { backing = v * 2; },
    enumerable: true,
    configurable: true,
  });

  assertEq(obj.value, 11, "fresh getter should be active");
  obj.value = 7;
  assertEq(backing, 14, "fresh setter should be active");
  assertEq(obj.value, 15, "getter should still observe updated backing");
}
console.log("PASS");

console.log("\nTest 4: repeated fresh defineProperty on many objects");
{
  let total = 0;
  for (let i = 0; i < 2000; i++) {
    const obj = {};
    Object.defineProperty(obj, "x", {
      value: i,
      writable: true,
      enumerable: true,
      configurable: true,
    });
    Object.defineProperty(obj, "y", {
      value: i + 1,
      writable: true,
      enumerable: false,
      configurable: true,
    });
    total += obj.x + obj.y;
    assertEq(Object.keys(obj).length, 1, "fresh per-object enumerable shape should stay correct");
  }

  assert(total > 0, "loop total should accumulate");
}
console.log("PASS");

console.log("\nTest 5: defining then redefining adjacent fresh slots");
{
  const obj = {};
  Object.defineProperty(obj, "a", {
    value: 1,
    writable: true,
    enumerable: true,
    configurable: true,
  });
  Object.defineProperty(obj, "b", {
    value: 2,
    writable: true,
    enumerable: true,
    configurable: true,
  });
  Object.defineProperty(obj, "a", {
    value: 10,
    writable: true,
    enumerable: true,
    configurable: true,
  });

  assertEq(obj.a, 10, "redefining earlier property should not corrupt later fresh slot");
  assertEq(obj.b, 2, "later fresh slot should remain intact");
}
console.log("PASS");

console.log("\nTest 6: descriptor changes after cached prototype reads");
{
  const base = { field: 10 };
  const middle = Object.create(base);
  const child = Object.create(middle);
  function read(obj) { return obj.field; }
  for (let i = 0; i < 2000; i++) assertEq(read(child), 10, "warm inherited value");
  Object.defineProperty(middle, "field", { configurable: true, get() { return 20; } });
  for (let i = 0; i < 2000; i++) assertEq(read(child), 20, "new getter shadows the inherited field");
  Object.defineProperty(middle, "field", { get() { return 30; } });
  assertEq(read(child), 30, "replacement getter is visible");
  Object.defineProperty(middle, "field", { value: 40, writable: true });
  assertEq(read(child), 40, "getter converts to data");
  Object.defineProperty(middle, "field", { value: 50 });
  assertEq(read(child), 50, "value changes without a descriptor change");
  Object.freeze(middle);
  assertEq(Reflect.set(child, "field", 60), false, "frozen inherited field cannot be shadowed");
  assertEq(read(child), 50, "readonly value is preserved");
}
console.log("PASS");

console.log("\nTest 7: accessor converts to data without a value after cached reads");
{
  const proto = {};
  Object.defineProperty(proto, "x", { get() { return 1; }, configurable: true });
  const obj = Object.create(proto);
  function read(o) { return o.x; }
  for (let i = 0; i < 2000; i++) assertEq(read(obj), 1, "warm inherited getter");
  Object.defineProperty(proto, "x", { writable: true });
  assertEq(read(obj), undefined, "compiled read sees the data property");
  assertEq(obj.x, undefined, "plain read sees the data property");
}
console.log("PASS");

console.log("\nTest 8: redefining identical descriptors keeps compiled readers");
if (typeof Ant !== "undefined" && ["arm64", "x64"].includes(process.arch) && ["darwin", "linux"].includes(process.platform)) {
  const { spawnSync } = require("child_process");
  const source = `
    const sym = Symbol("k");
    const getter = function () { return 1; };
    const proto = { method() { return 2; } };
    Object.defineProperty(proto, "x", { get: getter, configurable: true });
    const obj = Object.create(proto);
    obj[sym] = 3;
    function readGetter(o) { return o.x; }
    function callMethod(o) { return o.method(); }
    function readSymbol(o) { return o[sym]; }
    function warm() {
      let s = 0;
      for (let i = 0; i < 2000; i++) s += readGetter(obj) + callMethod(obj) + readSymbol(obj);
      return s;
    }
    let total = warm() + warm();
    console.error("warm finished");
    for (let round = 0; round < 4; round++) {
      Object.defineProperty(proto, "x", { get: getter, configurable: true });
      Object.defineProperty(obj, sym, { enumerable: true });
      total += warm();
    }
    if (total !== 6 * 2000 * 6) throw Error("wrong total " + total);
  `;
  const child = spawnSync(process.execPath, ["-e", source], {
    env: { ...process.env, ANT_DEBUG: "dump/vm:op-warn" }, encoding: "utf8",
  });
  if (child.status !== 0) throw new Error(child.stderr);
  const [before, after] = child.stderr.split("warm finished");
  assert(after !== undefined, "child should finish warming");
  for (const name of ["readGetter", "callMethod", "readSymbol"]) {
    assert(before.includes("opt compiled func=" + name + " "), name + " should compile while warming:\n" + before);
    assert(!after.includes("func=" + name + " "), name + " should stay compiled:\n" + after);
  }
}
console.log("PASS");

console.log("\nAll shape-slot regression tests passed");
