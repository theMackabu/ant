const assert = require('node:assert');

const changes = {
  detached: (buffer) => structuredClone(buffer, { transfer: [buffer] }),
  shrunk: (buffer) => buffer.resize(2),
};
const { map, forEach, filter, join, slice, reduce, every, find, indexOf } = Array.prototype;

for (const [name, change] of Object.entries(changes)) {
  const buffer = new ArrayBuffer(4, { maxByteLength: 8 }), view = new Uint8Array(buffer, 0, 4).fill(7);
  assert.deepStrictEqual(map.call(view, (value) => value), [7, 7, 7, 7]);
  change(buffer);

  let calls = 0;
  const count = () => { calls++; return true; };
  assert.deepStrictEqual([map.call(view, count), filter.call(view, count), slice.call(view)], [[], [], []], name);
  assert.deepStrictEqual([every.call(view, count), find.call(view, count), reduce.call(view, count, 'none')], [true, undefined, 'none'], name);
  assert.deepStrictEqual([join.call(view), indexOf.call(view, 7)], ['', -1], name);
  forEach.call(view, count);
  assert.strictEqual(calls, 0, name);
}
console.log('ok');
