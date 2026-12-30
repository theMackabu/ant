const assert = require('node:assert');

const prototypes = {
  promise: Promise.resolve(1),
  generator: (function* () {})(),
  asyncGenerator: (async function* () {})(),
  function: function () {},
  class: class {},
  builtin: parseInt,
  method: Array.prototype.map,
  array: [1],
  map: new Map(),
  proxy: new Proxy({}, {}),
  object: {},
};

const target = (prototype) => {
  const constructor = function () {};
  constructor.prototype = prototype;
  return constructor;
};
const construct = (Base, ...args) => (prototype) => Reflect.construct(Base, args, target(prototype));

const ways = {
  literal: (prototype) => ({ __proto__: prototype }),
  literalWithProperties: (prototype) => ({ a: 1, __proto__: prototype, b: 2, method() {} }),
  create: (prototype) => Object.create(prototype),
  setPrototypeOf: (prototype) => Object.setPrototypeOf({}, prototype),
  new: (prototype) => new (target(prototype))(),
  generator: (prototype) => { const make = function* () {}; make.prototype = prototype; return make(); },
  asyncGenerator: (prototype) => { const make = async function* () {}; make.prototype = prototype; return make(); },
  Object: construct(Object),
  Array: construct(Array),
  Map: construct(Map),
  Set: construct(Set),
  WeakMap: construct(WeakMap),
  WeakSet: construct(WeakSet),
  WeakRef: construct(WeakRef, {}),
  FinalizationRegistry: construct(FinalizationRegistry, () => {}),
  Promise: construct(Promise, () => {}),
  ArrayBuffer: construct(ArrayBuffer, 1),
  SharedArrayBuffer: construct(SharedArrayBuffer, 1),
  DataView: construct(DataView, new ArrayBuffer(1)),
  Uint8Array: construct(Uint8Array, 1),
  URLSearchParams: construct(URLSearchParams),
};

for (const [way, make] of Object.entries(ways)) {
  for (const [name, prototype] of Object.entries(prototypes)) {
    for (let i = 0; i < 40; i++) assert.ok(Object.getPrototypeOf(make(prototype)) === prototype, `${way} ${name}`);
  }
}

const parent = Object.assign(Promise.resolve(1), { own: 'own' });
const child = { __proto__: parent, own2: 2, read() { return super.own; } };
assert.strictEqual(child.own, 'own');
assert.strictEqual(child.read(), 'own');
assert.ok(child instanceof Promise);

for (const value of [5, 'text', true, undefined, Symbol('x')]) assert.strictEqual(Object.getPrototypeOf({ __proto__: value }), Object.prototype);
assert.strictEqual(Object.getPrototypeOf({ __proto__: null }), null);
for (const value of [5, null, undefined]) {
  assert.strictEqual(Object.getPrototypeOf(ways.ArrayBuffer(value)), ArrayBuffer.prototype);
  assert.strictEqual(Object.getPrototypeOf(ways.DataView(value)), DataView.prototype);
  assert.strictEqual(Object.getPrototypeOf(ways.generator(value)), Object.getPrototypeOf(function* () {}).prototype);
}

console.log('ok');
