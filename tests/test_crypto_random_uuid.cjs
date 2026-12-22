const assert = require('node:assert/strict');
const crypto = require('node:crypto');
const { Worker } = require('node:worker_threads');

const pattern = /^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$/;
const seen = new Set();
for (let i = 0; i < 20000; i++) {
  const uuid = i % 50 ? crypto.randomUUID() : crypto.randomUUID({ disableEntropyCache: true });
  assert.match(uuid, pattern);
  seen.add(uuid);
}
assert.equal(seen.size, 20000);

let reads = 0;
assert.match(crypto.randomUUID({ get disableEntropyCache() { reads++; return true; } }), pattern);
assert.equal(reads > 0, true);

const failing = { get disableEntropyCache() { throw new RangeError('getter'); } };
assert.throws(() => crypto.randomUUID(failing), { name: 'RangeError', message: 'getter' });
assert.match(crypto.randomUUID(), pattern);
assert.match(crypto.webcrypto.randomUUID(failing), pattern);

const source = `require('node:worker_threads').parentPort.postMessage(Array.from({ length: 300 }, () => require('node:crypto').randomUUID()))`;
Promise.all([1, 2, 3].map(() => new Promise(resolve => new Worker(source, { eval: true }).once('message', resolve)))).then(lists => {
  assert.equal(new Set(lists.flat()).size, 900);
  console.log('random uuid ok');
});
