const assert = require('node:assert');
const vm = require('node:vm');

const object = { *method() { yield 1; }, async *asyncMethod() { yield 1; }, *[Symbol.iterator]() { yield 1; } };
class Holder {
  *method() { yield 1; }
  static *fixed() { yield 1; }
  async *asyncMethod() { yield 1; }
  *#hidden() { yield 1; }
  static hidden = new Holder().#hidden;
}

const GeneratorFunction = Object.getPrototypeOf(function* () {}).constructor;
const AsyncGeneratorFunction = Object.getPrototypeOf(async function* () {}).constructor;
const generators = {
  function: function* () { yield 1; },
  asyncFunction: async function* () { yield 1; },
  method: object.method,
  asyncMethod: object.asyncMethod,
  iterator: object[Symbol.iterator],
  classMethod: Holder.prototype.method,
  staticMethod: Holder.fixed,
  classAsyncMethod: Holder.prototype.asyncMethod,
  privateMethod: Holder.hidden,
  dynamic: GeneratorFunction('yield 1'),
  asyncDynamic: AsyncGeneratorFunction('yield 1'),
  otherContext: vm.runInNewContext('({ *method() { yield 1; } }).method'),
};

for (const [name, generator] of Object.entries(generators)) {
  const parent = Object.getPrototypeOf(generator).prototype;
  for (let i = 0; i < 300; i++) {
    const instance = generator();
    assert.strictEqual(Object.getPrototypeOf(instance), generator.prototype, name);
    assert.strictEqual(instance instanceof generator, true, name);
    assert.notStrictEqual(instance.constructor, generator, name);
  }
  assert.deepStrictEqual(Reflect.ownKeys(generator.prototype), [], name);
  assert.strictEqual(Object.getPrototypeOf(generator.prototype), parent, name);
  assert.deepEqual(Object.getOwnPropertyDescriptor(generator, 'prototype'), {
    value: generator.prototype, writable: true, enumerable: false, configurable: false,
  }, name);
  assert.throws(() => new generator(), TypeError, name);

  const own = Object.create(parent, { extra: { value: 7 } });
  generator.prototype = own;
  assert.strictEqual(generator().extra, 7, name);
  assert.strictEqual(Object.getPrototypeOf(generator.bind(null)()), own, name);
  generator.prototype = null;
  if (name !== 'otherContext') assert.strictEqual(Object.getPrototypeOf(generator()), parent, name);
}

assert.strictEqual('prototype' in { method() {} }.method, false);
assert.strictEqual(Object.hasOwn(async () => {}, 'prototype'), false);
assert.deepStrictEqual(Reflect.ownKeys(function () {}.prototype), ['constructor']);

const range = (n) => ({ *[Symbol.iterator]() { for (let i = 0; i < n; i++) yield i; } });
let sum = 0;
for (let i = 0; i < 2000; i++) for (const value of range(3)) sum += value;
assert.strictEqual(sum, 6000);

console.log('ok');
