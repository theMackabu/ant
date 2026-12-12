const assert = require('node:assert');
const { Readable, Writable, finished } = require('node:stream');

const events = ['end', 'finish', 'close', 'error'];
const counts = (stream) => events.map((name) => stream.listenerCount(name));

function testCleanupRemovesListeners() {
  const readable = new Readable({ read() {} });
  const before = counts(readable);
  let calls = 0;

  const cleanup = finished(readable, () => calls++);
  assert.strictEqual(typeof cleanup, 'function');
  assert.notDeepStrictEqual(counts(readable), before);

  assert.strictEqual(cleanup(), undefined);
  assert.deepStrictEqual(counts(readable), before);
  cleanup();
  assert.deepStrictEqual(counts(readable), before);

  readable.on('error', () => {});
  readable.destroy(new Error('boom'));
  return new Promise((resolve) => setImmediate(() => {
    assert.strictEqual(calls, 0);
    resolve();
  }));
}

function testCleanupInsideCallback() {
  return new Promise((resolve) => {
    const stream = Readable.from([Buffer.from('payload')]);
    const before = counts(stream);
    const cleanup = finished(stream, { readable: true, writable: false }, (error) => {
      cleanup();
      assert.strictEqual(error ?? null, null);
      assert.deepStrictEqual(counts(stream), before);
      resolve();
    });
    stream.resume();
  });
}

function testWritableCleanup() {
  const writable = new Writable({ write(chunk, encoding, callback) { callback(); } });
  const before = counts(writable);
  const cleanup = finished(writable, () => assert.fail('callback ran after cleanup'));
  cleanup();
  assert.deepStrictEqual(counts(writable), before);
  writable.end('x');
  return new Promise((resolve) => setImmediate(resolve));
}

(async () => {
  await testCleanupRemovesListeners();
  await testCleanupInsideCallback();
  await testWritableCleanup();
  console.log('ok');
})().catch((error) => {
  console.error(error);
  process.exit(1);
});
