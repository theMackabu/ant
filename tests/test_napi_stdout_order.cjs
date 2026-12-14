const assert = require('node:assert');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const path = require('node:path');
const os = require('node:os');

if (process.platform === 'win32') {
  console.log('skip: native addon fixture requires a Unix compiler');
  process.exit(0);
}

function child(addon) {
  const binding = require(addon);
  binding.printLine();
  fs.writeSync(1, 'script line\n');
  binding.printLine();
  setTimeout(() => {
    fs.writeSync(1, 'timer line\n');
  }, 10);
}

function run() {
  const directory = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'ant-napi-stdout-')));
  try {
    const addon = path.join(directory, 'binding.node');
    const source = path.join(__dirname, 'fixtures/napi-stdout/binding.c');
    const flags = process.platform === 'darwin' ? ['-bundle', '-undefined', 'dynamic_lookup'] : ['-shared', '-fPIC'];
    const build = spawnSync('cc', [...flags, source, '-o', addon], { encoding: 'utf8', timeout: 30000 });
    assert.strictEqual(build.status, 0, build.stderr);

    const result = spawnSync(process.execPath, [__filename, 'child', addon], { encoding: 'utf8', timeout: 30000 });
    assert.strictEqual(result.status, 0, result.stderr);
    assert.strictEqual(result.stdout, 'native line\nscript line\nnative line\ntimer line\n');
  } finally {
    fs.rmSync(directory, { recursive: true, force: true });
  }
  console.log('N-API stdout order ok');
}

if (process.argv[2] === 'child') child(process.argv[3]);
else run();
