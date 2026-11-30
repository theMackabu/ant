const assert = require('node:assert');
const { execFileSync } = require('node:child_process');
const { Worker, isMainThread, parentPort } = require('node:worker_threads');

if (!isMainThread) {
  parentPort.postMessage(process.execArgv);
} else if (process.argv[2] === 'child') {
  const run = options => new Promise((resolve, reject) => {
    const worker = new Worker(__filename, options);
    worker.once('message', resolve);
    worker.once('error', reject);
  });

  (async () => {
    assert.deepStrictEqual(await run(), ['--jitless']);
    assert.deepStrictEqual(await run({ argv: ['a'] }), ['--jitless']);
    assert.deepStrictEqual(await run({ execArgv: [] }), []);
    assert.deepStrictEqual(await run({ execArgv: ['--no-warnings'] }), ['--no-warnings']);
    assert.deepStrictEqual(process.execArgv, ['--jitless']);
    console.log('PASS');
  })();
} else {
  const out = execFileSync(process.execPath, ['--jitless', __filename, 'child'], { encoding: 'utf8' });
  assert.strictEqual(out.trim(), 'PASS');
  console.log('PASS');
}
