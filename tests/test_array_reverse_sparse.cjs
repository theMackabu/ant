const assert = require("node:assert/strict");

for (const last of [1023, 1024, 1025, 1026, 3000]) {
  const a = [1, 2, 3];
  a[last] = 7;
  assert.equal(a.reverse(), a);
  assert.equal(a.length, last + 1);
  assert.equal(a[0], 7);
  assert.equal(1 in a, false);
  assert.deepEqual(a.slice(-3), [3, 2, 1]);
  assert.deepEqual(Object.keys(a), ["0", String(last - 2), String(last - 1), String(last)]);
  a.reverse();
  assert.deepEqual(a.slice(0, 3), [1, 2, 3]);
  assert.equal(a[last], 7);
  assert.equal(Object.keys(a).length, 4);
}

const large = [];
for (let i = 0; i < 100000; i++) large[i] = i;
large[370000] = 7;
large.reverse();
assert.equal(large.length, 370001);
assert.equal(large[0], 7);
assert.equal(270000 in large, false);
assert.equal(large[270001], 99999);
assert.equal(large[370000], 0);

const inherited = Object.setPrototypeOf([, 2, 3], [9]);
inherited.reverse();
assert.deepEqual([...inherited], [3, 2, 9]);
assert.equal(Object.hasOwn(inherited, 0), true);

const sealed = Object.seal([1, , 3]);
assert.deepEqual(sealed.reverse(), [3, , 1]);
assert.throws(() => Object.seal([1, ,]).reverse(), TypeError);

const error = new Error("get");
const getter = [1, 2, 3];
Object.defineProperty(getter, 2, { get() { throw error; } });
assert.throws(() => getter.reverse(), e => e === error);
assert.equal(getter[0], 1);

console.log("array reverse sparse ok");
