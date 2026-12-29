const assert = require('node:assert');

const count = 12000;
const names = Array.from({ length: count }, (_, i) => 'key' + i);
const shapes = Array.from({ length: 30 }, (_, i) => ({ ['p' + i]: 1, size: i }));

const reads = {
  'nothing': ['', 'undefined', () => undefined],
  'a fixed name': ['', 'table.size', () => -1],
  'the name just written': ['', 'table[names[i]]', (i) => i],
  'an older name': ['', 'table[names[i >> 1]]', (i) => i >> 1],
  'a missing name': ['', 'table[names[names.length - 1 - (i >> 2)]]', (i) => (count - 1 - (i >> 2) <= i ? count - 1 - (i >> 2) : undefined)],
  'in': ['', 'names[i >> 1] in table', () => true],
  'a property at a site with many shapes': ['const size = (item) => item.size; for (let r = 0; r < 200; r++) for (const item of shapes) size(item);', 'size(table)', () => -1],
  'a missing property at a site with many shapes': ['const gone = (item) => item.gone; for (let r = 0; r < 200; r++) for (const item of shapes) gone(item);', 'gone(table)', () => undefined],
  'the number of matches': ['const has = (item, name) => item[name] !== undefined;', 'has(table, names[i])', () => true],
};

function run([setup, expression, expected]) {
  const fill = new Function('names', 'shapes', `${setup}
    const table = { size: -1 }, seen = [], start = process.cpuUsage().user;
    for (let i = 0; i < names.length; i++) { table[names[i]] = i; seen.push(${expression}); }
    return { time: process.cpuUsage().user - start, seen, table };`);
  let best = Infinity;
  for (let round = 0; round < 2; round++) {
    const { time, seen, table } = fill(names, shapes);
    best = Math.min(best, time);
    assert.strictEqual(Object.keys(table).length, count + 1);
    for (let i = 0; i < count; i++) if (seen[i] !== expected(i)) assert.strictEqual(seen[i], expected(i), `${expression} at ${i}`);
  }
  return best;
}

const filling = run(reads.nothing), slow = [];
for (const [name, read] of Object.entries(reads)) {
  const time = run(read);
  if (time > filling * 10 + 50000) slow.push(`reading ${name} after every write: ${time} µs, only filling: ${filling} µs`);
}
assert.deepStrictEqual(slow, [], 'filling an object while reading from it takes far longer than filling it');
const removed = { x: 1, size: 2, y: 3 }, shapes2 = shapes.slice(0, 12), size = new Function('item', 'return item.size;');
delete removed.x;
for (let i = 0; i < 4000; i++) {
  assert.strictEqual(size(removed), i < 2000 ? 2 : 5);
  assert.strictEqual(size(shapes2[i % 12]), i % 12);
  if (i === 1999) removed.size = 5;
}
delete removed.size;
assert.strictEqual(size(removed), undefined);
removed.size = 7;
assert.strictEqual(size(removed), 7);
console.log('ok');
