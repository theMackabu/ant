const assert = require('node:assert');
const { spawnSync } = require('node:child_process');

const input = Buffer.alloc(3 * 1024 * 1024 + 17);
for (let i = 0; i < input.length; i++) input[i] = i % 251;

const echoed = spawnSync('cat', [], { input, maxBuffer: 64 * 1024 * 1024 });
assert.strictEqual(echoed.status, 0);
assert.ok(Buffer.isBuffer(echoed.stdout));
assert.ok(echoed.stdout.equals(input));
assert.strictEqual(echoed.stderr.length, 0);

const both = spawnSync('sh', ['-c', 'head -c 300000 /dev/zero; head -c 200000 /dev/zero >&2']);
assert.strictEqual(both.status, 0);
assert.strictEqual(both.stdout.length, 300000);
assert.strictEqual(both.stderr.length, 200000);
assert.strictEqual(both.output[1], both.stdout);

const text = spawnSync('sh', ['-c', 'head -c 100000 /dev/zero | tr "\\0" a'], { encoding: 'utf8' });
assert.strictEqual(text.stdout, 'a'.repeat(100000));

const empty = spawnSync('true');
assert.strictEqual(empty.status, 0);
assert.strictEqual(empty.stdout.length, 0);

const over = spawnSync('head', ['-c', '5000000', '/dev/zero'], { maxBuffer: 1000 });
assert.strictEqual(over.error.code, 'ENOBUFS');
assert.strictEqual(over.signal, 'SIGTERM');

const exact = spawnSync('head', ['-c', '1000', '/dev/zero'], { maxBuffer: 1000 });
assert.strictEqual(exact.error, undefined);
assert.strictEqual(exact.stdout.length, 1000);

const started = Date.now();
const slow = spawnSync('sleep', ['5'], { timeout: 100, killSignal: 'SIGKILL' });
assert.strictEqual(slow.error.code, 'ETIMEDOUT');
assert.strictEqual(slow.signal, 'SIGKILL');
assert.ok(Date.now() - started < 3000);

const missing = spawnSync('/nonexistent/ant-test-binary');
assert.strictEqual(missing.error.code, 'ENOENT');

const badCwd = spawnSync('true', [], { cwd: '/nonexistent-ant-test-dir' });
assert.strictEqual(badCwd.error.code, 'ENOENT');

console.log('PASS');
