const assert = require("node:assert");

const before = process.memoryUsage().rss;
const arr = [];
for (let k = 2, i = 0; i < 32; i++, k *= 2) arr[k - 2] = k;

assert.equal(arr.length, 2 ** 32 - 1);
for (let k = 2, i = 0; i < 32; i++, k *= 2) assert.equal(arr[k - 2], k);
assert.equal(Object.keys(arr).length, 32);
assert.ok(process.memoryUsage().rss - before < 64 * 1048576);

const packed = [];
for (let i = 0; i < 4096; i++) packed[i] = i;
packed[8000] = 1;
packed[8001] = 2;
assert.equal(packed.length, 8002);
assert.equal(packed[4095], 4095);
assert.equal(packed[4096], undefined);
assert.equal(packed[8000] + packed[8001], 3);

for (const size of [1100, 1500, 2000, 2900]) {
  const holey = [];
  for (let i = 0; i < size; i++) holey[i] = 0;
  delete holey[1];
  holey[3000] = 2;
  holey.push(3);
  assert.equal(holey.length, 3002);
  assert.equal(holey.indexOf(2), 3000);
  assert.equal(holey.lastIndexOf(2), 3000);
  assert.deepEqual(holey.slice(-2), [2, 3]);
  assert.equal(Object.keys(holey).length, size + 1);
}

const filled = [];
filled[2000] = 7;
for (let i = 0; i < 1999; i++) filled[i] = 0;
assert.equal(filled.indexOf(7), 2000);
assert.deepEqual(filled.slice(-1), [7]);
assert.equal(filled.reduce((n, v) => n + (v === 7), 0), 1);

const shrunk = [];
for (let i = 0; i < 8192; i++) shrunk.push(i);
shrunk.length = 10;
shrunk[5000] = -1;
assert.equal(shrunk.indexOf(-1), 5000);
assert.deepEqual(shrunk.slice(-1), [-1]);

const pushed = [];
const pushedBefore = process.memoryUsage().rss;
for (let k = 2; k <= 4194304; k *= 2) {
  pushed[k - 2] = k;
  pushed.push(1);
}
assert.equal(Object.keys(pushed).length, 44);
assert.equal(pushed.length, 4194304);
assert.ok(process.memoryUsage().rss - pushedBefore < 16 * 1048576);

console.log("array sparse doubling index ok");
