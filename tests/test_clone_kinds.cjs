const assert = require('node:assert');
const v8 = require('node:v8');
const { MessageChannel, markAsUncloneable, receiveMessageOnPort } = require('node:worker_threads');

const { port1, port2 } = new MessageChannel();
const ways = {
  structuredClone,
  postMessage: (value) => (port1.postMessage(value), receiveMessageOnPort(port2).message),
  serialize: (value) => v8.deserialize(v8.serialize(value)),
};

const revoked = Proxy.revocable({}, {});
revoked.revoke();

const rejected = {
  '#<Object>': [new Proxy({}, {}), new Proxy(new Proxy({ a: 1 }, {}), {}), (function () { return arguments; })(1)],
  '[object Array]': [new Proxy([1], {})],
  '#<Map>': [new Proxy(new Map(), {})],
  'function named() {}': [function named() {}, new Proxy(function named() {}, {})],
  'Symbol(s)': [Symbol('s')],
  '[object Symbol]': [Object(Symbol('s'))],
  '[object Generator]': [(function* () {})()],
  '#<WeakRef>': [new WeakRef({})],
  '#<WeakMap>': [new WeakMap()],
  '#<Promise>': [Promise.resolve()],
  '#<FinalizationRegistry>': [new FinalizationRegistry(() => {})],
  '': [
    revoked.proxy, [1].values(), new Uint8Array(1).entries(), new Map([[1, 2]]).keys(), new Set([1]).values(), 'ab'[Symbol.iterator](), 'a'.matchAll(/a/g),
    [1].values().map((x) => x), new Intl.NumberFormat('en'), new Intl.Collator('en'),
  ],
};

for (const [way, clone] of Object.entries(ways)) {
  for (const [text, values] of Object.entries(rejected)) for (const value of values) {
    for (const holder of [value, { value }, [value], new Map([[1, value]]), new Set([value]), new Error('x', { cause: value })]) {
      assert.throws(() => clone(holder), (error) => {
        if (way !== 'serialize') assert.strictEqual(error.name, 'DataCloneError');
        if (text) assert.strictEqual(error.message, `${text} could not be cloned.`);
        return true;
      }, `${way} ${text}`);
    }
  }

  const shared = { n: 1 };
  const source = {
    shared, again: shared, list: [1, , 3], map: new Map([[shared, new Set([1])]]), date: new Date(5), regexp: /a/gi, buffer: new Uint8Array([1, 2]),
    boxed: [Object(1), Object('ab'), Object(false), Object(5n)], view: new DataView(new ArrayBuffer(4), 1, 2), raw: new Uint8Array([7]).buffer,
  };
  source.self = source;
  const copy = clone(source);
  assert.strictEqual(copy.self, copy);
  assert.strictEqual(copy.shared, copy.again);
  assert.ok(copy.map.has(copy.shared));
  for (const key of ['shared', 'date', 'regexp', 'boxed', 'raw']) assert.deepStrictEqual(copy[key], source[key], `${way} ${key}`);
  assert.deepStrictEqual([...copy.buffer], [1, 2]);
  assert.strictEqual(copy.view.byteLength, 2);
  assert.strictEqual(clone(new TypeError('text')).message, 'text');
}

process.env.ANT_CLONE_KINDS = 'value';
for (const way of ['structuredClone', 'postMessage']) {
  assert.strictEqual(ways[way](process.env).ANT_CLONE_KINDS, 'value', way);
  assert.deepStrictEqual(ways[way]({ env: process.env }).env, { ...process.env }, way);
}
assert.throws(() => v8.serialize(process.env));

if (markAsUncloneable) for (const way of ['structuredClone', 'postMessage']) {
  const marked = (value) => (markAsUncloneable(value), value);
  for (const value of [{ a: 1 }, new Error('x')]) assert.throws(() => ways[way](marked(value)), { name: 'DataCloneError' }, way);
  for (const value of [[1], new Map(), new Date(0), /a/, new ArrayBuffer(1), Buffer.from('a')]) ways[way](marked(value));
}

port1.close();
console.log('ok');
