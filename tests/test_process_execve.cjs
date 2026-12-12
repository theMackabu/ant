const assert = require('node:assert');
const { spawnSync } = require('node:child_process');

if (process.platform === 'win32') {
  assert.strictEqual(process.execve, undefined);
  console.log('ok');
  return;
}

if (process.argv[2] === 'replaced') {
  console.log(JSON.stringify({ argv: process.argv.slice(2), env: process.env.EXECVE_MARK, pid: process.pid }));
  return;
}

if (process.argv[2] === 'exec') {
  process.on('exit', () => console.log('exit event must not fire'));
  process.stdout.write(`${process.pid}\n`);
  const env = process.argv[3] === 'custom' ? { ...process.env, EXECVE_MARK: 'custom' } : undefined;
  process.execve(process.execPath, [process.execPath, __filename, 'replaced', 'a b'], env);
  console.log('unreachable');
  return;
}

assert.strictEqual(typeof process.execve, 'function');

assert.throws(() => process.execve(1), { code: 'ERR_INVALID_ARG_TYPE' });
assert.throws(() => process.execve('/bin/sh', 'sh'), { code: 'ERR_INVALID_ARG_TYPE' });
assert.throws(() => process.execve('/bin/sh', ['sh', 1]), { code: 'ERR_INVALID_ARG_VALUE', message: /args\[1\]/ });
assert.throws(() => process.execve('/bin/sh', ['sh', 'a\0b']), { code: 'ERR_INVALID_ARG_VALUE', message: /args\[1\]/ });
assert.throws(() => process.execve('/bin/sh', ['sh'], 'env'), { code: 'ERR_INVALID_ARG_TYPE' });
assert.throws(() => process.execve('/bin/sh', ['sh'], { A: 1 }), { code: 'ERR_INVALID_ARG_VALUE' });
assert.throws(() => process.execve('/bin/sh', ['sh'], { A: 'a\0b' }), { code: 'ERR_INVALID_ARG_VALUE' });

for (const mode of ['custom', 'inherit']) {
  const child = spawnSync(process.execPath, [__filename, 'exec', mode], {
    encoding: 'utf8',
    env: { ...process.env, EXECVE_MARK: 'inherited' },
  });
  assert.strictEqual(child.status, 0, child.stderr);
  const lines = child.stdout.trim().split('\n');
  assert.strictEqual(lines.length, 2, child.stdout);
  const replaced = JSON.parse(lines[1]);
  assert.strictEqual(replaced.pid, Number(lines[0]));
  assert.deepStrictEqual(replaced.argv, ['replaced', 'a b']);
  assert.strictEqual(replaced.env, mode === 'custom' ? 'custom' : 'inherited');
}

const missing = spawnSync(process.execPath, ['-e', `
  try { process.execve('/nonexistent/ant-execve', ['x']); }
  catch (err) { console.log(err.code, err.syscall, err.path, typeof err.errno); }
`], { encoding: 'utf8' });
assert.strictEqual(missing.stdout.trim(), 'ENOENT execve /nonexistent/ant-execve number');

console.log('ok');
