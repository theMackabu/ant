const assert = require('node:assert/strict');
const { AsyncLocalStorage } = require('node:async_hooks');
const zlib = require('node:zlib');

const storage = new AsyncLocalStorage();
const text = Buffer.from('one-shot compression');
const invalid = Buffer.from([255, 255, 255]);
const pending = new Set();
let tick = false;
let microtask = false;

function check(method, input, options, expected) {
  const label = method + (expected ? ' success' : ' error');
  pending.add(label);
  storage.run(label, () => {
    function done(error, result) {
      assert.ok(pending.delete(label), label);
      assert.ok(tick && microtask, label);
      assert.equal(storage.getStore(), label);
      storage.enterWith('changed');
      if (expected) {
        assert.equal(error, null);
        assert.deepEqual(result, expected);
      } else {
        assert.ok(error instanceof Error, label);
        assert.equal(arguments.length, 1);
      }
    }
    const result = options ? zlib[method](input, options, done) : zlib[method](input, done);
    assert.equal(result, undefined);
    assert.ok(pending.has(label), label);
    assert.equal(storage.getStore(), label);
  });
}

for (const [encode, decode] of [
  ['gzip', 'gunzip'],
  ['deflate', 'inflate'],
  ['deflateRaw', 'inflateRaw'],
  ['brotliCompress', 'brotliDecompress'],
]) {
  const compressed = zlib[encode + 'Sync'](text);
  check(encode, text, {}, compressed);
  check(decode, compressed, null, text);
  check(decode, invalid);
}
check('unzip', zlib.gzipSync(text), null, text);
check('unzip', invalid);
check('gzip', text, { maxOutputLength: 1 });
clearImmediate(0);
clearImmediate(setImmediate(assert.fail));
assert.throws(() => zlib.gzip(text, { level: 99 }, assert.fail), RangeError);
assert.throws(() => zlib.gunzipSync(invalid));

process.nextTick(() => { tick = true; });
queueMicrotask(() => { microtask = true; });
process.once('beforeExit', () => {
  assert.deepEqual([...pending], []);
  assert.equal(storage.getStore(), undefined);
  console.log('ok');
});
