const assert = require('node:assert');

assert.strictEqual('ab'.endsWith('xyzab'), false);
assert.strictEqual('xyzab'.endsWith('xyzab', 2), false);
assert.strictEqual('xyzab'.endsWith('xy', 2), true);
assert.strictEqual(''.endsWith('a'), false);
assert.strictEqual('abc'.endsWith('', 0), true);
assert.strictEqual('hello'.endsWith('hell', 4), true);
assert.strictEqual('hello'.endsWith('lo', 3), false);

assert.strictEqual('é'.endsWith('aaé'), false);
assert.strictEqual('aaé'.endsWith('aaé', 1), false);
assert.strictEqual('aaé'.endsWith('aa', 2), true);
assert.strictEqual('aaé'.endsWith('é'), true);
assert.strictEqual('😀'.endsWith('x😀'), false);

const big = 'xyzab'.repeat(1000);
assert.strictEqual(big.slice(4998).endsWith('xyzab'), false);
assert.strictEqual(big.substring(3, 5).endsWith('xyzab'), false);

console.log('ok');
