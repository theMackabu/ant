import assert from 'node:assert/strict';
import { once } from 'node:events';
import { Worker, isMainThread, parentPort, workerData } from 'node:worker_threads';

const low = 0x11223344;
const high = 0x55667788;
const buffer = isMainThread ? new SharedArrayBuffer(4 + 256 * 4) : workerData;
const stop = new Int32Array(buffer, 0, 1);
const values = new Int32Array(buffer, 4);

if (isMainThread) {
  values.fill(low);
  const worker = new Worker(new URL(import.meta.url), { workerData: buffer });
  const exited = once(worker, 'exit');
  try {
    await once(worker, 'message');
    for (const compare of [undefined, (a, b) => a - b]) {
      for (let i = 0; i < 12; i++) {
        values.sort(compare);
        const copy = values.toSorted(compare);
        assert.ok(copy.every(v => v === low || v === high), 'copied a partial element');
        assert.ok(copy.every((v, j) => j === 0 || copy[j - 1] <= v), 'snapshot was not sorted');
      }
    }
  } finally {
    Atomics.store(stop, 0, 1);
    const [code] = await exited;
    assert.equal(code, 0);
  }
  console.log('PASS typed array sort across workers');
} else {
  Atomics.store(values, 0, high);
  parentPort.postMessage('ready');
  let value = high;
  while (!Atomics.load(stop, 0)) {
    for (let i = 0; i < values.length; i++) Atomics.store(values, i, value);
    value = value === high ? low : high;
  }
}
