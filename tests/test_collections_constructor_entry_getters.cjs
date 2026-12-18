const assert = require("node:assert");

function throwingEntries(index, C) {
  const state = { steps: 0, closed: 0 };
  const item = [{}, "v"];
  Object.defineProperty(item, index, { get() { throw new RangeError("entry"); } });
  const iterable = {
    [Symbol.iterator]() {
      return {
        next() { state.steps++; return { value: item, done: false }; },
        return() { state.closed++; return {}; },
      };
    },
  };
  assert.throws(() => new C(iterable), RangeError);
  assert.deepEqual(state, { steps: 1, closed: 1 });
}

class SubMap extends Map {
  set(key, value) { return super.set(key, value); }
}

for (const C of [Map, WeakMap, SubMap]) {
  throwingEntries(0, C);
  throwingEntries(1, C);
}

function proxiedEntries(C) {
  const state = { steps: 0, closed: 0, traps: 0 };
  const item = [{}];
  Object.setPrototypeOf(item, new Proxy({}, {
    get(_, key) { if (key === "1") { state.traps++; throw new RangeError("trap"); } },
  }));
  const iterable = {
    [Symbol.iterator]() {
      return {
        next() { state.steps++; return { value: item, done: false }; },
        return() { state.closed++; return {}; },
      };
    },
  };
  assert.throws(() => new C(iterable), RangeError);
  assert.deepEqual(state, { steps: 1, closed: 1, traps: 1 });
}

for (const C of [Map, WeakMap, SubMap]) proxiedEntries(C);

const behindProxy = [1];
Object.setPrototypeOf(behindProxy, new Proxy({}, { get: (_, key) => key === "3" ? "inherited" : undefined }));
assert.equal(behindProxy[3], "inherited");
assert.equal(behindProxy[0], 1);

const throwingProto = {};
Object.defineProperty(throwingProto, "3", { get() { throw new RangeError("inherited getter"); } });
const overThrowing = Object.setPrototypeOf([1], throwingProto);
assert.throws(() => overThrowing[3], RangeError);
Object.setPrototypeOf(overThrowing, new Proxy({}, { get() { throw new RangeError("trap"); } }));
assert.throws(() => overThrowing[3], RangeError);

assert.deepEqual([...new Map([[1]])], [[1, undefined]]);
assert.deepEqual([...new Map([[]])], [[undefined, undefined]]);
assert.deepEqual([...new Map([{ 0: "a", 1: "b" }])], [["a", "b"]]);
assert.deepEqual([...new Map([[1, 2, 3]])], [[1, 2]]);
assert.deepEqual([...new Map([Math.max])], [[undefined, undefined]]);
assert.throws(() => new Map(["ab"]), TypeError);
assert.throws(() => new Map([1]), TypeError);
assert.throws(() => new WeakMap([[1, 2]]), Error);

const key = {};
assert.equal(new WeakMap([[key]]).has(key), true);
assert.equal(new WeakMap([{ 0: key, 1: 7 }]).get(key), 7);

const viaGet = new Array(1);
Object.setPrototypeOf(viaGet, new Proxy(Array.prototype, {
  get(target, key, receiver) { return key === "0" ? 42 : Reflect.get(target, key, receiver); },
}));
assert.equal(viaGet[0], 42);
assert.equal(viaGet.indexOf(42), -1);
assert.equal(viaGet.lastIndexOf(42), -1);
assert.equal(viaGet.includes(42), true);

const viaHas = new Array(2);
Object.setPrototypeOf(viaHas, new Proxy(Array.prototype, {
  has(target, key) { return key === "1" || Reflect.has(target, key); },
  get(target, key, receiver) { return key === "1" ? 7 : Reflect.get(target, key, receiver); },
}));
assert.equal(viaHas.indexOf(7), 1);
assert.equal(viaHas.lastIndexOf(7), 1);
assert.equal(viaHas.includes(7), true);

function selfDeleting() {
  const arr = [1, 2];
  Object.defineProperty(arr, 0, { configurable: true, get() { delete arr[0]; return undefined; } });
  return arr;
}
assert.equal(selfDeleting().indexOf(undefined), 0);
assert.equal(selfDeleting().lastIndexOf(undefined), 0);
assert.equal(selfDeleting().includes(undefined), true);

console.log("collections constructor entry getters ok");
