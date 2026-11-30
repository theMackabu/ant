const assert = require('node:assert');
const { execFileSync } = require('node:child_process');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');

const expr = 'JSON.stringify(process.execArgv)';
const source = `console.log(${expr})`;
const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'exec-argv-'));
const script = path.join(dir, 'probe.cjs');
fs.writeFileSync(script, source);

const run = args => JSON.parse(execFileSync(process.execPath, args, { encoding: 'utf8' }).trim());

try {
  assert.deepStrictEqual(run([script]), []);
  assert.deepStrictEqual(run([script, 'a', '--jitless', '-e', 'x']), []);
  assert.deepStrictEqual(run(['--jitless', script, 'a']), ['--jitless']);
  assert.deepStrictEqual(run(['-e', source]), ['-e', source]);
  assert.deepStrictEqual(run(['-e', source, 'a', '-b']), ['-e', source]);
  assert.deepStrictEqual(run(['--eval', source, 'a']), ['--eval', source]);
  assert.deepStrictEqual(run(['-p', expr, 'a']), ['-p', expr]);
  assert.deepStrictEqual(run(['--jitless', '-e', source, '--', 'a']), ['--jitless', '-e', source]);
  assert.deepStrictEqual(run(['-r', script, '-e', '0', 'a']), ['-r', script, '-e', '0']);
  console.log('PASS');
} finally {
  fs.rmSync(dir, { recursive: true, force: true });
}
