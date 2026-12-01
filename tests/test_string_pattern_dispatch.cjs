const assert = require('node:assert');

assert.deepStrictEqual('abcb'.split({ source: 'b' }), ['abcb']);
assert.deepStrictEqual('a.b'.split({ source: '.' }), ['a.b']);
assert.deepStrictEqual('📁a📁b'.split({ source: '' }), ['📁a📁b']);
assert.deepStrictEqual('a'.split({ source: 1 }), ['a']);
assert.deepStrictEqual('a[object Object]b'.split({ source: 'x' }), ['a', 'b']);
assert.deepStrictEqual('a1,2b'.split([1, 2]), ['a', 'b']);
assert.deepStrictEqual('a1b'.split(1), ['a', 'b']);
assert.deepStrictEqual('anullb'.split(null), ['a', 'b']);
assert.deepStrictEqual('atrueb'.split(true), ['a', 'b']);
assert.deepStrictEqual('a,b'.split(undefined), ['a,b']);
assert.deepStrictEqual('a,b'.split(undefined, 0), []);
assert.deepStrictEqual('abcb'.replace({ source: 'b' }, 'x'), 'abcb');

let calls = 0;
assert.deepStrictEqual('a,b'.split({ toString() { calls++; return ','; } }, 0), []);
assert.strictEqual(calls, 1);

const order = [];
String.prototype.split.call(
  { toString() { order.push('this'); return 'a,b'; } },
  { toString() { order.push('separator'); return ','; } },
  { valueOf() { order.push('limit'); return 5; } });
assert.deepStrictEqual(order, ['this', 'limit', 'separator']);

order.length = 0;
String.prototype.replace.call(
  { toString() { order.push('this'); return 'a'; } },
  { toString() { order.push('search'); return 'a'; } },
  { toString() { order.push('replacement'); return 'b'; } });
assert.deepStrictEqual(order, ['this', 'search', 'replacement']);

const receiver = { toString() { return 'x'; } };
const seen = (symbol) => ({ [symbol](value) { return value; } });
assert.strictEqual(String.prototype.split.call(receiver, seen(Symbol.split)), receiver);
assert.strictEqual(String.prototype.replace.call(receiver, seen(Symbol.replace), ''), receiver);
assert.strictEqual(String.prototype.replaceAll.call(receiver, seen(Symbol.replace), ''), receiver);
assert.strictEqual(String.prototype.match.call(receiver, seen(Symbol.match)), receiver);
assert.strictEqual(String.prototype.matchAll.call(receiver, seen(Symbol.matchAll)), receiver);
assert.strictEqual(String.prototype.search.call(receiver, seen(Symbol.search)), receiver);
assert.strictEqual('a'.split({ [Symbol.split]() { return arguments.length; } }), 2);

for (const method of ['split', 'replace', 'replaceAll', 'match', 'matchAll', 'search']) {
  let touched = false;
  const pattern = { get [Symbol[method === 'replaceAll' ? 'replace' : method]]() { touched = true; } };
  assert.throws(() => String.prototype[method].call(null, pattern), TypeError, method);
  assert.strictEqual(touched, false, method);
}

const text = { toString() { return 'a1b2'; } };
assert.deepStrictEqual(String.prototype.split.call(text, /\d/), ['a', 'b', '']);
assert.strictEqual(String.prototype.replace.call(text, /\d/, '-'), 'a-b2');
assert.strictEqual(String.prototype.replaceAll.call(text, /\d/g, '-'), 'a-b-');
assert.strictEqual(String.prototype.match.call(text, /\d/)[0], '1');
assert.strictEqual(String.prototype.search.call(text, /\d/), 1);
assert.deepStrictEqual([...String.prototype.matchAll.call(text, /\d/g)].map((m) => m.index), [1, 3]);
assert.throws(() => String.prototype.replaceAll.call(text, /\d/, '-'), TypeError);
assert.throws(() => String.prototype.matchAll.call(text, /\d/), TypeError);

const regexpLike = (flags) => ({ [Symbol.match]: true, flags, [Symbol.replace]() { return 'r'; }, [Symbol.matchAll]() { return 'm'; } });
assert.strictEqual('a'.replaceAll(regexpLike('g'), ''), 'r');
assert.strictEqual('a'.matchAll(regexpLike('g')), 'm');
assert.throws(() => 'a'.replaceAll(regexpLike(''), ''), TypeError);
assert.throws(() => 'a'.matchAll(regexpLike(''), ''), TypeError);
assert.throws(() => 'a'.replaceAll(regexpLike(undefined), ''), TypeError);
assert.strictEqual('a[object Object]b'.replaceAll({}, '-'), 'a-b');
assert.strictEqual([...'ab'.matchAll()].length, 3);

console.log('PASS string pattern dispatch');
