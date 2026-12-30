const assert = require('node:assert');

const makers = {
  promise: () => Promise.resolve(1),
  subclass: () => new (class extends Promise {})((resolve) => resolve()),
  generator: () => (function* () {})(),
  asyncGenerator: () => (async function* () {})(),
  array: () => [1, 2],
  arraySubclass: () => new (class extends Array {})(3),
  arguments: () => (function () { return arguments; })(1, 2),
  function: () => function () {},
  class: () => class {},
  map: () => new Map(),
  object: () => ({}),
};

const reads = {
  key: (object, key) => object[key],
  optional: (object, key) => object?.[key],
  reflect: (object, key) => Reflect.get(object, key),
  receiver: (object, key, make) => Reflect.get(make(), key, object) ?? object[key],
  destructured: (object, key) => { const { [key]: value } = object; return value; },
  spread: (object, key) => ({ ...object })[key],
  rest: (object, key) => { const { missing, ...others } = object; return others[key]; },
  assignSource: (object, key) => Object.assign({}, object)[key],
};

const listed = {
  values: (object, key) => Object.values(object).at(-1),
  entries: (object, key) => Object.entries(object).at(-1)[1],
};

const writes = {
  key: (object, key) => { object[key] = 1; },
  reflect: (object, key) => { Reflect.set(object, key, 1); },
  assignTarget: (object, key) => { assert.strictEqual(Object.assign(object, { [key]: 1 }), object); },
};

for (const [name, make] of Object.entries(makers)) {
  for (const key of ['named', '7', Symbol('symbol')]) {
    for (const inherited of [false, true]) {
      const object = make();
      let holder = object;
      if (inherited) Object.setPrototypeOf(object, holder = Object.create(Object.getPrototypeOf(object)));

      let written;
      Object.defineProperty(holder, key, {
        enumerable: true,
        get() { return this === object; },
        set() { written = this; },
      });

      const used = { ...reads, ...(typeof key === 'symbol' || inherited ? {} : listed) };
      for (const [way, read] of Object.entries(used)) {
        if (inherited && ['spread', 'rest', 'assignSource'].includes(way)) continue;
        for (let i = 0; i < 40; i++) assert.strictEqual(read(object, key, make), true, `${name} ${String(key)} ${way} ${inherited}`);
      }
      for (const [way, write] of Object.entries(writes)) {
        for (let i = 0; i < 40; i++) {
          written = undefined;
          write(object, key);
          assert.ok(written === object, `${name} ${String(key)} set ${way} ${inherited}`);
        }
      }
    }
  }
}

class Later extends Promise {
  get next() { return this.then((value) => value + 1); }
}
const name = 'next';
assert.ok(Later.resolve(1)[name] instanceof Later);

class Stack extends Array {
  get text() { return JSON.stringify(this); }
  get real() { return Array.isArray(this); }
}
for (const key of ['text']) assert.strictEqual(Stack.from([1, 2, 3])[key], '[1,2,3]');
for (const key of ['real']) assert.strictEqual(Stack.from([1])[key], true);

const base = Object.defineProperty([1, 2], '5', { get() { return this; } });
const child = { __proto__: base, read(key) { return super[key]; } };
assert.strictEqual(child.read('5'), child);
assert.strictEqual(child.read('0'), 1);
assert.strictEqual(child.read('length'), 6);
assert.strictEqual(child.read('4'), undefined);

(function (first) {
  first = 9;
  assert.strictEqual(Reflect.get(arguments, '0', {}), 9);
  assert.strictEqual(Reflect.get(arguments, 'length', {}), 1);
})(1);

Later.resolve(1)[name].then((value) => {
  assert.strictEqual(value, 2);
  console.log('ok');
});
