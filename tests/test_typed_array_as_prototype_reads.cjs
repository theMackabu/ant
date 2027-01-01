const assert = require('node:assert');

const over = (target, proto) => Object.setPrototypeOf(target, proto);
const args = (...values) => (function () { return arguments; })(...values);
const read = (target, count) => Array.from({ length: count }, (_, i) => target[i]);

assert.deepStrictEqual(read(over([, 'own'], new Uint8Array([7, 8, 9])), 4), [7, 'own', 9, undefined]);
assert.deepStrictEqual(read(over(args('own'), new Uint8Array([7, 8])), 3), ['own', 8, undefined]);
assert.deepStrictEqual(read(over([,], Object.create(new Float64Array([1.5]))), 2), [1.5, undefined]);
assert.deepStrictEqual(read(over([,], over([, 'middle'], Buffer.from([1, 2, 3]))), 3), [1, 'middle', 3]);

const above = Object.create(Uint8Array.prototype, {
  0: { get: () => 'hidden' },
  2: { value: 'hidden' },
  7: { get: () => 'hidden' },
  name: { get() { return this; } },
});
const bytes = over(new Uint8Array([5]), above);
for (const target of [bytes, Object.create(bytes), over([], bytes), over(args(), bytes), over(function () {}, bytes), Object.create(Object.create(bytes))]) {
  assert.deepStrictEqual(read(target, 9), [5, ...new Array(8).fill(undefined)]);
  assert.deepStrictEqual([0, 2, 7, '0', '7'].map((key) => key in target), [true, false, false, true, false]);
  assert.strictEqual(Reflect.get(target, 7), undefined);
}
assert.strictEqual(Object.create(bytes).name instanceof Uint8Array, true);
const child = Object.create(bytes);
assert.strictEqual(child.name, child);

const sparse = over([, 1, ,], new Uint8Array([4]));
assert.strictEqual(Array.prototype.join.call(sparse), '4,1,');
assert.strictEqual(Array.prototype.includes.call(sparse, 4), true);
assert.strictEqual(Array.prototype.indexOf.call(sparse, 4), 0);
assert.deepStrictEqual([...Array.prototype.values.call(sparse)], [4, 1, undefined]);

const asked = [];
const watched = over([, 1], new Proxy(Array.prototype, {
  has(target, key) { asked.push(key); return Reflect.has(target, key); },
}));
assert.deepStrictEqual([...watched.flat()], [1]);
assert.deepStrictEqual(asked, ['0']);

class List extends Array {}
const list = new List(3);
list[1] = 'own';
assert.deepStrictEqual(read(list, 5), [undefined, 'own', undefined, undefined, undefined]);
List.prototype[2] = 'inherited';
assert.deepStrictEqual(read(list, 5), [undefined, 'own', 'inherited', undefined, undefined]);
Object.defineProperty(List.prototype, 4, { get() { return this.length; } });
assert.deepStrictEqual(read(list, 5), [undefined, 'own', 'inherited', undefined, 3]);
console.log('ok');
