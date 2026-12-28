const assert = require('node:assert');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');

const runtime = path.join(path.dirname(path.resolve(process.execPath)), 'ant-runtime');
if (process.platform === 'win32' || !fs.existsSync(runtime)) {
  console.log('skip on Windows and without the ant-runtime build target');
  process.exit(0);
}

const dir = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'ant-self-start-')));
const file = (name) => path.join(dir, name);
const app = file('app'), log = file('log');

const starts = {
  spawnSync: `cp.spawnSync(self, [__filename, 'child'])`,
  options: `cp.spawnSync(self, ['--jitless', '--preload', ${JSON.stringify(file('empty.cjs'))}, __filename, 'child', '-e'])`,
  other: `cp.spawnSync(self, [other, 'a', '--b'])`,
  replacedEnv: `cp.spawnSync(self, [__filename, 'child'], { env: {} })`,
  shell: `cp.execSync('"' + self + '" "' + __filename + '" child')`,
  detached: `cp.spawn(self, [__filename, 'child'], { detached: true, stdio: 'ignore' }).unref()`,
  fork: `cp.fork(other, ['a', '--b'], { execArgv: ['--jitless'] })`,
  execve: `process.execve(self, [self, __filename, 'child'])`,
};
const repeats = {
  plain: `cp.spawnSync(self, ['again'])`,
  evaluate: `cp.spawnSync(self, ['-e', 'console.log(1)'])`,
  replacedEnv: `cp.spawnSync(self, ['again'], { env: {} })`,
  shell: `cp.spawnSync('"' + self + '" again', { shell: true })`,
  detached: `cp.spawn(self, ['again'], { detached: true, stdio: 'ignore', env: {} }).unref()`,
  throughFork: `cp.fork(other, ['self'])`,
  execve: `process.execve(self, [self, 'again'])`,
};

const main = `
const fs = require('node:fs'), path = require('node:path'), cp = require('node:child_process');
const log = ${JSON.stringify(log)}, self = process.execPath, other = path.join(__dirname, 'other.cjs');
fs.appendFileSync(log, 'main ' + process.argv.slice(2) + (Object.keys(process.env).some((name) => name.startsWith('ANT_INTERNAL')) ? ' visible' : '') + '\\n');
if (fs.readFileSync(log, 'utf8').split('\\n').length > 40) process.exit(99);
if (process.argv[2] !== 'child') switch (fs.readFileSync(${JSON.stringify(file('case'))}, 'utf8')) {
${Object.entries({ starts, repeats }).flatMap(([group, cases]) => Object.entries(cases).map(([name, code]) => `case '${group} ${name}': ${code}; break;`)).join('\n')}
case 'marker': fs.appendFileSync(log, cp.execFileSync('/usr/bin/env', { env: {} }));
}
if (process.argv[2] === 'never') require('./other.cjs');
`;
const other = `
require('node:fs').appendFileSync(${JSON.stringify(log)}, 'other ' + process.argv.slice(2) + '\\n');
if (process.argv[2] === 'self') require('node:child_process').spawnSync(process.execPath, ['again']);
`;

function run(name, command, args = [], env = {}) {
  fs.writeFileSync(file('case'), name);
  fs.writeFileSync(log, '');
  const { status, stderr } = spawnSync(command, args, { encoding: 'utf8', timeout: 30000, env: { ...process.env, ...env } });
  const read = () => fs.readFileSync(log, 'utf8').trim().split('\n');
  let lines = read();
  for (let quiet = 0; quiet < (name.endsWith('detached') ? 10 : 1); quiet++) {
    Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0, 50);
    if (read().length !== lines.length) quiet = 0;
    lines = read();
  }
  return { lines, status, stderr };
}

try {
  for (const [name, source] of Object.entries({ main, other, empty: '' })) fs.writeFileSync(file(`${name}.cjs`), source);
  const built = spawnSync(process.execPath, ['compile', '--runtime', runtime, '-o', app, file('main.cjs')], { encoding: 'utf8' });
  assert.strictEqual(built.status, 0, built.stderr);

  for (const name of Object.keys(starts)) {
    const { lines, status } = run(`starts ${name}`, app);
    assert.deepStrictEqual({ lines, status }, { lines: run(`starts ${name}`, process.execPath, [file('main.cjs')]).lines, status: 0 }, name);
    assert.strictEqual(lines.length, 2, name);
  }
  for (const name of Object.keys(repeats)) {
    const { lines } = run(`repeats ${name}`, app);
    assert.strictEqual(lines.filter((line) => line.startsWith('main')).length, 3, `${name}: ${lines}`);
    assert.ok(!lines.join().includes('visible'), name);
  }

  const [, marker] = run('marker', app).lines, now = Math.floor(Date.now() / 1000);
  const [, program] = marker.match(/^ANT_INTERNAL_STARTS=(\w+)\.1\.\d+$/);
  const start = (value) => run('nothing', app, [], { ANT_INTERNAL_STARTS: value });
  assert.strictEqual(start(`${program}.3.${now - 20}`).status, 0);
  assert.strictEqual(start(`other.3.${now}`).status, 0);
  const refused = start(`${program}.3.${now}`);
  assert.strictEqual(refused.status, 1);
  assert.match(refused.stderr, /was stopped because it keeps starting itself/);
  console.log('ok');
} finally {
  fs.rmSync(dir, { recursive: true, force: true });
}
