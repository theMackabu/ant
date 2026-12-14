const assert = require('node:assert');

function len(x) { return x.length; }
function lenLoop(x, n) { let s = 0; for (let i = 0; i < n; i++) s += x.length; return s; }

function fn3(a, b, c) {}
class Sized { constructor(n) { this.length = n; this.tag = 'sized'; } }
class Getter { get length() { return 41; } }
const inherited = Object.create({ length: 12 });
const frozen = Object.freeze({ length: 9 });
const accessor = Object.defineProperty({}, 'length', { get() { return 77; }, configurable: true });

function warm(f, ...args) { for (let i = 0; i < 4000; i++) f(...args); }

const plain = { length: 5 };
warm(len, plain);
assert.strictEqual(len(plain), 5);
plain.length = 6;
assert.strictEqual(len(plain), 6);
assert.strictEqual(len({ length: 'seven' }), 'seven');
assert.strictEqual(len({ length: 8, extra: 1 }), 8);
assert.strictEqual(len({ extra: 1, length: 9 }), 9);
assert.strictEqual(len(fn3), 3);
assert.strictEqual(len(new Sized(4)), 4);
assert.strictEqual(len(new Getter()), 41);
assert.strictEqual(len(inherited), 12);
assert.strictEqual(len(frozen), 9);
assert.strictEqual(len(accessor), 77);
assert.strictEqual(len([1, 2, 3]), 3);
assert.strictEqual(len('four'), 4);
assert.strictEqual(len(new Uint8Array(6)), 6);
assert.strictEqual(len(new String('abc')), 3);
assert.strictEqual(len({}), undefined);
assert.strictEqual(len(10), undefined);
assert.strictEqual(len(Symbol.iterator), undefined);
assert.throws(() => len(null), TypeError);
assert.throws(() => len(undefined), TypeError);
assert.strictEqual(len(plain), 6);

function lenFn(f) { return f.length; }
warm(lenFn, fn3);
assert.strictEqual(lenFn(fn3), 3);
assert.strictEqual(lenFn((a, b) => a), 2);
assert.strictEqual(lenFn(function (a = 1, b) {}), 0);
assert.strictEqual(lenFn(fn3.bind(null, 1)), 2);
assert.strictEqual(lenFn(Math.max), 2);
assert.strictEqual(lenFn(class { constructor(a) {} }), 1);
Object.defineProperty(fn3, 'length', { value: 30 });
assert.strictEqual(lenFn(fn3), 30);
delete fn3.length;
assert.strictEqual(lenFn(fn3), 0);

function lenSized(o) { return o.length; }
const sized = new Sized(2);
warm(lenSized, sized);
const array = [1, 2, 3, 4];
array.tag = 'sized';
assert.strictEqual(lenSized(array), 4);
const args = (function () { return arguments; })(1, 2, 3);
assert.strictEqual(lenSized(args), 3);
args.length = 11;
assert.strictEqual(lenSized(args), 11);
const typed = new Float64Array(3);
Object.defineProperty(typed, 'length', { value: 99 });
assert.strictEqual(lenSized(typed), len(typed));
delete sized.length;
assert.strictEqual(lenSized(sized), undefined);
sized.length = 13;
assert.strictEqual(lenSized(sized), 13);
Object.defineProperty(sized, 'length', { get() { return 55; } });
assert.strictEqual(lenSized(sized), 55);
Object.setPrototypeOf(sized, { length: 1 });
assert.strictEqual(lenSized(sized), 55);
const proxy = new Proxy({ length: 1 }, { get: (t, k) => (k === 'length' ? 123 : t[k]) });
assert.strictEqual(lenSized(proxy), 123);

const shapes = [{ length: 1 }, { length: 2, a: 1 }, { b: 1, length: 3 }, new Sized(4), fn3, [1, 2, 3, 4, 5]];
function lenPoly(o) { return o.length; }
for (let i = 0; i < 6000; i++) assert.strictEqual(lenPoly(shapes[i % shapes.length]), [1, 2, 3, 4, 0, 5][i % shapes.length]);

assert.strictEqual(lenLoop({ length: 2 }, 300000), 600000);
assert.strictEqual(lenLoop(new Sized(3), 300000), 900000);
let grown = 0;
const growing = { length: 0 };
for (let i = 0; i < 200000; i++) { growing.length = i & 7; grown += growing.length; }
assert.strictEqual(grown, 700000);

console.log('opt own length ok');
