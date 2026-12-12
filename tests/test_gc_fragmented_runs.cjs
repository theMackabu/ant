const assert = require('node:assert');

function build(stride, count) {
  const keep = [];
  for (let i = 0; i < count; i++) {
    const o = { id: i, twice: i * 2 };
    if (i % stride === 0) keep.push(o);
  }
  return keep;
}

function churn(rounds, size) {
  const window = new Array(64).fill(null);
  let sum = 0;
  for (let r = 0; r < rounds; r++) {
    for (let i = 0; i < size; i++) {
      const o = { id: i, twice: r };
      const a = [i, r, o];
      window[i & 63] = a;
      sum += o.id + a.length;
    }
    for (const a of window) {
      if (!a) continue;
      assert.strictEqual(a[2].id, a[0]);
      assert.strictEqual(a[2].twice, a[1]);
    }
  }
  return sum;
}

for (const stride of [2, 3, 8, 64]) {
  const count = 400000;
  const keep = build(stride, count);
  const size = 100000, rounds = 6;
  assert.strictEqual(churn(rounds, size), rounds * (size * (size - 1) / 2 + 3 * size));
  assert.strictEqual(keep.length, Math.ceil(count / stride));
  for (let i = 0; i < keep.length; i++) {
    assert.strictEqual(keep[i].id, i * stride);
    assert.strictEqual(keep[i].twice, i * stride * 2);
  }
  const seen = new Set(keep);
  assert.strictEqual(seen.size, keep.length);
}

console.log('ok');
