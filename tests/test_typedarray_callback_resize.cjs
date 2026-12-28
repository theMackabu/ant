const assert = require('node:assert');

const changes = {
  resize: (buffer) => buffer.resize(8),
  transfer: (buffer) => structuredClone(buffer, { transfer: [buffer] }),
};

function visit(name, change, answer) {
  const buffer = new ArrayBuffer(16, { maxByteLength: 32 }), view = new Int32Array(buffer).fill(7), seen = [];
  const callback = (value) => {
    seen.push(value);
    if (seen.length === 1) changes[change](buffer);
    return answer;
  };
  const result = view[name](name.startsWith('reduce') ? (sum, value) => (callback(value), sum + 1) : callback, 0);
  return { seen, result };
}

const gone = undefined;
for (const change of Object.keys(changes)) {
  const forward = change === 'resize' ? [7, 7, gone, gone] : [7, gone, gone, gone];
  const backward = change === 'resize' ? [7, gone, 7, 7] : [7, gone, gone, gone];
  for (const name of ['forEach', 'map', 'filter', 'find', 'findIndex', 'some', 'reduce']) assert.deepStrictEqual(visit(name, change, false).seen, forward, `${name} ${change}`);
  assert.deepStrictEqual(visit('every', change, true).seen, forward, `every ${change}`);
  for (const name of ['findLast', 'findLastIndex', 'reduceRight']) assert.deepStrictEqual(visit(name, change, false).seen, backward, `${name} ${change}`);

  assert.strictEqual(visit('every', change, true).result, true);
  assert.strictEqual(visit('reduce', change).result, 4);
  assert.deepStrictEqual([...visit('map', change, 5).result], [5, 5, 5, 5]);
  assert.deepStrictEqual([...visit('filter', change, true).result], forward.map((value) => value ?? 0));
}

const growing = new ArrayBuffer(4, { maxByteLength: 16 });
let calls = 0;
new Int32Array(growing).forEach(() => { calls++; growing.resize(16); });
assert.strictEqual(calls, 1);
console.log('ok');
