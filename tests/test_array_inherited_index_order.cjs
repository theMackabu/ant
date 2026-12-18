const assert = require("node:assert");

const log = [];
const proto = new Proxy(Array.prototype, {
  has(target, key) {
    if (key !== "0") return Reflect.has(target, key);
    log.push("has");
    return true;
  },
  get(target, key, receiver) {
    if (key !== "0") return Reflect.get(target, key, receiver);
    log.push("get");
    return 42;
  },
});

const a = Object.setPrototypeOf(new Array(1), proto);
for (const visit of [
  () => a.slice()[0],
  () => a.map(x => x)[0],
  () => a.filter(() => true)[0],
  () => a.reduce((_, x) => x, 0),
  () => { let value; a.forEach(x => { value = x; }); return value; },
  () => a.some(x => x === 42) ? 42 : 0,
]) {
  log.length = 0;
  assert.equal(visit(), 42);
  assert.deepStrictEqual(log, ["has", "get"]);
}

const changing = new Array(2);
Object.defineProperty(changing, "0", {
  get() {
    Object.setPrototypeOf(changing, new Proxy(Array.prototype, {
      get(target, key, receiver) {
        return key === "1" ? 42 : Reflect.get(target, key, receiver);
      },
    }));
    return 0;
  },
});
assert.equal(changing.includes(42), true);

const error = new Error("has");
Object.setPrototypeOf(a, new Proxy(Array.prototype, {
  has() { throw error; },
}));
assert.throws(() => a.map(x => x), e => e === error);

const parent = [0, 1, 7];
const child = Object.setPrototypeOf([3, 4], parent);
assert.equal(child[2], 7);
parent[2] = 8;
assert.equal(child[2], 8);
delete parent[2];
assert.equal(child[2], undefined);
Object.defineProperty(parent, "2", { get() { return this[0] * this[1]; } });
assert.equal(child[2], 12);

const args = [1, 2, 3, 4];
const collect = (...values) => values;
assert.deepStrictEqual(collect(...args), [1, 2, 3, 4]);
delete args[2];
Object.setPrototypeOf(args, parent);
assert.deepStrictEqual(collect(...args), [1, 2, 2, 4]);
assert.deepStrictEqual(collect.apply(null, args), [1, 2, 2, 4]);

console.log("array inherited index order ok");
