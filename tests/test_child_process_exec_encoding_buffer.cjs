const assert = require('node:assert');
const { exec, execFile } = require('node:child_process');
const { promisify } = require('node:util');

const script = 'printf OUT; printf ERR >&2';

function run(fn, ...args) {
  return new Promise(resolve => fn(...args, (error, stdout, stderr) => resolve({ error, stdout, stderr })));
}

function assertBuffers(result, label) {
  assert.strictEqual(result.error, null, label);
  assert.ok(Buffer.isBuffer(result.stdout), `${label} stdout should be a Buffer`);
  assert.ok(Buffer.isBuffer(result.stderr), `${label} stderr should be a Buffer`);
  assert.strictEqual(result.stdout.toString(), 'OUT', label);
  assert.strictEqual(result.stderr.toString(), 'ERR', label);
}

const watchdog = setTimeout(() => {
  console.log('FAIL: child processes never completed');
  process.exit(1);
}, 15000);

(async () => {
  assertBuffers(await run(exec, script, { encoding: 'buffer' }), 'exec buffer');
  assertBuffers(await run(execFile, '/bin/sh', ['-c', script], { encoding: 'buffer' }), 'execFile buffer');
  assertBuffers(await run(execFile, '/bin/sh', ['-c', script], { encoding: null }), 'execFile null');

  const text = await run(exec, script);
  assert.strictEqual(text.stdout, 'OUT');
  assert.strictEqual(text.stderr, 'ERR');

  const fileText = await run(execFile, '/bin/sh', ['-c', script], { encoding: 'utf8' });
  assert.strictEqual(fileText.stdout, 'OUT');
  assert.strictEqual(fileText.stderr, 'ERR');

  const hex = await run(exec, script, { encoding: 'hex' });
  assert.strictEqual(hex.stdout, '4f5554');
  assert.strictEqual(hex.stderr, '455252');

  const promised = await promisify(execFile)('/bin/sh', ['-c', script], { encoding: 'buffer' });
  assert.ok(Buffer.isBuffer(promised.stdout));
  assert.strictEqual(promised.stdout.toString(), 'OUT');

  const failed = await run(exec, 'printf ERR >&2; exit 3', { encoding: 'buffer' });
  assert.strictEqual(failed.error.code, 3);
  assert.ok(Buffer.isBuffer(failed.stderr));
  assert.ok(failed.error.message.includes('ERR'));

  clearTimeout(watchdog);
  console.log('PASS');
})().catch(error => {
  console.log('FAIL:', error && error.message);
  process.exit(1);
});
