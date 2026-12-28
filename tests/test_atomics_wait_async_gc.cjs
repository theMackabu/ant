const assert = require('node:assert');

const cells = new Int32Array(new SharedArrayBuffer(256));
const settled = [];

function wait(index, timeout) {
  const result = Atomics.waitAsync(cells, index, 0, timeout);
  assert.strictEqual(result.async, true);
  result.value.then((value) => settled.push(`${index}:${value}`));
}

function churn() {
  let kept = null;
  for (let i = 0; i < 200000; i++) kept = { i, kept: i % 50 ? kept : null, text: 'n' + i };
  return kept.i;
}

for (let i = 0; i < 32; i++) wait(i, i % 2 ? 60000 : undefined);
for (let i = 32; i < 48; i++) wait(i, 1);
churn();
for (let i = 0; i < 32; i++) assert.strictEqual(Atomics.notify(cells, i), 1);
churn();
if (globalThis.Ant?.gc) Ant.gc();

const started = Date.now();
(function poll() {
  if (settled.length < 48 && Date.now() - started < 5000) {
    churn();
    setTimeout(poll, 1);
    return;
  }
  const expected = Array.from({ length: 48 }, (_, i) => `${i}:${i < 32 ? 'ok' : 'timed-out'}`);
  assert.deepStrictEqual([...settled].sort(), expected.sort());
  console.log('ok');
})();
