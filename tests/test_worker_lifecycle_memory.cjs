const assert = require('node:assert');
const { Worker } = require('node:worker_threads');

const echo = `
  const { parentPort } = require('node:worker_threads');
  const vm = require('node:vm');
  parentPort.on('message', n => parentPort.postMessage(vm.runInNewContext('n * 2', { n })));
`;

async function cycle() {
  const worker = new Worker(echo, { eval: true });
  for (let i = 0; i < 4; i++) {
    const reply = await new Promise(resolve => { worker.once('message', resolve); worker.postMessage(i); });
    assert.strictEqual(reply, i * 2);
  }
  await worker.terminate();
}

(async () => {
  for (let i = 0; i < 700; i++) await cycle();
  const before = process.memoryUsage().rss;
  for (let i = 0; i < 700; i++) await cycle();
  const perCycle = (process.memoryUsage().rss - before) / 700 / 1024;

  assert.ok(perCycle < 16, `each worker lifecycle kept ${perCycle.toFixed(1)} KB`);
  console.log('worker lifecycles release their memory');
})();
