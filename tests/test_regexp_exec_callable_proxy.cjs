const assert = require('node:assert');

const original = RegExp.prototype.exec;
let calls = 0;
const exec = new Proxy(original, { apply(target, self, args) { calls++; return Reflect.apply(target, self, args); } });

function uses() {
  calls = 0;
  const seen = [/b/.test('abc'), 'a1b2'.replace(/\d/g, 'x'), 'a1b22'.match(/\d+/g), 'a,b'.split(/,/), 'xay'.search(/a/), [...'a1b2'.matchAll(/\d/g)].length];
  return { seen, calls };
}

const plain = uses();
RegExp.prototype.exec = exec;
const proxied = uses();
assert.deepStrictEqual(proxied.seen, plain.seen);
assert.strictEqual(plain.calls, 0);
assert.strictEqual(proxied.calls, 14);

const own = /q/;
RegExp.prototype.exec = original;
own.exec = new Proxy(() => null, {});
assert.strictEqual(own.test('q'), false);
own.exec = new Proxy(() => 1, {});
assert.throws(() => own.test('q'), TypeError);
own.exec = {};
assert.strictEqual(own.test('q'), true);
console.log('ok');
