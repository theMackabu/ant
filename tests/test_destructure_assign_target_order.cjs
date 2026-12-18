const assert = require("node:assert");

function endless() {
  const state = { steps: 0, closed: 0 };
  state.iterable = {
    [Symbol.iterator]() {
      return {
        next() { state.steps++; return { value: state.steps, done: false }; },
        return() { state.closed++; return {}; },
      };
    },
  };
  return state;
}

function boom() { throw "in lhs"; }

let s = endless();
assert.throws(() => { [...{}[boom()]] = s.iterable; }, (e) => e === "in lhs");
assert.deepEqual([s.steps, s.closed], [0, 1]);

s = endless();
assert.throws(() => { [{}[boom()]] = s.iterable; }, (e) => e === "in lhs");
assert.deepEqual([s.steps, s.closed], [0, 1]);

s = endless();
assert.throws(() => { [boom().x] = s.iterable; }, (e) => e === "in lhs");
assert.deepEqual([s.steps, s.closed], [0, 1]);

const log = [];
const target = {};
const obj = () => (log.push("obj"), target);
const key = (k) => (log.push("key:" + k), k);
const source = {
  [Symbol.iterator]() {
    let i = 0;
    return {
      next() { log.push("next"); return { value: ++i, done: i > 3 }; },
      return() { log.push("return"); return {}; },
    };
  },
};

[obj().a, obj()[key("b")] = log.push("default"), ...obj()[key("rest")]] = source;
assert.deepEqual(target, { a: 1, b: 2, rest: [3] });
assert.deepEqual(log, ["obj", "next", "obj", "key:b", "next", "obj", "key:rest", "next", "next"]);

log.length = 0;
const from = {
  get p() { log.push("get p"); return 1; },
  get q() { log.push("get q"); return undefined; },
  get r() { log.push("get r"); return 3; },
};
const out = {};
const dst = () => (log.push("dst"), out);
({ p: dst().p, [key("q")]: dst()[key("Q")] = 2, ...dst().rest } = from);
assert.deepEqual(out, { p: 1, Q: 2, rest: { r: 3 } });
assert.deepEqual(log, ["dst", "get p", "key:q", "dst", "key:Q", "get q", "dst", "get r"]);

class Box {
  #v = 0;
  static fill(box, values) { [box.#v, ...box.rest] = values; return box.#v; }
}
const box = new Box();
assert.equal(Box.fill(box, [5, 6, 7]), 5);
assert.deepEqual(box.rest, [6, 7]);

let a, b;
[a, [b, ...target.tail]] = [1, [2, 3, 4]];
assert.deepEqual([a, b, target.tail], [1, 2, [3, 4]]);

function* gen() { [target.g, target.h = yield 1] = [10]; }
const it = gen();
it.next();
it.next(20);
assert.deepEqual([target.g, target.h], [10, 20]);

let turn = 0;
const shifting = { toString() { return "k" + turn; } };
const picked = {};
({ [shifting]: (turn++, picked).x } = { k0: "first", k1: "second" });
assert.equal(picked.x, "first");

function checkReceiver(mode) {
  const first = {}, second = {};
  let receiver = first;
  if (mode === "element") [receiver[(receiver = second, "x")]] = [42];
  if (mode === "property") ({ value: receiver[(receiver = second, "x")] } = { value: 42 });
  if (mode === "rest") [...receiver[(receiver = second, "x")]] = [42];
  assert.deepStrictEqual(first, { x: mode === "rest" ? [42] : 42 });
  assert.deepStrictEqual(second, {});
}

for (const mode of ["element", "property", "rest"]) checkReceiver(mode);

console.log("destructure assign target order ok");
