const assert = require('node:assert');
const vm = require('node:vm');

const read = (o) => o.length;
const locked = (value) => ({ value, writable: false, enumerable: false, configurable: false });
const boxed = Object('abcd'), sloppy = (function () { return this; }).call('xyz'), made = new String('ab');
const derived = Reflect.construct(String, ['abc'], class extends String {}), accented = Object('hé😀');

for (const [object, length] of [[boxed, 4], [sloppy, 3], [made, 2], [derived, 3], [accented, 4], [String.prototype, 0]]) {
  for (let i = 0; i < 1500; i++) assert.strictEqual(read(object), length);
  assert.deepStrictEqual(Object.getOwnPropertyDescriptor(object, 'length'), locked(length));
  assert.strictEqual(read(Object.create(object)), length);
  assert.strictEqual(read(Object.setPrototypeOf({}, object)), length);
  assert.strictEqual(Reflect.set(object, 'length', 9), false);
  assert.strictEqual(Reflect.deleteProperty(object, 'length'), false);
  assert.strictEqual(Reflect.ownKeys(object).filter((key) => key === 'length').length, 1);
}

Object.prototype.length = 9;
assert.deepStrictEqual([boxed, sloppy, String.prototype, {}, Object.create(String.prototype)].map(read), [4, 3, 0, 9, 0]);
delete Object.prototype.length;

assert.deepStrictEqual(Reflect.ownKeys(boxed), ['0', '1', '2', '3', 'length']);
assert.deepStrictEqual(Object.keys(sloppy), ['0', '1', '2']);
assert.strictEqual(JSON.stringify({ boxed }), '{"boxed":"abcd"}');
assert.deepStrictEqual([...boxed], ['a', 'b', 'c', 'd']);
assert.strictEqual(structuredClone(boxed).length, 4);
assert.strictEqual(vm.runInNewContext('[Object("abc"), String.prototype, Object.create(String.prototype)]').map(read).join(), '3,0,0');
for (const value of [1, true, Symbol('s'), 2n]) assert.strictEqual(Object(value).length, undefined);
console.log('ok');
