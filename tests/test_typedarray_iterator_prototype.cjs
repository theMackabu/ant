const assert = require('node:assert');

const arrayIterator = Object.getPrototypeOf([][Symbol.iterator]());
const original = arrayIterator.next;
const bytes = new Uint8Array([1, 2, 3]);

for (const name of ['values', 'keys', 'entries']) {
  const iterator = bytes[name]();
  assert.strictEqual(Object.getPrototypeOf(iterator), arrayIterator);
  assert.strictEqual(iterator[Symbol.toStringTag], 'Array Iterator');
  assert.strictEqual(Object.prototype.toString.call(iterator), '[object Array Iterator]');
}
assert.deepStrictEqual([...new Float32Array([1.5, 2.5]).entries()], [[0, 1.5], [1, 2.5]]);
assert.deepStrictEqual([...new BigInt64Array([1n, -2n])], [1n, -2n]);
assert.deepStrictEqual([...Buffer.from('ab').keys()], [0, 1]);
assert.deepStrictEqual([...Array.prototype.values.call(bytes)], [1, 2, 3]);
assert.deepStrictEqual([...Array.prototype.entries.call({ length: 2, 0: 'a' })], [[0, 'a'], [1, undefined]]);

function sum(list) {
  let total = 0;
  for (const value of list) total += value;
  return total;
}
for (let i = 0; i < 2000; i++) assert.strictEqual(sum(bytes) + sum([4, 5]), 15);

let calls = 0;
arrayIterator.next = function () { calls++; return original.call(this); };
const seen = [sum(bytes), [...bytes].length, new Set(bytes).size, Array.from(bytes).length, sum([4, 5])];
const counted = calls;
arrayIterator.next = original;
assert.deepStrictEqual(seen, [6, 3, 3, 3, 9]);
assert.strictEqual(counted, 19);

delete arrayIterator.next;
let failure;
try { sum(bytes); } catch (error) { failure = error; }
arrayIterator.next = original;
assert.ok(failure instanceof TypeError);
assert.strictEqual(sum(bytes), 6);
console.log('ok');
