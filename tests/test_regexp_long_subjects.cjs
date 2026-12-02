const assert = require('node:assert');

assert.strictEqual(/^(?:.)*$/.test('x'.repeat(50000)), true);
assert.strictEqual(/^(?:.)*$/.test('x'.repeat(300000)), true);
assert.strictEqual(/^(?:.|x)*$/.test('😀'.repeat(60000)), true);
assert.strictEqual('x'.repeat(300000).replace(/(?:[^])*/, '').length, 0);
assert.strictEqual(/^(?:.)*$/y.test('x'.repeat(300000)), true);
assert.strictEqual(/^(a|b)*$/.test('ab'.repeat(500000)), true);
assert.strictEqual(/^(a|b)*$/.test('ab'.repeat(500000) + 'c'), false);
assert.strictEqual(/^(?:a|b)*c/.exec('ab'.repeat(200000) + 'c').index, 0);
assert.strictEqual('ab'.repeat(200000).match(/(?:a|b)+/g).length, 1);
assert.strictEqual(('ab'.repeat(200000) + ',x').split(/(?:a|b)*,/).length, 2);
assert.strictEqual(('ab'.repeat(200000) + ',x').search(/(?:a|b)*,x/), 0);

const huge = 'ab'.repeat(10000000);
for (const run of [
  () => /^(a|b)*$/.test(huge),
  () => /^(a|b)*$/y.test(huge),
  () => huge.replace(/^(a|b)*$/, ''),
  () => huge.match(/^(a|b)*$/g),
  () => huge.search(/^(a|b)*$/),
  () => huge.split(/^(a|b)*$/),
]) {
  let outcome;
  try { outcome = run(); } catch (error) { outcome = error; }
  assert.ok(outcome instanceof RangeError, String(outcome).slice(0, 40));
}

assert.strictEqual(/^(a|b)*$/.test('abab'), true);

console.log('PASS regexp long subjects');
