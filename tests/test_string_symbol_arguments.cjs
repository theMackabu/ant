const assert = require('node:assert');

const symbol = Symbol('s');
for (const method of ['includes', 'indexOf', 'lastIndexOf', 'startsWith', 'endsWith', 'localeCompare', 'normalize'])
  assert.throws(() => 'abc'[method](symbol), TypeError, method);
assert.throws(() => ''.normalize(symbol), TypeError);
assert.throws(() => 'abc'.padStart(5, symbol), TypeError);
for (const method of ['split', 'replace', 'replaceAll', 'match', 'matchAll', 'search'])
  assert.throws(() => 'abc'[method](symbol, ''), TypeError, method);
assert.throws(() => 'abc'.split(symbol, 0), TypeError);
assert.throws(() => 'abc'.split({ toString() { return symbol; } }), TypeError);
for (const pattern of ['b', /b/, /b/g, /x/]) {
  assert.throws(() => 'abc'.replace(pattern, symbol), TypeError, String(pattern));
  if (String(pattern) !== '/x/')
    assert.throws(() => 'abc'.replace(pattern, () => symbol), TypeError, String(pattern));
}
assert.throws(() => 'abc'.replaceAll('b', () => symbol), TypeError);
assert.throws(() => RegExp.prototype[Symbol.replace].call(/b/, symbol, ''), TypeError);
assert.strictEqual(String(symbol), 'Symbol(s)');
assert.strictEqual('abc'.includes({ toString() { return 'b'; } }), true);
assert.strictEqual('abc'.startsWith(undefined), false);
assert.strictEqual('undefined'.startsWith(undefined), true);

const thrower = (function () { 'use strict'; return Object.getOwnPropertyDescriptor(arguments, 'callee').get; })();
const again = (function () { 'use strict'; return Object.getOwnPropertyDescriptor(arguments, 'callee').set; })();
assert.strictEqual(thrower, again);
assert.strictEqual(Object.isFrozen(thrower), true);
assert.strictEqual(Object.isExtensible(thrower), false);
assert.throws(thrower, TypeError);
assert.throws(() => (function () { 'use strict'; return arguments.callee; })(), TypeError);

console.log('PASS string Symbol arguments');
