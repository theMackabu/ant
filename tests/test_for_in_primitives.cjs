const assert = require('node:assert');
const vm = require('node:vm');

const names = (value, edit) => {
  const seen = [];
  for (const key in value) {
    seen.push(key);
    if (edit && seen.length === 1) edit();
  }
  return seen.join();
};
const indices = (length) => [...Array(length).keys()].join();

for (let round = 0; round < 3; round++) {
  for (let length = 0; length < 300; length += 7) {
    assert.strictEqual(names('a'.repeat(length)), indices(length));
    assert.strictEqual(names('é'.repeat(length)), indices(length));
  }
  for (const value of [5, NaN, true, 5n, Symbol('x'), null, undefined, '']) assert.strictEqual(names(value), '');

  for (const prototype of [String.prototype, Number.prototype]) Object.assign(prototype, { first: 1, second: 1 });
  for (let length = 0; length < 300; length += 13)
    assert.strictEqual(names('b'.repeat(length)), [...Array(length).keys(), 'first', 'second'].join());
  assert.strictEqual(names(5), 'first,second');
  assert.strictEqual(names(true), '');
  assert.strictEqual(names(null), '');
  assert.strictEqual(names('ab', () => { delete String.prototype.second; }), '0,1,first');
  assert.strictEqual(names(5, () => { delete Number.prototype.second; }), 'first');

  String.prototype[1] = String.prototype[9] = 1;
  assert.strictEqual(names('ab'), '0,1,9,first');
  assert.strictEqual(names('ab', () => { delete String.prototype[1]; }), '0,1,9,first');
  assert.strictEqual(names('ab', () => { delete String.prototype[9]; }), '0,1,first');
  delete String.prototype.first;
  delete Number.prototype.first;

  Object.prototype.shared = 1;
  for (const value of [5, true, 5n, Symbol('x'), '']) assert.strictEqual(names(value), 'shared');
  assert.strictEqual(names('ab'), '0,1,shared');
  assert.strictEqual(names(undefined), '');
  assert.strictEqual(names('ab', () => { delete Object.prototype.shared; }), '0,1');
  assert.strictEqual(names(5), '');

  Object.defineProperty(String.prototype, 'at', { enumerable: true });
  assert.strictEqual(names('ab'), '0,1,at');
  Object.defineProperty(String.prototype, 'at', { enumerable: false });
  assert.strictEqual(names('ab'), '0,1');

  Object.setPrototypeOf(String.prototype, { above: 1 });
  assert.strictEqual(names('ab'), '0,1,above');
  Object.setPrototypeOf(String.prototype, null);
  assert.strictEqual(names('ab'), '0,1');
  Object.setPrototypeOf(String.prototype, Object.prototype);

  const long = 'n'.repeat(70000);
  String.prototype[long] = 1;
  assert.strictEqual(names('ab', () => { const other = { x: 1 }; delete other.x; }), `0,1,${long}`);
  delete String.prototype[long];
}

assert.strictEqual(names(new String('ab')), '0,1');
assert.strictEqual(names(String.prototype), '');
assert.strictEqual(vm.runInNewContext("String.prototype.own = 1; const seen = []; for (const key in 'ab') seen.push(key); seen.join()"), '0,1,own');
assert.strictEqual(names('ab'), '0,1');

console.log('ok');
