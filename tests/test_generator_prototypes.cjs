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
  assert.strictEqual(Object.getPrototypeOf(generator()), parent, name);
}

const churn = () => {
  const garbage = [];
  for (let i = 0; i < 60000; i++) garbage[i % 1000] = { i, text: 'x' + i };
};

const fresh = {
  function: () => function* () { yield 1; },
  asyncFunction: () => async function* () { yield 1; },
  method: () => ({ *method() { yield 1; } }).method,
  asyncMethod: () => ({ async *method() { yield 1; } }).method,
  classMethod: () => new (class { *method() { yield 1; } })().method,
  withEval: () => function* () { yield eval('1'); },
  otherContext: () => vm.runInNewContext('(function* () { yield 1; })'),
};
const first = {
  read: (generator) => generator.prototype,
  descriptor: (generator) => Object.getOwnPropertyDescriptor(generator, 'prototype').value,
  bound: (generator) => Object.getPrototypeOf(generator.bind(null)()),
  named: (generator) => { generator.extra = 1; return generator.prototype; },
};

for (const [name, make] of Object.entries(fresh)) {
  for (const [how, find] of Object.entries(first)) {
    const kept = [];
    for (let i = 0; i < (name === 'otherContext' ? 5 : 200); i++) {
      const generator = make();
      kept.push([generator, generator(), generator()]);
    }
    churn();

    for (const [generator, one, two] of kept) {
      const prototype = find(generator);
      assert.strictEqual(Object.getPrototypeOf(one), prototype, `${name} ${how}`);
      assert.strictEqual(Object.getPrototypeOf(two), prototype, `${name} ${how}`);
      assert.strictEqual(Object.getPrototypeOf(generator()), prototype, `${name} ${how}`);
      assert.strictEqual(generator.prototype, prototype, `${name} ${how}`);
      assert.deepStrictEqual(Reflect.ownKeys(prototype), [], `${name} ${how}`);
      assert.strictEqual(Object.getPrototypeOf(prototype), Object.getPrototypeOf(generator).prototype, `${name} ${how}`);
    }
    assert.strictEqual(new Set(kept.map(([generator]) => generator.prototype)).size, kept.length, `${name} ${how}`);
  }
}

const old = Array.from({ length: 300 }, () => ({ *method() { yield 1; } }).method);
churn();
churn();
for (const generator of old) generator();
churn();
churn();
old.forEach((generator, i) => { generator.prototype.id = i; });
churn();
old.forEach((generator, i) => {
  assert.strictEqual(generator().id, i);
  assert.deepStrictEqual(Reflect.ownKeys(generator.prototype), ['id']);
});

assert.strictEqual('prototype' in { method() {} }.method, false);
assert.strictEqual(Object.hasOwn(async () => {}, 'prototype'), false);
assert.deepStrictEqual(Reflect.ownKeys(function () {}.prototype), ['constructor']);

const range = (n) => ({ *[Symbol.iterator]() { for (let i = 0; i < n; i++) yield i; } });
let sum = 0;
for (let i = 0; i < 2000; i++) for (const value of range(3)) sum += value;
assert.strictEqual(sum, 6000);

console.log('ok');
