import assert from 'node:assert';
import { Readable, PassThrough } from 'node:stream';
import zlib from 'node:zlib';

const objects = (items, options = {}) => Readable.from(items, { objectMode: true, ...options });
const drain = async (iterable) => { const out = []; for await (const x of iterable) out.push(x); return out; };

assert.strictEqual(typeof Readable.prototype.iterator, 'function');
assert.strictEqual(Readable.prototype.iterator.length, 1);

{
  const stream = objects([1, 2, 3]);
  for await (const x of stream.iterator()) { void x; break; }
  assert.strictEqual(stream.destroyed, true);
}

{
  const stream = objects([1, 2, 3, 4]);
  const first = [];
  for await (const x of stream.iterator({ destroyOnReturn: false })) { first.push(x); break; }
  assert.deepStrictEqual(first, [1]);
  assert.deepStrictEqual(await drain(stream), [2, 3, 4]);
}

{
  const stream = objects([1, 2]);
  for await (const x of stream.iterator({ destroyOnReturn: false })) { void x; break; }
  assert.deepStrictEqual(await drain(stream), [2]);
}

{
  const stream = objects([1, 2, 3, 4, 5]);
  const seen = [];
  for await (const x of stream.iterator({ destroyOnReturn: false })) { seen.push(x); break; }
  for await (const x of stream.iterator({ destroyOnReturn: false })) { seen.push(x); break; }
  seen.push(...await drain(stream));
  assert.deepStrictEqual(seen, [1, 2, 3, 4, 5]);
}

{
  async function* source() { for (let i = 0; i < 6; i++) { await null; yield i; } }
  const stream = Readable.from(source());
  const first = [];
  for await (const x of stream.iterator({ destroyOnReturn: false })) { first.push(x); if (first.length === 2) break; }
  assert.deepStrictEqual(first, [0, 1]);
  assert.deepStrictEqual(await drain(stream), [2, 3, 4, 5]);
}

{
  const stream = objects([1, 2, 3]);
  try { for await (const x of stream.iterator({ destroyOnReturn: false })) { void x; throw new Error('body'); } } catch {}
  assert.strictEqual(stream.destroyed, false);
}

{
  const stream = objects([1, 2]);
  const seen = [];
  stream.on('data', (x) => seen.push(x));
  await stream.iterator({ destroyOnReturn: false }).return();
  await new Promise((resolve) => setTimeout(resolve, 20));
  assert.deepStrictEqual(seen, [1, 2]);
}

{
  for (const options of [null, [], 'x']) assert.throws(() => objects([1]).iterator(options), { code: 'ERR_INVALID_ARG_TYPE' });
  for (const flag of [true, 0, undefined]) {
    const stream = objects([1, 2]);
    for await (const x of stream.iterator({ destroyOnReturn: flag })) { void x; break; }
    assert.strictEqual(stream.destroyed, true);
  }
}

{
  const paused = objects([1, 2, 3]);
  paused.pause();
  assert.deepStrictEqual(await drain(paused), [1, 2, 3]);

  const bytes = new PassThrough();
  bytes.pause();
  bytes.end('xy');
  assert.strictEqual((await drain(bytes)).join(''), 'xy');
}

{
  const pending = new Readable({ objectMode: true, read() {} });
  const it = pending[Symbol.asyncIterator]();
  const first = it.next();
  const second = it.next();
  pending.push('a');
  pending.push('b');
  assert.deepStrictEqual([(await first).value, (await second).value], ['a', 'b']);

  const returning = new Readable({ objectMode: true, read() {} });
  const queued = returning.iterator({ destroyOnReturn: false });
  const next = queued.next();
  const closed = queued.return(7);
  const after = queued.next();
  returning.push('a');
  assert.deepStrictEqual(await next, { value: 'a', done: false });
  assert.deepStrictEqual(await closed, { value: 7, done: true });
  assert.deepStrictEqual(await after, { value: undefined, done: true });
}

{
  const failing = new Readable({ objectMode: true, read() {} });
  failing.push(1);
  setTimeout(() => failing.destroy(new RangeError('boom')), 1);
  const seen = [];
  await assert.rejects(async () => { for await (const x of failing) seen.push(x); }, RangeError);
  assert.deepStrictEqual(seen, [1]);

  const closing = new Readable({ objectMode: true, read() {} });
  closing.push(1);
  setTimeout(() => closing.destroy(), 1);
  await assert.rejects(async () => { for await (const x of closing) void x; }, { code: 'ERR_STREAM_PREMATURE_CLOSE' });
}

{
  const ended = objects([1, 2]);
  await drain(ended);
  assert.strictEqual(ended.destroyed, true);

  const kept = objects([1, 2], { autoDestroy: false });
  for await (const x of kept.iterator({ destroyOnReturn: false })) void x;
  assert.strictEqual(kept.destroyed, false);

  const manual = objects([1, 2], { autoDestroy: false });
  await drain(manual);
  assert.strictEqual(manual.destroyed, false);
}

{
  const stream = objects([1, 2, 3]);
  for await (const x of stream.iterator({ destroyOnReturn: false })) { void x; break; }
  assert.deepStrictEqual([stream.listenerCount('readable'), stream.listenerCount('data'), stream.listenerCount('end')], [0, 0, 0]);
}

{
  const items = [1, 2, 3];
  let it, nested;
  const stream = new Readable({ objectMode: true, read() { if (!nested && it) nested = it.next(); this.push(items.length ? items.shift() : null); } });
  it = stream[Symbol.asyncIterator]();
  const seen = [(await it.next()).value, (await nested).value];
  for (let r = await it.next(); !r.done; r = await it.next()) seen.push(r.value);
  assert.deepStrictEqual(seen, [1, 2, 3]);
}

{
  const payload = Buffer.alloc(256 * 1024, 'a');
  const gunzip = Readable.from([zlib.gzipSync(payload)]).pipe(zlib.createGunzip());
  let chunks = 0, bytes = 0;
  for await (const chunk of gunzip) { chunks++; bytes += chunk.length; }
  assert.strictEqual(chunks, 16);
  assert.strictEqual(bytes, payload.length);

  const writes = new PassThrough();
  writes.write('a');
  writes.write('b');
  writes.end('c');
  assert.deepStrictEqual((await drain(writes)).map(String), ['a', 'b', 'c']);

  const small = new PassThrough({ highWaterMark: 4 });
  small.end(Buffer.alloc(64));
  await drain(small);
  assert.strictEqual(small.readableHighWaterMark, 4);
}

console.log('ok');
