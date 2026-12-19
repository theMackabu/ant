const assert = require('node:assert');
const { exec, execFile } = require('node:child_process');

const size = 4 * 1024 * 1024;
const script = `head -c ${size} /dev/zero; head -c 70000 /dev/zero >&2`;
const options = { maxBuffer: 64 * 1024 * 1024 };

function run(fn, ...args) {
  return new Promise(resolve => fn(...args, (error, stdout, stderr) => resolve({ error, stdout, stderr })));
}

const watchdog = setTimeout(() => {
  console.log('FAIL: large child output never completed');
  process.exit(1);
}, 30000);

(async () => {
  const text = await run(execFile, '/bin/sh', ['-c', script], options);
  assert.strictEqual(text.error, null);
  assert.strictEqual(text.stdout.length, size);
  assert.strictEqual(text.stderr.length, 70000);

  const bytes = await run(execFile, '/bin/sh', ['-c', script], { ...options, encoding: 'buffer' });
  assert.strictEqual(bytes.error, null);
  assert.strictEqual(bytes.stdout.length, size);
  assert.strictEqual(bytes.stderr.length, 70000);
  assert.ok(bytes.stdout.every(byte => byte === 0));

  const shell = await run(exec, script, options);
  assert.strictEqual(shell.error, null);
  assert.strictEqual(shell.stdout.length, size);

  let seen = 0;
  const listened = await new Promise(resolve => {
    const child = execFile('/bin/sh', ['-c', script], options, (error, stdout) => resolve({ error, stdout }));
    child.stdout.on('data', chunk => { seen += chunk.length; });
  });
  assert.strictEqual(listened.error, null);
  assert.strictEqual(listened.stdout.length, size);
  assert.strictEqual(seen, size);

  clearTimeout(watchdog);
  console.log('PASS');
})().catch(error => {
  console.log('FAIL:', error && error.message);
  process.exit(1);
});
