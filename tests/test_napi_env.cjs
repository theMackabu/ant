const assert = require('node:assert');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { pathToFileURL } = require('node:url');
const { isMainThread, workerData, Worker } = require('node:worker_threads');

const RELEASE = 0, POST = 1, MISUSE = 2;
const OBJECTS = 60000;

if (process.platform === 'win32') {
  console.log('skip: native addon fixture requires a Unix compiler');
  process.exit(0);
}

const counts = addon => addon.counts().split(' ').map(Number);
const churn = (addon, kind) => { for (let i = 0; i < OBJECTS; i++) addon.wrap({ i }, kind); };
const turn = () => new Promise(resolve => setImmediate(resolve));

async function check(directory) {
  const files = ['first', 'second', 'inGc'].map(name => path.join(directory, `${name}.node`));
  const [first, second, inGc] = files.map(file => require(file));
  const addons = [first, second, inGc];

  assert.deepStrictEqual(addons.map(addon => addon.name()), ['first', 'second', 'inGc']);
  assert.deepStrictEqual(addons.map(addon => addon.file()), files.map(file => pathToFileURL(file).href));

  first.fail();
  assert.strictEqual(second.lastError(), 0);

  churn(first, RELEASE);
  churn(second, RELEASE);
  assert.deepStrictEqual(counts(first), [0, 0, 0]);
  assert.deepStrictEqual(counts(second), [0, 0, 0]);

  churn(inGc, RELEASE);
  const early = counts(inGc)[0];
  assert.ok(early > OBJECTS / 2, `released during GC: ${early}`);

  churn(inGc, POST);
  assert.ok(counts(inGc)[0] > early);
  assert.strictEqual(counts(inGc)[1], 0);

  for (let i = 0; i < 3; i++) await turn();
  for (const addon of addons) assert.ok(counts(addon)[0] > OBJECTS / 2);
  for (const addon of addons) assert.strictEqual(counts(addon)[2], 0);
  assert.ok(counts(inGc)[1] > 0);
  assert.strictEqual(counts(first)[1], 0);
}

function build(directory, name, flags) {
  const source = path.join(__dirname, 'fixtures/napi-env/addon.c');
  const shared = process.platform === 'darwin' ? ['-bundle', '-undefined', 'dynamic_lookup'] : ['-shared', '-fPIC'];
  const output = path.join(directory, `${name}.node`);
  const result = spawnSync('cc', [...shared, `-DNAME="${name}"`, ...flags, source, '-o', output], { encoding: 'utf8', timeout: 30000 });
  assert.strictEqual(result.status, 0, result.stderr);
}

function run(mode, directory) {
  return spawnSync(process.execPath, [__filename, mode, directory], { encoding: 'utf8', timeout: 60000 });
}

function main() {
  const directory = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'ant-napi-env-')));
  try {
    build(directory, 'first', []);
    build(directory, 'second', []);
    build(directory, 'inGc', ['-DIN_GC']);

    for (const mode of ['check', 'worker']) {
      const result = run(mode, directory);
      assert.strictEqual(result.status, 0, result.stderr);
      assert.strictEqual(result.stdout, 'inGc done\nsecond done\nfirst done\n');
    }

    const misused = run('misuse', directory);
    assert.strictEqual(misused.signal, 'SIGABRT', misused.stderr);
    assert.match(misused.stderr, /Finalizer is calling a function that may affect GC state/);
  } finally {
    fs.rmSync(directory, { recursive: true, force: true });
  }
  console.log('N-API environments ok');
}

const [mode, directory] = isMainThread ? process.argv.slice(2) : ['check', workerData];
if (mode === 'check') check(directory).catch(error => { console.error(error); process.exit(1); });
else if (mode === 'worker') new Worker(__filename, { workerData: directory }).on('exit', code => { process.exitCode = code; });
else if (mode === 'misuse') churn(require(path.join(directory, 'inGc.node')), MISUSE);
else main();
