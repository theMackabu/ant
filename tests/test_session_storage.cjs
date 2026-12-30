const assert = require('node:assert');
const { Worker, isMainThread, parentPort } = require('node:worker_threads');

const storage = sessionStorage;

if (!isMainThread) {
  const before = [storage.getItem('who'), storage.length];
  storage.setItem('who', 'worker');
  storage.setItem('extra', '1');
  parentPort.once('message', () => {
    parentPort.postMessage([storage.getItem('who'), storage.length]);
    parentPort.close();
  });
  parentPort.postMessage(before);
} else {
  assert.strictEqual(storage.length, 0);

  for (const [key, value, name, text] of [
    [5, 6, '5', '6'], [null, null, 'null', 'null'], [undefined, undefined, 'undefined', 'undefined'], [true, 1.5, 'true', '1.5'],
    [{ toString: () => 'object' }, { toString: () => 'text' }, 'object', 'text'], [['a', 'b'], [1, 2], 'a,b', '1,2'],
    ['', '', '', ''], ['é€😀', '😀', 'é€😀', '😀'], ['with\0null', 'a\0b', 'with\0null', 'a\0b'],
  ]) {
    storage.setItem(key, value);
    assert.strictEqual(storage.getItem(name), text);
    assert.strictEqual(storage.getItem(key), text);
    storage.removeItem(key);
    assert.strictEqual(storage.getItem(name), null);
  }
  assert.strictEqual(storage.length, 0);

  for (const name of ['b', 'a', 'c', 'b']) storage.setItem(name, name);
  assert.strictEqual(storage.length, 3);
  const keys = () => Array.from({ length: storage.length }, (_, index) => storage.key(index)).sort();
  assert.deepStrictEqual(keys(), ['a', 'b', 'c']);
  storage.removeItem('a');
  assert.deepStrictEqual(keys(), ['b', 'c']);
  assert.strictEqual(storage.key('0'), storage.key(0));
  for (const index of [2, 100, -1, Infinity]) assert.strictEqual(storage.key(index), index === Infinity ? storage.key(0) : null);

  assert.throws(() => storage.setItem(Symbol('key'), 1), TypeError);
  assert.throws(() => storage.setItem('key', Symbol('value')), TypeError);
  assert.throws(() => storage.setItem('key', { toString() { throw new RangeError('stop'); } }), RangeError);
  assert.throws(() => storage.setItem('key'), TypeError);
  assert.throws(() => storage.getItem(), TypeError);
  assert.throws(() => storage.getItem.call({}, 'b'), TypeError);
  assert.strictEqual(storage.getItem('key'), null);

  storage.setItem('late', { toString() { storage.clear(); storage.setItem('inner', 1); return 'late'; } });
  assert.deepStrictEqual(keys(), ['inner', 'late']);

  storage.clear();
  for (let i = 0; i < 3000; i++) storage.setItem(`key${i}`, `value${i}`);
  for (let i = 0; i < 3000; i += 2) storage.removeItem(`key${i}`);
  assert.strictEqual(storage.length, 1500);
  for (let i = 0; i < 3000; i++) assert.strictEqual(storage.getItem(`key${i}`), i % 2 ? `value${i}` : null);

  storage.clear();
  storage.setItem('who', 'main');
  const worker = new Worker(__filename);
  worker.once('message', (before) => {
    assert.deepStrictEqual(before, [null, 0]);
    assert.strictEqual(storage.getItem('who'), 'main');
    assert.strictEqual(storage.length, 1);
    storage.clear();
    worker.once('message', (after) => {
      assert.deepStrictEqual(after, ['worker', 2]);
      console.log('ok');
    });
    worker.postMessage('continue');
  });
}
