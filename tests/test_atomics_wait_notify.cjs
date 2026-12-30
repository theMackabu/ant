const assert = require('node:assert');
const { Worker, isMainThread, parentPort, workerData } = require('node:worker_threads');

const shared = (length) => new Int32Array(new SharedArrayBuffer(length * 4));
const pause = (ms) => Atomics.wait(shared(1), 0, 0, ms);

function lock(cells) {
  for (let seen = Atomics.compareExchange(cells, 0, 0, 1); seen !== 0; seen = Atomics.exchange(cells, 0, 2)) {
    if (seen === 2 || Atomics.exchange(cells, 0, 2) !== 0) assert.notStrictEqual(Atomics.wait(cells, 0, 2, 20000), 'timed-out');
    else return;
  }
}

function unlock(cells) {
  if (Atomics.exchange(cells, 0, 0) === 2) Atomics.notify(cells, 0, 1);
}

if (!isMainThread) {
  const { mode, id, memory } = workerData;
  if (mode === 'lock') {
    const cells = new Int32Array(memory);
    for (let i = 0; i < 400; i++) {
      lock(cells);
      cells[1] = cells[1] + 1;
      unlock(cells);
    }
    parentPort.postMessage('done');
  } else {
    const cells = mode === 'big' ? new BigInt64Array(memory) : new Int32Array(memory);
    const one = mode === 'big' ? 1n : 1;
    Atomics.add(cells, 1, one);
    const result = Atomics.wait(cells, 0, mode === 'big' ? 0n : 0, 20000);
    parentPort.postMessage({ id, result, place: Number(Atomics.add(cells, 2, one)) });
  }
} else {
  const start = (mode, id, memory) => {
    const worker = new Worker(__filename, { workerData: { mode, id, memory } });
    return new Promise((resolve, reject) => worker.once('message', resolve).once('error', reject));
  };

  const queue = async (mode) => {
    const memory = new SharedArrayBuffer(32);
    const cells = mode === 'big' ? new BigInt64Array(memory) : new Int32Array(memory);
    const waiting = [];
    for (let id = 0; id < 4; id++) {
      waiting.push(start(mode, id, memory));
      while (Atomics.load(cells, 1) < id + 1) pause(1);
      pause(20);
    }
    return { cells, waiting };
  };

  const main = async () => {
    const alive = setInterval(() => {}, 1000);
    for (const mode of ['int', 'big']) {
      const { cells, waiting } = await queue(mode);
      let woken = 0;
      for (let i = 0; i < 4; i++) woken += Atomics.notify(cells, 0, 1);
      assert.strictEqual(woken, 4);
      assert.deepStrictEqual((await Promise.all(waiting)).map(({ result }) => result), ['ok', 'ok', 'ok', 'ok']);
    }

    const { cells, waiting } = await queue('int');
    for (let i = 0; i < 4; i++) {
      assert.strictEqual(Atomics.notify(cells, 0, 1), 1);
      while (Atomics.load(cells, 2) < i + 1) pause(1);
    }
    assert.deepStrictEqual((await Promise.all(waiting)).map(({ place }) => place), [0, 1, 2, 3]);

    const memory = new SharedArrayBuffer(8);
    await Promise.all(Array.from({ length: 5 }, (_, id) => start('lock', id, memory)));
    assert.deepStrictEqual([...new Int32Array(memory)], [0, 2000]);

    const order = shared(1), settled = [];
    const promises = [1, 2, 3].map((id) => Atomics.waitAsync(order, 0, 0).value.then((result) => settled.push(id + result)));
    assert.strictEqual(Atomics.notify(order, 0, 2), 2);
    await Promise.all(promises.slice(0, 2));
    assert.deepStrictEqual(settled, ['1ok', '2ok']);
    assert.strictEqual(Atomics.notify(order, 0), 1);
    await promises[2];

    const values = shared(4);
    values[1] = 7;
    const big = new BigInt64Array(new SharedArrayBuffer(32));
    big[1] = -1n;
    const results = [
      [[values, 1, 7, 1], 'timed-out'], [[values, '1', 7, 1], 'timed-out'], [[values, { valueOf: () => 1 }, 0, 1], 'not-equal'],
      [[values, 1, '7', 1], 'timed-out'], [[values, 1, 2 ** 32 + 7, 1], 'timed-out'], [[values, 0, undefined, 1], 'timed-out'],
      [[values, 0, 0, '2'], 'timed-out'], [[values, 0, 0, null], 'timed-out'], [[values, 0, 0, -5], 'timed-out'], [[values, 0, 0, -Infinity], 'timed-out'], [[values, 1, 0], 'not-equal'],
      [[big, 0, 0n, 1], 'timed-out'], [[big, 1, 0n, 1], 'not-equal'], [[big, 1, 2n ** 64n - 1n, 1], 'timed-out'],
      [[values, -1, 0, 1], RangeError], [[values, 4, 0, 1], RangeError], [[values, 0, 0, { valueOf() { throw new RangeError('stop'); } }], RangeError],
      [[values, 0, 0n, 1], TypeError], [[values, 0, Symbol('v'), 1], TypeError], [[values, 0, 0, 1n], TypeError], [[big, 0, 0, 1], TypeError],
      [[new Int32Array(4), 0, 0, 1], TypeError], [[new Uint32Array(new SharedArrayBuffer(4)), 0, 0, 1], TypeError], [[new BigUint64Array(new SharedArrayBuffer(8)), 0, 0n, 1], TypeError], [[], TypeError], [[{}, 0, 0, 1], TypeError],
    ];
    for (const [args, expected] of results) {
      if (typeof expected !== 'string') {
        assert.throws(() => Atomics.wait(...args), expected);
        assert.throws(() => Atomics.waitAsync(...args), expected);
        continue;
      }
      assert.strictEqual(Atomics.wait(...args), expected);
      const { async, value } = Atomics.waitAsync(...args);
      assert.strictEqual(await value, expected);
      assert.strictEqual(async, expected === 'timed-out' && Number(args[3]) > 0);
    }

    for (const args of [[values, '1'], [values, 0, -1], [values, 0, NaN], [values, 0, null], [values], [big, 0], [new Int32Array(4), 0, 1]]) assert.strictEqual(Atomics.notify(...args), 0);
    for (const args of [[values, 9], [new Int32Array(4), 9]]) assert.throws(() => Atomics.notify(...args), RangeError);
    const resizable = new ArrayBuffer(16, { maxByteLength: 32 });
    const resized = new Int32Array(resizable);
    assert.strictEqual(Atomics.notify(resized, { valueOf() { resizable.resize(0); return 3; } }), 0);
    assert.throws(() => Atomics.load(resized, 0), RangeError);
    for (const args of [[values, 0, 1n], [values, 0, Symbol('n')], [new Uint8Array(4), 0], []]) assert.throws(() => Atomics.notify(...args), TypeError);
    assert.deepStrictEqual([4, '4', { valueOf: () => 8 }, 3, undefined].map((size) => Atomics.isLockFree(size)), [true, true, true, false, false]);
    for (const size of [4n, Symbol('size')]) assert.throws(() => Atomics.isLockFree(size), TypeError);
    for (const rounds of ['1', 1.5, NaN, null]) assert.throws(() => Atomics.pause(rounds), TypeError);
    assert.strictEqual(Atomics.pause(1), undefined);
    console.log('ok');
    clearInterval(alive);
    process.exit(0);
  };
  main().catch((error) => { console.error(error); process.exit(1); });
}
