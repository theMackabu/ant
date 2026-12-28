const assert = require('node:assert');
const crypto = require('node:crypto');
const EventEmitter = require('node:events');

const wrap = (fn) => new Proxy(fn, {});
const pair = { [Symbol.iterator]: wrap(function* () { yield ['a', 'b']; }) };

assert.strictEqual('abcb'.replace(/b/, wrap(() => 'X')), 'aXcb');
assert.strictEqual('abcb'.replace(/b/g, wrap((match) => match.toUpperCase())), 'aBcB');
assert.deepStrictEqual([1, 3, 2].sort(wrap((a, b) => b - a)), [3, 2, 1]);
assert.strictEqual({} instanceof { [Symbol.hasInstance]: wrap(() => true) }, true);

const comma = /,/;
comma.constructor = { [Symbol.species]: wrap(class extends RegExp {}) };
assert.deepStrictEqual('a,b'.split(comma), ['a', 'b']);
comma.constructor = { [Symbol.species]: () => {} };
assert.throws(() => 'a,b'.split(comma), TypeError);

const date = new Date(5);
date.valueOf = wrap(() => 7);
assert.strictEqual(+date, 7);
date.toISOString = wrap(() => 'iso');
assert.strictEqual(date.toJSON(), 'iso');
date.toString = wrap(() => 'text');
assert.strictEqual(`${date}`, 'text');

assert.ok(new FinalizationRegistry(wrap(() => {})));
assert.strictEqual(new Headers(pair).get('a'), 'b');
const seen = [];
new Headers(pair).forEach(wrap((value, name) => seen.push(name + value)));
assert.deepStrictEqual(seen, ['ab']);

const target = {}, { prepareStackTrace } = Error;
Error.prepareStackTrace = wrap(() => 'custom');
Error.captureStackTrace(target);
assert.strictEqual(target.stack, 'custom');
Error.prepareStackTrace = prepareStackTrace;

const emitter = new EventEmitter(), calls = [];
const listener = wrap((value) => calls.push(value));
emitter.on('x', listener);
emitter.once('x', wrap((value) => calls.push(-value)));
emitter.emit('x', 1);
emitter.emit('x', 2);
emitter.off('x', listener);
emitter.emit('x', 3);
assert.deepStrictEqual(calls, [1, -1, 2]);

for (const notCallable of [new Proxy({}, {}), {}, 1]) {
  assert.throws(() => emitter.on('x', notCallable), TypeError);
  assert.throws(() => [2, 1].sort(notCallable), TypeError);
  assert.throws(() => process.nextTick(notCallable), TypeError);
}

process.nextTick(wrap((value) => {
  assert.strictEqual(value, 'tick');
  crypto.randomBytes(4, wrap((error, bytes) => {
    assert.strictEqual(bytes.length, 4);
    console.log('ok');
  }));
}), 'tick');
