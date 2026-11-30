const assert = require('node:assert');

const bare = RegExp({ [Symbol.match]: true, constructor: null });
assert.strictEqual(bare.source, '(?:)');
assert.strictEqual(bare.flags, '');

const sourced = RegExp({ [Symbol.match]: true, constructor: null, source: 'a+', flags: 'gi' });
assert.strictEqual(String(sourced), '/a+/gi');
assert.strictEqual(String(RegExp({ [Symbol.match]: true, source: 'a', flags: 'g' }, 'm')), '/a/m');
assert.strictEqual(String(RegExp({ [Symbol.match]: true, source: 'a', flags: 'g' }, undefined)), '/a/g');

const reads = [];
const like = { constructor: null, [Symbol.match]: true };
RegExp(new Proxy(like, { get(target, key) { reads.push(key); return target[key]; } }));
assert.deepStrictEqual(reads, [Symbol.match, 'constructor', 'source', 'flags']);

assert.throws(() => RegExp({ [Symbol.match]: true, source: 'a', flags: 'zz' }), SyntaxError);

console.log('PASS RegExp from regexp-like objects');
