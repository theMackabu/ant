const assert = require('node:assert');

const from = (entry) => Object.fromEntries([entry]);
assert.deepStrictEqual(from({ 0: 'a', 1: 2 }), { a: 2 });
assert.deepStrictEqual(from(new Uint8Array([1, 2])), { 1: 2 });
assert.deepStrictEqual(from(Object.create({ 0: 'inherited', 1: 5 })), { inherited: 5 });
assert.deepStrictEqual(from(Object.assign(() => {}, { 0: 'function', 1: 3 })), { function: 3 });
assert.deepStrictEqual(from(new Proxy(['proxy', 4], {})), { proxy: 4 });
assert.deepStrictEqual(from([]), { undefined: undefined });

assert.deepStrictEqual(from(Math.max), { undefined: undefined });
assert.deepStrictEqual(from([, 'hole']), { undefined: 'hole' });

for (const wrong of ['ab', 1, null, undefined, Symbol('s')]) assert.throws(() => from(wrong), TypeError);
assert.throws(() => from({ get 0() { throw new RangeError('key'); } }), { name: 'RangeError', message: 'key' });
assert.throws(() => from({ 0: 'k', get 1() { throw new RangeError('value'); } }), { name: 'RangeError', message: 'value' });

let closed = 0;
function* entries(entry) {
  try { yield ['first', 1]; yield entry; } finally { closed++; }
}
assert.deepStrictEqual(Object.fromEntries(entries(['last', 2])), { first: 1, last: 2 });
assert.throws(() => Object.fromEntries(entries({ get 0() { throw new RangeError('key'); } })), { name: 'RangeError', message: 'key' });
assert.throws(() => Object.fromEntries(entries([{ toString() { throw new RangeError('convert'); } }])), { name: 'RangeError', message: 'convert' });
assert.strictEqual(closed, 3);
for (const wrong of [null, undefined, 5, {}]) assert.throws(() => Object.fromEntries(wrong), TypeError);
console.log('ok');
