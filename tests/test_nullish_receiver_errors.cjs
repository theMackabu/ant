const assert = require('node:assert/strict');

const message = fn => {
  try {
    fn();
  } catch (error) {
    assert.ok(error instanceof TypeError);
    return error.message;
  }
  assert.fail('expected a TypeError');
};

assert.equal(message(() => { const p = null; p.name = 1; }), "Cannot set properties of null (setting 'name')");
assert.equal(message(() => { let p; p.name = 1; }), "Cannot set properties of undefined (setting 'name')");
assert.equal(message(() => { let p = null; p['a' + 1] = 1; }), "Cannot set properties of null (setting 'a1')");
assert.equal(message(() => { let p = null; p[0] = 1; }), "Cannot set properties of null (setting '0')");
assert.match(message(() => { let p; p[Symbol.iterator] = 1; }), /^Cannot set properties of undefined/);
assert.equal(message(() => { const o = { set x(v) { let q; q.y = v; } }; o.x = 1; }), "Cannot set properties of undefined (setting 'y')");

for (const name of ['getPrototypeOf', 'getOwnPropertyNames', 'getOwnPropertySymbols', 'getOwnPropertyDescriptor']) {
  for (const value of [null, undefined]) {
    assert.equal(message(() => Object[name](value, 'x')), 'Cannot convert undefined or null to object', name);
  }
  assert.equal(message(() => Object[name]()), 'Cannot convert undefined or null to object', name);
}

assert.equal(Object.getPrototypeOf(1), Number.prototype);
assert.deepEqual(Object.getOwnPropertyNames('ab'), ['0', '1', 'length']);
assert.deepEqual(Object.getOwnPropertySymbols(1), []);
assert.equal(Object.getOwnPropertyDescriptor('ab', 'length').value, 2);
assert.equal(Object.getOwnPropertyDescriptor({}, 'missing'), undefined);
console.log('ok');
