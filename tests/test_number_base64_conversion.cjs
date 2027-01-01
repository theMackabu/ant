const assert = require('node:assert');

const text = { toString: () => '12.5' };
assert.strictEqual(parseFloat([3.5]), 3.5);
assert.strictEqual(parseFloat(new String('1.5')), 1.5);
assert.strictEqual(parseFloat(text), 12.5);
assert.strictEqual(parseFloat(12n), 12);
assert.strictEqual(Number.parseFloat(text), 12.5);
assert.strictEqual(parseInt(text), 12);
assert.ok(Number.isNaN(parseFloat(null)));
assert.ok(Number.isNaN(parseFloat()));
assert.strictEqual(btoa([1, 2]), btoa('1,2'));
assert.strictEqual(btoa(text), btoa('12.5'));
assert.strictEqual(btoa(null), btoa('null'));
assert.strictEqual(btoa({}), btoa('[object Object]'));
assert.strictEqual(atob({ toString: () => 'YWI=' }), 'ab');
assert.strictEqual(atob(new String('YWI=')), 'ab');

const broken = { toString() { throw new RangeError('broken'); } };
for (const convert of [parseFloat, parseInt, btoa, atob]) {
  assert.throws(() => convert(Symbol()), TypeError);
  assert.throws(() => convert(broken), { name: 'RangeError', message: 'broken' });
}
console.log('ok');
