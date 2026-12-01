const assert = require('node:assert');

assert.strictEqual(String(new Float64Array([3, NaN, -0, 0, 1, -Infinity]).sort()), '-Infinity,0,0,1,3,NaN');
assert.ok(Object.is(new Float64Array([0, -0]).sort()[0], -0));
assert.strictEqual(String(new Float32Array([2.5, -1, NaN, 0]).toSorted()), '-1,0,2.5,NaN');
assert.strictEqual(String(new Uint8Array([200, 3, 255, 0]).sort()), '0,3,200,255');
assert.strictEqual(String(new Int8Array([-128, 127, 0, -1]).sort()), '-128,-1,0,127');
assert.strictEqual(String(new BigInt64Array([3n, -1n, 2n]).sort()), '-1,2,3');
assert.strictEqual(String(new BigUint64Array([3n, 2n ** 63n, 1n]).toSorted()), '1,3,9223372036854775808');
assert.strictEqual(String(new BigInt64Array([3n, 1n, 2n]).sort((a, b) => (a < b ? 1 : a > b ? -1 : 0))), '3,2,1');

const stable = new Float64Array(600);
for (let i = 0; i < stable.length; i++) stable[i] = ((i * 37) % 101) + i / 1000;
stable.sort((a, b) => Math.trunc(a) - Math.trunc(b));
for (let i = 1; i < stable.length; i++) {
  const [before, after] = [stable[i - 1], stable[i]];
  assert.ok(Math.trunc(before) < Math.trunc(after) || (Math.trunc(before) === Math.trunc(after) && before < after));
}

const large = new Float64Array(200000);
for (let i = 0; i < large.length; i++) large[i] = (i * 7919) % 100003;
large.sort();
for (let i = 1; i < large.length; i += 997) assert.ok(large[i - 1] <= large[i]);

const payloads = new Float32Array(8);
const bits = new Uint32Array(payloads.buffer);
bits.set([0x7fc00001, 0x7fc00002, 0x40400000, 0x7fc00003, 0x3f800000, 0x7fc00004, 0, 0x40000000]);
payloads.sort();
assert.deepStrictEqual(Array.from(bits.slice(4), value => value & 0xf), [1, 2, 3, 4]);

const shared = new Float64Array(new SharedArrayBuffer(64));
shared.set([3, 1, NaN, -0, 0, 2, -1, 5]);
assert.strictEqual(String(shared.sort()), '-1,0,0,1,2,3,5,NaN');

const source = new Uint8Array([3, 1, 2]);
assert.strictEqual(String(source.toSorted((a, b) => b - a)), '3,2,1');
assert.strictEqual(String(source), '3,1,2');
assert.throws(() => source.sort(1), TypeError);
assert.throws(() => source.toSorted({}), TypeError);
assert.throws(() => source.sort(() => { throw new RangeError('stop'); }), RangeError);
assert.throws(() => source.sort(() => 1n), TypeError);

assert.strictEqual(String(new Float64Array([NaN, Infinity, -Infinity, -0, 1.5, 1.23456789012345, 1e21, 1e-7])), 'NaN,Infinity,-Infinity,0,1.5,1.23456789012345,1e+21,1e-7');
assert.strictEqual(new Float32Array([0.1, NaN]).join('-'), '0.10000000149011612-NaN');

const resizable = new ArrayBuffer(1, { maxByteLength: 4 });
const tracking = new Int8Array(resizable);
tracking.fill({ valueOf() { resizable.resize(4); return 123; } });
assert.strictEqual(String(tracking), '123,0,0,0');

const shrinking = new ArrayBuffer(8, { maxByteLength: 8 });
const shrunk = new Int8Array(shrinking);
shrunk.fill({ valueOf() { shrinking.resize(4); return 9; } }, -2);
assert.strictEqual(String(shrunk), '0,0,0,0');

console.log('PASS typed array sort');
