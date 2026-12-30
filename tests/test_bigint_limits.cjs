const assert = require('node:assert');

const range = (use, message) => assert.throws(use, (error) => error instanceof RangeError && (!message || message.test(error.message)));
const type = (use) => assert.throws(use, TypeError);

assert.strictEqual(-3n >> -3n, -24n);
assert.strictEqual(1n << -1n, 0n);
assert.strictEqual(-1n << -1n, -1n);
assert.strictEqual(5n >> -2n, 20n);
assert.strictEqual(-5n >> 1n, -3n);
for (const huge of [2n ** 64n, 2n ** 100n]) {
  assert.strictEqual(7n >> huge, 0n);
  assert.strictEqual(-7n >> huge, -1n);
  assert.strictEqual(7n << -huge, 0n);
  assert.strictEqual(0n << huge, 0n);
  assert.strictEqual(1n ** huge, 1n);
  assert.strictEqual((-1n) ** huge, 1n);
  assert.strictEqual((-1n) ** (huge + 1n), -1n);
  assert.strictEqual(0n ** huge, 0n);
  range(() => 1n << huge, /Maximum BigInt size exceeded/);
  range(() => 1n >> -huge, /Maximum BigInt size exceeded/);
  range(() => 2n ** huge, /Maximum BigInt size exceeded/);
  range(() => 7n ** huge, /Maximum BigInt size exceeded/);
}
range(() => 1n << 2n ** 31n);
range(() => (-7n) ** (2n ** 31n));
assert.strictEqual((-2n) ** 65n, -(1n << 65n));
assert.strictEqual((-4n) ** 40n, 1n << 80n);

range(() => 1n / 0n, /Division by zero/);
range(() => 1n % 0n, /Division by zero/);
range(() => 2n ** -1n, /Exponent/);
for (const shift of [0n, 3n, -3n]) type(() => 7n >>> shift);
type(() => BigInt());

assert.strictEqual(BigInt.asUintN(64, -1n), 18446744073709551615n);
assert.strictEqual(BigInt.asIntN(64, 2n ** 63n), -(2n ** 63n));
assert.strictEqual(BigInt.asIntN(64, -(2n ** 63n)), -(2n ** 63n));
assert.strictEqual(BigInt.asIntN(64, -(2n ** 63n) - 1n), 2n ** 63n - 1n);
assert.strictEqual(BigInt.asIntN(1, 1n), -1n);
assert.strictEqual(BigInt.asIntN(8, 255n + (1n << 200n)), -1n);
assert.strictEqual(BigInt.asUintN(200, -1n), (1n << 200n) - 1n);
assert.strictEqual(BigInt.asUintN(2 ** 53 - 1, 7n), 7n);
assert.strictEqual(BigInt.asIntN(2 ** 53 - 1, -7n), -7n);
for (const [bits, expected] of [[undefined, 0n], [NaN, 0n], [null, 0n], [-0.9, 0n], ['8', 44n], [8.9, 44n], [true, 0n], [[8], 44n], [{ valueOf: () => 8 }, 44n]]) assert.strictEqual(BigInt.asUintN(bits, 300n), expected);
for (const bits of [-1, 2 ** 53, Infinity]) for (const wrap of [BigInt.asIntN, BigInt.asUintN]) range(() => wrap(bits, 1n));
range(() => BigInt.asUintN(2 ** 53 - 1, -1n));
for (const bits of [8n, Symbol('bits')]) type(() => BigInt.asIntN(bits, 1n));
type(() => BigInt.asIntN(8, 1));
type(() => BigInt.asIntN(8));

const text = (value, radix) => {
  let rest = value < 0n ? -value : value, digits = '';
  do { digits = '0123456789abcdefghijklmnopqrstuvwxyz'[Number(rest % BigInt(radix))] + digits; } while (rest /= BigInt(radix));
  return (value < 0n ? '-' : '') + digits;
};
const values = [0n, 1n, 35n, 36n, 999999999n, 1000000000n, 10n ** 18n, 10n ** 27n + 5n, 3n ** 300n];
for (const bits of [31n, 32n, 33n, 63n, 64n, 65n, 96n, 128n, 1000n]) values.push(1n << bits, (1n << bits) - 1n, (1n << bits) + 1n);
for (const value of values.flatMap((value) => [value, -value])) {
  for (let radix = 2; radix <= 36; radix++) assert.strictEqual(value.toString(radix), text(value, radix));
  const magnitude = value < 0n ? -value : value;
  assert.strictEqual(BigInt(value.toString()), value);
  for (const [prefix, radix] of [['0x', 16], ['0o', 8], ['0b', 2]]) assert.strictEqual(BigInt(prefix + '000' + magnitude.toString(radix)), magnitude);
  for (const other of values.slice(1)) {
    assert.strictEqual((value / other) * other + value % other, value);
    assert.strictEqual((value + other) * (value - other), value * value - other * other);
    assert.strictEqual(BigInt.asUintN(77, value * other), ((value * other) % (1n << 77n) + (1n << 77n)) % (1n << 77n));
  }
}

const long = '9'.repeat(5000);
assert.strictEqual(BigInt(long), 10n ** 5000n - 1n);
assert.strictEqual((10n ** 5000n - 1n).toString(), long);
assert.strictEqual(0xffff_ffff_ffff_ffff_fn, 2n ** 68n - 1n);
assert.strictEqual(1_000_000_000_000_000_000_000n, 10n ** 21n);
for (const source of ['1__0n', '1_n', '0x_1n', '01n', '1.5n', '1e3n']) assert.throws(() => new Function(`return ${source}`), SyntaxError);
for (const string of ['0x', '1_0', '1n', '-0x1', '1.0', '1e3', '0b2', '0o8']) assert.throws(() => BigInt(string), SyntaxError);
assert.strictEqual(BigInt(' \n-12\t'), -12n);
assert.strictEqual(BigInt(''), 0n);

console.log('ok');
