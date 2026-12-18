const assert = require('node:assert');

const pattern = /(?:(a)|b)*c/;

assert.strictEqual(pattern.exec('a'.repeat(200000) + 'c').index, 0);
assert.throws(() => pattern.exec('a'.repeat(4000000) + 'c'), RangeError);
assert.deepStrictEqual(Array.from(pattern.exec('abac')), ['abac', 'a']);
assert.strictEqual(/(?:(x)|y)*z/.exec('xyxz')[0], 'xyxz');

console.log('regexp backtrack limit test passed');
