const assert = require('node:assert');
const vm = require('node:vm');

class Text extends String {
  extra = 1;
}

const change = (edit) => () => {
  const text = new String('abc');
  edit(text);
  return text;
};

const holders = {
  constructed: () => new String('abc'),
  boxed: () => Object('abc'),
  sloppyThis: () => Function('return this').call('abc'),
  subclass: () => new Text('abc'),
  reflect: () => Reflect.construct(String, ['abc'], class {}),
  objectProto: () => Reflect.construct(String, ['abc'], Object.assign(function () {}, { prototype: Object.prototype })),
  otherContext: () => vm.runInNewContext("new String('abc')"),
  cloned: () => structuredClone(new String('abc')),
  frozen: change(Object.freeze),
  sealed: change(Object.seal),
  noProto: change((text) => Object.setPrototypeOf(text, null)),
  newProto: change((text) => Object.setPrototypeOf(text, { other: 1 })),
  manyKeys: change((text) => { for (let i = 0; i < 80; i++) text['key' + i] = i; }),
  deletedKeys: change((text) => { text.x = text.y = text.z = 1; delete text.x; delete text.z; }),
  ownIndex: change((text) => { text[7] = 'seven'; }),
  accessor: change((text) => Object.defineProperty(text, 'x', { get: () => 1, configurable: true })),
  symbol: change((text) => { text[Symbol.for('x')] = 1; }),
};

const strictStore = new Function('object', 'key', 'value', '"use strict"; object[key] = value;');
const sloppyStore = new Function('object', 'key', 'value', 'object[key] = value; return object[key];');
const read = (object, key) => object[key];

for (let round = 0; round < 300; round++) {
  for (const [name, make] of Object.entries(holders)) {
    const children = [Object.create(make()), Object.create(Object.create(make())), Object.setPrototypeOf(function () {}, make())];
    for (const child of children) {
      assert.strictEqual(read(child, 1), 'b', name);
      assert.strictEqual(read(child, '2'), 'c', name);
      assert.strictEqual(read(child, 3), undefined, name);
      assert.strictEqual(read(child, name === 'ownIndex' ? 7 : 8), name === 'ownIndex' ? 'seven' : undefined, name);
      assert.strictEqual(Reflect.get(child, 0), 'a', name);
      assert.strictEqual(1 in child && !Object.hasOwn(child, 1), true, name);
      assert.strictEqual(sloppyStore(child, 1, 5), 'b', name);
      assert.throws(() => strictStore(child, 1, 5), TypeError, name);
      assert.strictEqual(Reflect.set(child, 1, 5), false, name);
      assert.strictEqual(Object.hasOwn(child, 1), false, name);
      assert.strictEqual(sloppyStore(child, 5, 5), 5, name);
      Object.defineProperty(child, 1, { value: 'own', writable: true, configurable: true });
      assert.strictEqual(read(child, 1), 'own', name);
      assert.strictEqual(delete child[1] && read(child, 1), 'b', name);
    }
  }
}

const array = () => Object.setPrototypeOf([, 'q', ,], new String('abc'));
for (let round = 0; round < 300; round++) {
  assert.strictEqual([].join.call(Object.create(new String('ab')), '-'), 'a-b');
  assert.deepStrictEqual([].map.call(array(), (x) => x), ['a', 'q', 'c']);
  assert.deepStrictEqual([].flat.call(array()), ['a', 'q', 'c']);
  assert.strictEqual([].includes.call(array(), 'c'), true);
  assert.strictEqual([].includes.call(array(), undefined), false);
  assert.strictEqual([].indexOf.call(array(), 'c'), 2);
  assert.strictEqual(array()[0], 'a');
  assert.strictEqual(sloppyStore(array(), 0, 1), 'a');
  assert.throws(() => strictStore(array(), 2, 1), TypeError);
  assert.strictEqual({ __proto__: new String('abc'), read(key) { return super[key]; } }.read(1), 'b');
}

const empty = Object.create(new String(''));
empty[0] = 'mine';
assert.strictEqual(empty[0], 'mine');
assert.strictEqual(Object.create(String.prototype)[0], undefined);

const enumerable = (object, key) => Object.prototype.propertyIsEnumerable.call(object, key);
const hidden = [1, 2];
Object.defineProperty(hidden, 1, { enumerable: false });
assert.strictEqual(enumerable(hidden, 0), true);
assert.strictEqual(enumerable(hidden, 1), false);
assert.strictEqual(enumerable(Object.setPrototypeOf([, 1], { 0: 'inherited' }), 0), false);
assert.strictEqual(enumerable(array(), 0), false);
assert.strictEqual(enumerable(new Uint8Array(2), 1), true);
assert.strictEqual(enumerable(new Uint8Array(2), 2), false);

console.log('ok');
