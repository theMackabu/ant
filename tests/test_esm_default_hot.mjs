import assert from 'node:assert';
import fs from 'node:fs';
import value, { set } from './fixtures/esm-default-hot/live.mjs';
import { default as again } from './fixtures/esm-default-hot/live.mjs';
import * as live from './fixtures/esm-default-hot/live.mjs';
import Shape from './fixtures/esm-default-hot/shape.mjs';
import nothing from './fixtures/esm-default-hot/nothing.mjs';
import add from './fixtures/esm-default-hot/add.mjs';
import common from './fixtures/esm-default-hot/common.cjs';
import data from './fixtures/esm-default-hot/data.json' with { type: 'json' };
import text, { before, after } from './fixtures/esm-default-hot/early.mjs';

function sum(n, change) {
  let total = 0;
  for (let i = 0; i < n; i++) {
    if (i === change) set(100);
    total += value + again + live.default;
  }
  return total;
}
for (let k = 0; k < 200; k++) assert.strictEqual(sum(50, -1), 150);
assert.strictEqual(sum(1000, 500), 500 * 3 + 500 * 300);
assert.strictEqual(sum(50, -1), 15000);
set('s');
assert.strictEqual(sum(1, -1), '0sss');
set(undefined);
assert.ok(Number.isNaN(sum(200, -1)));
set(2);
assert.strictEqual(sum(200, -1), 1200);

function mixed(n) {
  let total = 0;
  for (let i = 0; i < n; i++) total += new Shape(i).twice() + Shape.unit + add(i, 1) + common.f(1) + data.size + (nothing === undefined ? 1 : 0);
  return total;
}
for (let k = 0; k < 200; k++) assert.strictEqual(mixed(20), 3 * 190 + 20 * 11);
assert.strictEqual(common.default, 'inner');

function reads(n) { let count = 0; for (let i = 0; i < n; i++) if (typeof fs.readFileSync === 'function') count++; return count; }
assert.strictEqual(reads(20000), 20000);

assert.strictEqual(before, '{"ReferenceError":3000}');
assert.strictEqual(after, '{"ready":3000}');
assert.strictEqual(text, 'ready');
console.log('ok');
