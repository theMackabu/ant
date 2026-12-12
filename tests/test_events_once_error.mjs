import assert from 'node:assert';
import { once, EventEmitter } from 'node:events';

const counts = emitter => [emitter.listenerCount('ready'), emitter.listenerCount('error')];

{
  const emitter = new EventEmitter();
  const pending = once(emitter, 'ready');
  assert.deepStrictEqual(counts(emitter), [1, 1]);
  emitter.emit('error', new Error('failed'));
  assert.deepStrictEqual(counts(emitter), [0, 0]);
  await assert.rejects(pending, /failed/);
}

{
  const emitter = new EventEmitter();
  const pending = once(emitter, 'ready');
  emitter.emit('ready', 1, 2);
  assert.deepStrictEqual(counts(emitter), [0, 0]);
  assert.deepStrictEqual(await pending, [1, 2]);
  assert.throws(() => emitter.emit('error', new Error('later')), /later/);
}

{
  const emitter = new EventEmitter();
  const pending = once(emitter, 'error');
  assert.strictEqual(emitter.listenerCount('error'), 1);
  emitter.emit('error', new Error('as value'));
  const [value] = await pending;
  assert.strictEqual(value.message, 'as value');
}

{
  const emitter = new EventEmitter();
  const controller = new AbortController();
  const pending = once(emitter, 'ready', { signal: controller.signal });
  controller.abort();
  assert.deepStrictEqual(counts(emitter), [0, 0]);
  await assert.rejects(pending, { name: 'AbortError' });
}

{
  const emitter = new EventEmitter();
  let observed = 0;
  emitter.on('error', () => observed++);
  const pending = once(emitter, 'ready');
  emitter.emit('error', new Error('both'));
  await assert.rejects(pending, /both/);
  assert.strictEqual(observed, 1);
  assert.deepStrictEqual(counts(emitter), [0, 1]);
}

console.log('events.once error handling ok');
