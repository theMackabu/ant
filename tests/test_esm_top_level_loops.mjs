import assert from 'node:assert';
import twice, { count, add, table } from './fixtures/esm-top-level/lib.mjs';
import { warm, double, count as through } from './fixtures/esm-top-level/index.mjs';
import * as self from './test_esm_top_level_loops.mjs';
export { table as again } from './fixtures/esm-top-level/lib.mjs';

export let running = 0;
export const done = [];
let sum = 0;
for (let i = 0; i < 20000; i++) {
  running = i;
  sum = (sum + twice(i) + table[i & 3] + count) % 1000003;
  if (i % 5000 === 4999) { add(1); done.push(self.running); }
}
assert.strictEqual(running, 19999);
assert.strictEqual(self.running, 19999);
assert.deepStrictEqual(done, [4999, 9999, 14999, 19999]);
assert.strictEqual(count, 4);
assert.strictEqual(through, 4);

let expected = 0, step = 0;
const twiceAgain = (x) => x * 2, copy = [1, 2, 3, 4];
for (let i = 0; i < 20000; i++) {
  expected = (expected + twiceAgain(i) + copy[i & 3] + step) % 1000003;
  if (i % 5000 === 4999) step++;
}
assert.strictEqual(sum, expected);

let caught = 0;
for (let i = 0; i < 6000; i++) {
  try { if (i % 100 === 0) throw new RangeError(String(double(i))); sum += warm; } catch (error) { caught += Number(error.message); }
}
assert.strictEqual(caught, 2 * 100 * (59 * 60 / 2));
await null;
for (let i = 0; i < 6000; i++) running = -i;
assert.strictEqual(self.running, -5999);
console.log('ok');
