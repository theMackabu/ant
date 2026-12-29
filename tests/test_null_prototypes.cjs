const assert = require('node:assert');

const holders = {
  function: () => function named(a) {},
  arrow: () => (a) => a,
  class: () => class {},
  method: () => ({ method() {} }).method,
  async: () => async () => {},
  generator: () => function* () {},
  bound: () => (function () {}).bind(),
  native: () => Date.now,
  arguments: () => (function () { return arguments; })(1, 2),
  array: () => [1, 2],
  promise: () => Promise.resolve(1),
  iterator: () => (function* () {})(),
};

const names = ['constructor', 'toString', 'valueOf', 'call', 'apply', 'bind', 'push', 'then', 'hasOwnProperty', '__proto__', 'caller', 'arguments'];
const readers = names.map((name) => new Function('object', `return object.${name};`));
const read = (object, name) => object[name];
const has = (object, name) => name in object;

for (const [kind, make] of Object.entries(holders)) {
  const normal = make();
  for (let i = 0; i < 500; i++) assert.notStrictEqual(readers[1](normal), undefined, kind);

  const bare = Object.setPrototypeOf(make(), null);
  for (let i = 0; i < 500; i++) {
    for (let k = 0; k < names.length; k++) {
      assert.strictEqual(readers[k](bare), undefined, `${kind}.${names[k]}`);
      assert.strictEqual(read(bare, names[k]), undefined, `${kind}[${names[k]}]`);
      assert.strictEqual(has(bare, names[k]), false, `${names[k]} in ${kind}`);
      assert.strictEqual(Reflect.get(bare, names[k]), undefined, `Reflect.get ${kind}.${names[k]}`);
    }
  }
  assert.strictEqual(Symbol.hasInstance in bare, false, kind);
  assert.throws(() => String(bare), TypeError, kind);
  assert.throws(() => `${bare}`, TypeError, kind);

  Object.setPrototypeOf(bare, { __proto__: null, toString: 5 });
  assert.strictEqual(readers[1](bare), 5, kind);
  assert.strictEqual(readers[0](bare), undefined, kind);
  if (kind === 'native') Object.setPrototypeOf(bare, Function.prototype);
  assert.notStrictEqual(readers[1](make()), undefined, kind);
}

const keys = (object) => { const found = []; for (const key in object) found.push(key); return found.join(); };
const promise = Object.assign(Promise.resolve(1), { own: 1 });
const iterator = Object.assign((function* () {})(), { own: 1 });
assert.strictEqual(keys(promise), 'own');
assert.strictEqual(keys(iterator), 'own');

Object.prototype.inherited = Function.prototype.shared = Promise.prototype.shared = 1;
try {
  assert.strictEqual(keys(promise), 'own,shared,inherited');
  assert.strictEqual(keys(iterator), 'own,inherited');
  assert.strictEqual(keys(Math.max), 'shared,inherited');
  assert.strictEqual(keys(Object.setPrototypeOf(promise, null)), 'own');
} finally {
  delete Object.prototype.inherited;
  delete Function.prototype.shared;
  delete Promise.prototype.shared;
}

console.log('ok');
