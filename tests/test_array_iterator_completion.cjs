const assert = require('node:assert');

const next = [][Symbol.iterator]().next;
const strings = 'a'[Symbol.iterator]();
for (const wrong of [undefined, null, 1, 'a', {}, [], new Uint8Array(2), new Map().entries(), strings, Object.create([1].values())]) {
  assert.throws(() => next.call(wrong), TypeError);
}
assert.deepStrictEqual(strings.next(), { value: 'a', done: false });

for (const make of [() => [1, 2].values().map((value) => value), () => [1, 2].values().take(2), () => Iterator.concat([1])]) {
  const helper = make();
  assert.throws(() => next.call(helper), TypeError);
  assert.deepStrictEqual(helper.next(), { value: 1, done: false });
}

const shortened = (function () { return arguments; })(1, 2, 3), walk = shortened[Symbol.iterator]();
walk.next();
shortened.length = 1;
assert.deepStrictEqual(walk.next(), { value: undefined, done: true });

let nested, inner;
const reading = { length: 3, get 0() { inner = nested.next().value; return 'a'; }, 1: 'b', 2: 'c' };
nested = Array.prototype.values.call(reading);
assert.deepStrictEqual([nested.next().value, inner, nested.next().value, nested.next().done], ['a', 'b', 'c', true]);

const list = [1];
for (const make of ['values', 'keys', 'entries']) {
  const iterator = list[make]();
  iterator.next();
  assert.deepStrictEqual(iterator.next(), { value: undefined, done: true });
  list.push(2);
  assert.deepStrictEqual(iterator.next(), { value: undefined, done: true }, make);
  list.length = 1;
}

const lose = {
  detach: (buffer) => structuredClone(buffer, { transfer: [buffer] }),
  shrink: (buffer) => buffer.resize(3),
};
for (const [name, change] of Object.entries(lose)) {
  const views = () => { const buffer = new ArrayBuffer(8, { maxByteLength: 16 }); return [buffer, new Uint8Array(buffer, 2, 4)]; };
  let steps = 0;
  const [first, looped] = views();
  assert.throws(() => { for (const value of looped) if (++steps === 2) change(first); }, TypeError, name);
  assert.strictEqual(steps, 2);
  for (const make of ['values', 'keys', 'entries']) {
    const [buffer, view] = views(), iterator = view[make]();
    iterator.next();
    change(buffer);
    assert.throws(() => iterator.next(), TypeError, `${name} ${make}`);
    assert.deepStrictEqual(iterator.next(), { value: undefined, done: true });
  }
  const [buffer, view] = views(), finished = view.values();
  for (let i = 0; i < 5; i++) finished.next();
  change(buffer);
  assert.deepStrictEqual(finished.next(), { value: undefined, done: true });
}

const growing = new ArrayBuffer(2, { maxByteLength: 8 }), tracking = new Uint8Array(growing);
let seen = 0;
for (const value of tracking) if (++seen < 4) growing.resize(2 + seen);
assert.strictEqual(seen, 5);

class Own extends Uint8Array { *[Symbol.iterator]() { yield 'own'; } }
const collect = (iterable) => { const values = []; for (const value of iterable) values.push(value); return values; };
const shadowed = new Uint8Array(2);
shadowed[Symbol.iterator] = () => ['shadow'].values();
assert.deepStrictEqual([collect(new Own(2)), collect(shadowed), collect(new BigInt64Array([5n]))], [['own'], ['shadow'], [5n]]);

function* delegate(iterable) { return yield* iterable; }
const running = delegate(new Uint8Array([7, 8]));
assert.deepStrictEqual([running.next(), running.return(5), running.next()], [{ value: 7, done: false }, { value: 5, done: true }, { value: undefined, done: true }]);
assert.throws(() => { const paused = delegate(new Uint8Array(2)); paused.next(); paused.throw(new RangeError('own')); }, TypeError);
const [head, ...rest] = new Uint8Array([4, 5, 6]);
assert.deepStrictEqual([head, rest, [...new Float32Array([0.5])]], [4, [5, 6], [0.5]]);

const prototype = Object.getPrototypeOf([][Symbol.iterator]());
let patched = 0;
const pair = new Uint8Array([1, 2]);
prototype.next = function () { patched++; return next.call(this); };
assert.deepStrictEqual(collect(pair), [1, 2]);
prototype.next = next;
assert.strictEqual(patched, 3);

let closed = 0;
prototype.return = function () { closed++; return {}; };
for (const value of pair) break;
delete prototype.return;
assert.strictEqual(closed, 1);

(async () => {
  let sum = 0;
  for await (const value of new Uint8Array([1, 2, 3])) sum += value;
  assert.strictEqual(sum, 6);
  console.log('ok');
})();
