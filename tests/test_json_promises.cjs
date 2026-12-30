const assert = require('node:assert');

const makers = {
  promise: () => Promise.resolve(1),
  asyncCall: () => (async () => {})(),
  subclass: () => new (class extends Promise {})((resolve) => resolve()),
  generator: () => (function* () {})(),
  asyncGenerator: () => (async function* () {})(),
};

for (const [name, make] of Object.entries(makers)) {
  assert.strictEqual(JSON.stringify(make()), '{}', name);
  assert.strictEqual(JSON.stringify({ a: make(), b: 1 }), '{"a":{},"b":1}', name);
  assert.strictEqual(JSON.stringify([make(), undefined, make()]), '[{},null,{}]', name);
  assert.strictEqual(JSON.stringify({ x: 1 }, (key, value) => key === 'x' ? make() : value), '{"x":{}}', name);

  const value = Object.assign(make(), { word: 'w', list: [1, { deep: make() }], skipped: undefined, call() {}, 2: 'two', 1: 'one' });
  Object.defineProperty(value, 'hidden', { value: 1 });
  Object.defineProperty(value, 'computed', { enumerable: true, get: () => 5 });
  const text = '{"1":"one","2":"two","word":"w","list":[1,{"deep":{}}],"computed":5}';
  for (let i = 0; i < 100; i++) assert.strictEqual(JSON.stringify(value), text, name);
  assert.strictEqual(JSON.stringify({ value }), `{"value":${text}}`, name);
  assert.strictEqual(JSON.stringify(value, ['word', '2']), '{"word":"w","2":"two"}', name);
  assert.strictEqual(JSON.stringify({ value: Object.assign(make(), { a: 1 }) }, null, 2), '{\n  "value": {\n    "a": 1\n  }\n}', name);

  const holders = [];
  JSON.stringify(value, function (key, item) { if (this === value) holders.push(key); return item; });
  assert.deepStrictEqual(holders, ['1', '2', 'word', 'list', 'skipped', 'call', 'computed'], name);

  value.toJSON = function (key) { return { same: this === value, key }; };
  assert.strictEqual(JSON.stringify([value]), '[{"same":true,"key":"0"}]', name);
  delete value.toJSON;

  value.self = [value];
  assert.throws(() => JSON.stringify(value), TypeError, name);
  assert.throws(() => JSON.stringify({ value }), TypeError, name);
}

const generatorPrototype = Object.getPrototypeOf(function* () {}).prototype;
Promise.prototype.toJSON = generatorPrototype.toJSON = () => 'inherited';
assert.strictEqual(JSON.stringify([makers.promise(), makers.subclass(), makers.generator()]), '["inherited","inherited","inherited"]');
delete Promise.prototype.toJSON;
delete generatorPrototype.toJSON;
assert.strictEqual(JSON.stringify([makers.promise(), makers.generator()]), '[{},{}]');

console.log('ok');
