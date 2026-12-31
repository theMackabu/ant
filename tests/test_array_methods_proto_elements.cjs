const assert = require('node:assert');

const { fill, sort, push, unshift, splice } = Array.prototype;
const args = (...values) => (function () { return arguments; })(...values);
const withProto = (target, proto) => Object.setPrototypeOf(target, proto);
const every = (descriptor) => Object.create(null, Object.fromEntries([0, 1, 2, 3, 4, 5].map((i) => [i, descriptor(i)])));

const readonly = () => every((i) => ({ value: `p${i}` }));
const getters = () => every((i) => ({ get: () => `g${i}` }));

for (const proto of [readonly, getters]) {
  const holes = () => withProto([, 'q', , 'r'], proto());
  assert.throws(() => fill.call(holes(), 1), TypeError);
  assert.throws(() => sort.call(holes()), TypeError);
  assert.throws(() => splice.call(holes(), 1, 1, 'x', 'y'), TypeError);
  assert.throws(() => unshift.call(withProto(['a'], proto()), 'x'), TypeError);
  assert.throws(() => splice.call(withProto(['a'], proto()), 0, 0, 'x'), TypeError);
  assert.throws(() => push.call(withProto(args('a'), proto()), 'x'), TypeError);
  assert.throws(() => unshift.call(withProto(args('a'), proto()), 'x'), TypeError);

  const full = withProto(['b', 'a', 'c'], proto());
  assert.deepStrictEqual(Array.from(sort.call(full)), ['a', 'b', 'c']);
  assert.deepStrictEqual(Array.from(splice.call(full, 0, 1, 'd')), ['a']);
  assert.deepStrictEqual(Array.from(fill.call(full, 0)), [0, 0, 0]);
}

let calls = [];
const setters = () => every((i) => ({ get: () => `s${i}`, set: (value) => calls.push([i, value]) }));
const caught = (run) => { calls = []; run(); return calls; };

assert.deepStrictEqual(caught(() => fill.call(withProto([, 'q', , 'r'], setters()), 1)), [[0, 1], [2, 1]]);
assert.deepStrictEqual(caught(() => sort.call(withProto([, 'q', , 'r'], setters()))), [[0, 'q'], [2, 's0']]);
assert.deepStrictEqual(caught(() => unshift.call(withProto(['a'], setters()), 'x')), [[1, 'a']]);
assert.deepStrictEqual(caught(() => splice.call(withProto(['a'], setters()), 0, 0, 'x')), [[1, 'a']]);
assert.deepStrictEqual(caught(() => push.call(withProto(args('a'), setters()), 'x')), [[1, 'x']]);

const moved = withProto([, 'q', , 'r'], { 0: 'p0', 2: 'p2' });
assert.deepStrictEqual([...splice.call(moved, 1, 1, 'x', 'y')], ['q']);
assert.deepStrictEqual(Object.entries(moved), [['1', 'x'], ['2', 'y'], ['3', 'p2'], ['4', 'r']]);

class List extends Array {}
const list = new List(3).fill(1);
list.unshift(5);
list.splice(1, 1, 4, 3);
assert.deepStrictEqual([...list.sort()], [1, 1, 3, 4, 5]);
List.prototype[1] = 'inherited';
const sparse = new List(3);
sparse[2] = 'own';
assert.deepStrictEqual(Object.entries(sparse.sort()), [['0', 'inherited'], ['1', 'own']]);
Object.defineProperty(List.prototype, 1, { value: 'fixed', writable: false });
assert.throws(() => new List(3).fill(0), TypeError);

class Freezing extends Array {
  static get [Symbol.species]() {
    return function () {
      return new Proxy({}, { defineProperty: (target, key, descriptor) => Reflect.defineProperty(Object.freeze(freezing) && target, key, descriptor) });
    };
  }
}
const freezing = Freezing.from([1, 2, 3]);
assert.throws(() => freezing.splice(0, 1, 'x'), TypeError);
assert.deepStrictEqual([...freezing], [1, 2, 3]);

function mapped(x, y) {
  const first = [].shift.call(arguments);
  const after = [x, y, arguments.length];
  [].push.call(arguments, 9, 8);
  [].unshift.call(arguments, 7);
  return [first, after, x, y, [...arguments], [].pop.call(arguments), arguments.length];
}
assert.deepStrictEqual(mapped(1, 2), [1, [2, 2, 1], 7, 2, [7, 2, 9, 8], 8, 3]);
console.log('ok');
