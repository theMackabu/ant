const assert = require('node:assert');

const seen = [];
for (const count of [0, 1, 2, 255, 256, 257, 1000, 70000]) {
  const values = Array.from({ length: count }, (_, i) => i + 1);
  process.nextTick((...args) => {
    seen.push(count);
    assert.strictEqual(args.length, count);
    assert.deepStrictEqual(args, values);
  }, ...values);
}

setTimeout(() => {
  assert.deepStrictEqual(seen, [0, 1, 2, 255, 256, 257, 1000, 70000]);
  console.log('process.nextTick argument counts ok');
}, 5);
