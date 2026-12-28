const assert = require('node:assert');
const vm = require('node:vm');

function check(target) {
  assert.throws(() => Object.setPrototypeOf(target, Object.create(null)), { name: 'TypeError', message: /Immutable prototype object/ });
  assert.throws(() => Object.setPrototypeOf(target, {}), { name: 'TypeError' });
  assert.throws(() => { target.__proto__ = Object.create(null); }, { name: 'TypeError' });
  assert.strictEqual(Reflect.setPrototypeOf(target, Object.create(null)), false);
  assert.strictEqual(Reflect.setPrototypeOf(new Proxy(target, {}), Object.create(null)), false);
  assert.strictEqual(Reflect.setPrototypeOf(target, null), true);
  assert.strictEqual(Object.setPrototypeOf(target, null), target);
  assert.strictEqual(Object.getPrototypeOf(target), null);
  assert.strictEqual(Object.isExtensible(target), true);
}

check(Object.prototype);
check(vm.runInNewContext('Object.prototype'));

const ordinary = Object.create(null), parent = { inherited: 1 };
Object.setPrototypeOf(ordinary, parent);
assert.strictEqual(ordinary.inherited, 1);
Object.setPrototypeOf(Function.prototype, parent);
assert.strictEqual((() => {}).inherited, 1);
console.log('ok');
