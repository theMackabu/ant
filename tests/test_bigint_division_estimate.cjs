const assert = require('node:assert');

const B = 1n << 32n;

function check(a, b) {
  const q = a / b, r = a % b;
  assert.ok(q * b + r === a && r >= 0n && r < b, `${a} / ${b} gave ${q} remainder ${r}`);
}

const scale = 1n << 1074n;
const tenth = (3602879701896397n * scale) >> 55n;
assert.strictEqual((2147483648n * scale) / tenth, 21474836479n);
check(2147483648n * scale, tenth);

const limbs = [0n, 1n, 2n, (1n << 31n) - 1n, 1n << 31n, (1n << 31n) + 1n, B - 2n, B - 1n];
for (const v1 of limbs) for (const v0 of limbs) for (const low of [0n, 1n, B - 1n]) {
  const divisor = ((v1 << 32n) | v0) << 32n | low;
  if (!divisor) continue;
  for (const u2 of limbs) for (const u1 of limbs) {
    const top = ((u2 << 32n) | u1) << 64n;
    check(top, divisor);
    check(top | (B - 1n), divisor);
    if (divisor > 1n) check(divisor * (B - 1n) + (divisor - 1n), divisor);
    check((divisor << 64n) - 1n, divisor);
  }
}
console.log('ok');
