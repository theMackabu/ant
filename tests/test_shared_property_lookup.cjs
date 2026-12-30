const assert = require('node:assert');

const receiver = {};
const inheritor = () => ({ __proto__: null, read(key) { return super[key]; } });
const through = (parent) => {
  const reader = inheritor();
  Object.setPrototypeOf(reader, parent);
  return reader;
};

const parents = {
  promise: Promise.resolve(1),
  generator: (function* () {})(),
  array: [7],
  function: function () {},
  builtin: parseInt,
  map: new Map(),
  arguments: (function () { return arguments; })(7),
  string: new String('7'),
};

for (const [name, parent] of Object.entries(parents)) {
  parent.own = name;
  Object.defineProperty(parent, 'self', { configurable: true, get() { return this; } });
  const child = Object.create(parent), reader = through(parent), proxy = new Proxy(parent, {});

  for (let i = 0; i < 50; i++) {
    for (const key of ['own']) {
      assert.strictEqual(child[key], name);
      assert.strictEqual(reader.read(key), name);
      assert.strictEqual(proxy[key], name);
      assert.strictEqual(Reflect.get(parent, key, receiver), name);
      assert.strictEqual(Reflect.get(child, key, receiver), name);
    }
    for (const key of ['self']) {
      assert.ok(child[key] === child, name);
      assert.ok(reader.read(key) === reader, name);
      assert.ok(proxy[key] === proxy, name);
      assert.ok(Reflect.get(child, key, receiver) === receiver, name);
    }
    for (const key of ['missing', '9']) {
      assert.strictEqual(child[key], undefined);
      assert.strictEqual(reader.read(key), undefined);
      assert.strictEqual(Reflect.get(parent, key, receiver), undefined);
    }
  }
  delete parent.own;
  delete parent.self;
}

const plain = { a: 1 }, proxy = new Proxy(plain, {}), nested = new Proxy(proxy, {}), reader = through(plain);
for (const key of ['a\0b', 'a\0']) {
  const reads = () => [plain[key], proxy[key], nested[key], reader.read(key), Object.create(proxy)[key], Reflect.get(plain, key), Reflect.get(plain, key, receiver)];
  assert.deepStrictEqual(reads(), Array(7).fill(undefined));
  plain[key] = 2;
  assert.deepStrictEqual(reads(), Array(7).fill(2));
}
const long = 'n'.repeat(5000);
plain[long] = 3;
assert.strictEqual(proxy[long], 3);

(function (first, second) {
  first = 9;
  assert.strictEqual(Reflect.get(arguments, '0', receiver), 9);
  assert.strictEqual(Reflect.get(arguments, 'length', receiver), 2);
  assert.strictEqual(through(arguments).read('1'), 2);
  Object.defineProperty(arguments, 0, { get() { return this; } });
  assert.strictEqual(Reflect.get(arguments, '0', receiver), receiver);
})(1, 2);

const description = 'description', symbol = Symbol('text');
assert.strictEqual(symbol[description], 'text');
assert.strictEqual(Object(symbol)[description], 'text');
assert.strictEqual(Reflect.get(Symbol.prototype, description, symbol), 'text');

const setters = [];
for (const key of ['setter', Symbol('setter')]) {
  Object.defineProperty(Number.prototype, key, { configurable: true, set(value) { 'use strict'; setters.push([this, value]); } });
  (5)[key] = 1;
  delete Number.prototype[key];
}
assert.deepStrictEqual(setters, [[5, 1], [5, 1]]);

console.log('ok');
