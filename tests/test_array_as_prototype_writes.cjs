'use strict';
const assert = require('node:assert');

const { push, unshift } = Array.prototype;
const over = (target, proto) => Object.setPrototypeOf(target, proto);
const targets = {
  array: (proto) => over([], proto),
  hole: (proto) => over([, , , 'last'], proto),
  arguments: (proto) => over((function () { return arguments; })(), proto),
  object: (proto) => Object.create(proto),
};
const writes = {
  index: (target, i) => { target[i] = 'new'; },
  key: (target, i) => { target[String(i)] = 'new'; },
  assign: (target, i) => { Object.assign(target, { [i]: 'new' }); },
};

for (const [name, make] of Object.entries(targets)) {
  for (const [kind, write] of Object.entries(writes)) {
    const label = `${name} ${kind}`;
    const owns = (proto, i) => {
      const target = make(proto);
      write(target, i);
      return Object.hasOwn(target, i) && target[i] === 'new';
    };

    assert.throws(() => owns(Object.freeze(['a', 'b']), 1), TypeError, label);
    assert.throws(() => owns(new String('ab'), 1), TypeError, label);
    assert.throws(() => owns(Object.create(Object.freeze(['a', 'b'])), 1), TypeError, label);
    assert.throws(() => owns(Object.defineProperty(['a', 'b'], 1, { writable: false }), 1), TypeError, label);
    assert.strictEqual(owns(Object.freeze(['a', 'b']), 2), true, label);
    assert.strictEqual(owns(['a', 'b'], 1), true, label);
    assert.strictEqual(owns(Object.seal(['a', 'b']), 1), true, label);
    assert.strictEqual(owns(over(['a', 'b'], Object.freeze({ 1: 'far' })), 1), true, label);
    assert.throws(() => owns(over(['a'], Object.freeze({ 1: 'far' })), 1), TypeError, label);
    assert.strictEqual(owns(new Uint8Array(2), 1), true, label);
    assert.strictEqual(owns(new Uint8Array(1), 1), false, label);
  }
}

assert.strictEqual(Reflect.set(over([], Object.freeze(['a'])), 0, 'new'), false);
assert.throws(() => { Object.create(Object.freeze([])).length = 1; }, TypeError);
assert.strictEqual(Object.assign(Object.create([]), { length: 3 }).length, 3);

let calls = [];
const setters = () => {
  const proto = Object.create(Array.prototype);
  for (let i = 0; i < 6; i++) Object.defineProperty(proto, i, { set: (value) => calls.push([i, value]) });
  return proto;
};
const caught = (close, run) => {
  const array = [1, 2, 3];
  array.length = 5;
  close(over(array, setters()));
  calls = [];
  run(array);
  assert.deepStrictEqual(Object.entries(array), [['0', 1], ['1', 2], ['2', 3]]);
  return calls;
};

for (const close of [Object.freeze, Object.seal, Object.preventExtensions]) {
  assert.deepStrictEqual(caught(close, (array) => { array[4] = 'x'; }), [[4, 'x']]);
  assert.deepStrictEqual(caught(close, (array) => { array['3'] = 'y'; }), [[3, 'y']]);
}
assert.deepStrictEqual(caught(Object.freeze, (array) => assert.throws(() => push.call(array, 'x'), TypeError)), [[5, 'x']]);
assert.deepStrictEqual(caught(Object.freeze, (array) => assert.throws(() => unshift.call(array, 'x'), TypeError)), [[5, undefined], [4, undefined], [3, 3]]);
console.log('ok');
