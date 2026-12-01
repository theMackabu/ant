const assert = require('node:assert');

const MAX = Number.MAX_SAFE_INTEGER;
const spreadable = entries => Object.assign({ length: MAX, [Symbol.isConcatSpreadable]: true }, entries);

const poisoned = spreadable({});
Object.defineProperty(poisoned, 0, { get() { throw new SyntaxError('read'); } });
assert.throws(() => [].concat(poisoned), SyntaxError);

assert.throws(() => [].concat(spreadable({ 0: 'a' })), RangeError);
assert.throws(() => [1].concat(spreadable({})), TypeError);

const order = [];
const tracked = spreadable({});
for (const index of [5, 0, 2]) Object.defineProperty(tracked, index, { enumerable: true, get() { order.push(index); return index * 10; } });
assert.throws(() => [].concat(tracked), RangeError);
assert.deepStrictEqual(order, [0, 2, 5]);

assert.deepStrictEqual([1].concat([2], 3, { length: 2, 0: 'x', [Symbol.isConcatSpreadable]: true }), [1, 2, 3, 'x', , ]);

const emptySpecies = () => { class Loose extends Array { static get [Symbol.species]() { return function () { return {}; }; } } return new Loose(); };

const traps = [];
const proxied = new Proxy({ length: 2 ** 32, 0: 'a', [Symbol.isConcatSpreadable]: true }, {
  ownKeys(target) { traps.push('ownKeys'); return Reflect.ownKeys(target); },
  has(target, key) { traps.push('has ' + String(key)); if (key === '2') throw new EvalError('stop'); return Reflect.has(target, key); },
});
assert.throws(() => [].concat(proxied), EvalError);
assert.deepStrictEqual(traps, ['has 0', 'has 1', 'has 2']);

const inherited = { length: 2 ** 32, [Symbol.isConcatSpreadable]: true, __proto__: { get 0() { throw new SyntaxError('inherited'); } } };
assert.throws(() => [].concat(inherited), SyntaxError);

const growing = { length: 2 ** 32, [Symbol.isConcatSpreadable]: true };
const reads = [];
Object.defineProperty(growing, 0, { enumerable: true, configurable: true, get() {
  reads.push(0);
  Object.defineProperty(growing, 1, { get() { reads.push(1); throw new EvalError('second'); } });
  return 'a';
} });
assert.throws(() => [].concat(growing), EvalError);
assert.deepStrictEqual(reads, [0, 1]);

assert.throws(() => emptySpecies().concat(spreadable({}), 1), TypeError);
assert.throws(() => emptySpecies().concat(spreadable({}), [1]), TypeError);

const sparse = emptySpecies().concat({ length: 2 ** 40, 5: 'x', 7: 'y', [Symbol.isConcatSpreadable]: true });
assert.deepStrictEqual([sparse[5], sparse[7], sparse.length], ['x', 'y', 2 ** 40]);

const writeSource = { length: 2 ** 32, 0: 'a', [Symbol.isConcatSpreadable]: true };
const written = {};
const observing = new Proxy(written, {
  defineProperty(target, key, descriptor) {
    if (key === '0') writeSource[1] = 'added';
    return Reflect.defineProperty(target, key, descriptor);
  },
});
class Observed extends Array { static get [Symbol.species]() { return function () { return observing; }; } }
new Observed().concat(writeSource);
assert.deepStrictEqual([written[0], written[1]], ['a', 'added']);

for (const sameObject of [true, false]) {
  const destination = {};
  const source = sameObject ? destination : Object.create(destination);
  Object.assign(source, { length: 2 ** 32, [Symbol.isConcatSpreadable]: true });
  Object.defineProperty(source, 3, { get() { throw new EvalError('stop'); } });
  class Aliased extends Array {
    static get [Symbol.species]() { return function () { return destination; }; }
  }
  assert.throws(() => new Aliased('seed').concat(source), sameObject ? TypeError : EvalError);
  assert.deepStrictEqual([destination[1], destination[2]], ['seed', 'seed']);
}

const high = emptySpecies().concat({ length: 2 ** 40, 4294967296: 'high', '01': 'not an index', [Symbol.isConcatSpreadable]: true });
assert.deepStrictEqual([high[4294967296], high['01'], high.length], ['high', undefined, 2 ** 40]);

const arrayResult = [];
Object.setPrototypeOf(arrayResult, Object.create(Array.prototype, {
  12345: { set() { assert.fail('concat must define its own result property'); } },
}));
class ArrayResult extends Array { static get [Symbol.species]() { return function () { return arrayResult; }; } }
assert.throws(() => new ArrayResult().concat(spreadable({ 12345: 'x' })), RangeError);
assert.strictEqual(Object.getOwnPropertyDescriptor(arrayResult, '12345').value, 'x');

const tail = emptySpecies().concat({ length: 2 ** 33, 0: 'a', [Symbol.isConcatSpreadable]: true }, 'x', ['y', , 'z'], { length: 2, 1: 'w', [Symbol.isConcatSpreadable]: true });
assert.deepStrictEqual([tail[0], tail[2 ** 33], tail[2 ** 33 + 1], tail[2 ** 33 + 2], tail[2 ** 33 + 3], tail[2 ** 33 + 5], tail.length], ['a', 'x', 'y', undefined, 'z', 'w', 2 ** 33 + 6]);
assert.throws(() => [].concat({ length: 2 ** 33, [Symbol.isConcatSpreadable]: true }, 'x'), RangeError);

const intercepted = [];
Object.defineProperty(Array.prototype, 4294967296, { configurable: true, set(value) { intercepted.push(value); } });
try {
  const emptyLong = () => ({ length: 2 ** 32, [Symbol.isConcatSpreadable]: true });
  assert.throws(() => [].concat(emptyLong(), 'x'), RangeError);
  assert.throws(() => [].concat(emptyLong(), ['x']), RangeError);
} finally {
  delete Array.prototype[4294967296];
}
assert.deepStrictEqual(intercepted, []);

console.log('PASS concat with very long array-likes');
