const assert = require('node:assert');
const events = require('node:events');

const { EventEmitter } = events;

(async () => {
  const timeout = setTimeout(() => {
    throw new Error('events.once prototype spoof timed out');
  }, 1000);

  try {
    const emitter = Object.create(EventEmitter.prototype);
    const ready = events.once(emitter, 'ready');
    emitter.emit('ready', 1, 2);
    assert.deepStrictEqual(await ready, [1, 2]);
    assert.strictEqual(emitter.listenerCount('ready'), 0);

    const target = Object.create(EventTarget.prototype);
    const fired = events.once(target, 'ready');
    target.dispatchEvent(new Event('ready'));
    const [event] = await fired;
    assert.strictEqual(event.type, 'ready');

    const seen = [];
    const duck = { addEventListener: (type, listener) => seen.push([type, typeof listener]) };
    events.once(duck, 'ready');
    assert.deepStrictEqual(seen, [['ready', 'function']]);

    await assert.rejects(events.once({}, 'ready'), TypeError);
  } finally {
    clearTimeout(timeout);
  }

  console.log('node-events-once-prototype-spoof:ok');
})().catch((err) => {
  setTimeout(() => {
    throw err;
  });
});
