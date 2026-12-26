import assert from 'node:assert/strict';
import { createRequire, isBuiltin } from 'node:module';
import { PassThrough, Readable } from 'node:stream';
import consumers, { arrayBuffer, blob, buffer, bytes, json, text } from 'node:stream/consumers';

const require = createRequire(import.meta.url);
for (const id of ['stream/consumers', 'node:stream/consumers']) {
  assert.ok(isBuiltin(id));
  assert.equal(require(id), consumers);
}
assert.deepEqual(Object.keys(consumers).sort(), ['arrayBuffer', 'blob', 'buffer', 'bytes', 'json', 'text']);

{
  const input = new Uint8Array([0, 1, 2, 3]);
  const result = await arrayBuffer(Readable.from([input.subarray(1, 3), Buffer.from([4])]));
  assert.ok(result instanceof ArrayBuffer);
  input.fill(42);
  assert.deepEqual([...new Uint8Array(result)], [1, 2, 4]);
  assert.equal((await arrayBuffer([])).byteLength, 0);
  const view = await bytes([Buffer.from('ab'), new Uint8Array([99])]);
  assert.equal(Object.getPrototypeOf(view), Uint8Array.prototype);
  assert.deepEqual([...view], [97, 98, 99]);

  async function* reuse() {
    const chunk = new Uint8Array([1]);
    yield chunk;
    chunk[0] = 2;
    yield chunk;
  }
  assert.deepEqual([...await bytes(reuse())], [2, 2]);
}

{
  const mixed = ['a', new Blob(['b']), new DataView(new Uint8Array([0, 99]).buffer, 1), {}];
  const result = await buffer(mixed);
  assert.ok(Buffer.isBuffer(result));
  assert.equal(result.toString(), 'abc[object Object]');
  const data = await blob(mixed);
  assert.ok(data instanceof Blob);
  assert.equal(await data.text(), result.toString());
}

{
  async function* chunks() {
    yield new Uint8Array([0xef, 0xbb]);
    yield new Uint8Array([0xbf, 0xe2]);
    await Promise.resolve();
    yield new Uint8Array([0x82, 0xac]);
    yield '!';
    yield new Uint8Array([0xf0, 0x9f]);
  }
  assert.equal(await text(chunks()), '€!\ufffd');
  assert.equal(await text([Promise.resolve('a'), 'b']), 'ab');
  assert.deepEqual(await json(Readable.from(['{"x":', Buffer.from('42}')])), { x: 42 });
  await assert.rejects(json(['{']), SyntaxError);
  await assert.rejects(text(null), TypeError);
}

{
  const stream = new PassThrough();
  const result = text(stream);
  stream.write('first');
  await new Promise(resolve => setImmediate(resolve));
  stream.end('last');
  assert.equal(await result, 'firstlast');
  const failed = new PassThrough();
  const rejected = buffer(failed);
  const error = new Error('read failed');
  failed.destroy(error);
  await assert.rejects(rejected, e => e === error);
}

{
  let closed = false;
  const source = {
    [Symbol.asyncIterator]() { return this; },
    next() { return { value: {}, done: false }; },
    async return() {
      await Promise.resolve();
      closed = true;
      throw new Error('cleanup failed');
    },
  };
  await assert.rejects(text(source), e => e.code === 'ERR_INVALID_ARG_TYPE');
  assert.equal(closed, true);
}

{
  let controller;
  const stream = new ReadableStream({ start(c) { controller = c; } });
  const pending = json(stream);
  await assert.rejects(text(stream), e => e.code === 'ERR_INVALID_STATE');
  controller.enqueue('"web"');
  controller.close();
  assert.equal(await pending, 'web');
  assert.equal(stream.locked, false);

  const broken = new ReadableStream({ start(c) { c.error(new Error('broken')); } });
  await assert.rejects(blob(broken), /broken/);
  assert.equal(broken.locked, false);

  const empty = new ReadableStream({ start(c) { controller = c; } });
  const read = text(empty);
  controller.close();
  assert.equal(await read, '');
  assert.equal(empty.locked, false);

  const failed = new ReadableStream({ start(c) { controller = c; } });
  const pendingRead = bytes(failed);
  controller.error(new Error('pending read failed'));
  await assert.rejects(pendingRead, /pending read failed/);
  assert.equal(failed.locked, false);

  let cancelled = false;
  const invalid = new ReadableStream({
    start(c) { c.enqueue({}); },
    async cancel() {
      await new Promise(resolve => setImmediate(resolve));
      cancelled = true;
    },
  });
  await assert.rejects(text(invalid), e => e.code === 'ERR_INVALID_ARG_TYPE');
  assert.equal(cancelled, true);
  assert.equal(invalid.locked, false);
}

console.log('stream consumers: ok');
