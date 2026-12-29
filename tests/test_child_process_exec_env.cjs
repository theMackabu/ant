const assert = require('node:assert');
const { exec } = require('node:child_process');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { Worker, isMainThread, parentPort } = require('node:worker_threads');

if (process.platform === 'win32') {
  console.log('skip on Windows');
  process.exit(0);
}

const show = 'echo "[$EXEC_ENV_A][$EXEC_ENV_B]"';
const run = (...options) => new Promise((resolve, reject) => {
  exec(show, ...options, (error, stdout) => (error ? reject(error) : resolve(stdout.trim())));
});

async function main() {
  process.env.EXEC_ENV_A = 'parent';
  assert.strictEqual(await run(), '[parent][]');
  assert.strictEqual(await run({}), '[parent][]');
  assert.strictEqual(await run({ env: undefined }), '[parent][]');
  assert.strictEqual(await run({ env: { EXEC_ENV_B: 'b' } }), '[][b]');
  assert.strictEqual(await run({ env: { ...process.env, EXEC_ENV_B: 2 } }), '[parent][2]');
  assert.strictEqual(await run({ env: {} }), '[][]');

  const ran = path.join(os.tmpdir(), `ant-exec-env-${process.pid}`);
  for (const options of [{ get env() { throw new RangeError('env'); } }, { env: { get A() { throw new RangeError('value'); } } }])
    assert.throws(() => exec(`echo ran > "${ran}"`, options, () => {}), RangeError);
  await run();
  assert.strictEqual(fs.existsSync(ran), false);

  const worker = new Worker(__filename, { env: { EXEC_ENV_B: 'worker' } });
  const [plain, changed] = await new Promise((resolve, reject) => worker.on('message', resolve).on('error', reject));
  assert.strictEqual(plain, '[][worker]');
  assert.strictEqual(changed, '[own][]');
  console.log('ok');
}

if (isMainThread) main();
else Promise.all([run(), run({ env: { EXEC_ENV_A: 'own' } })]).then((results) => parentPort.postMessage(results));
