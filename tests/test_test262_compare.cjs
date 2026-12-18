const assert = require('node:assert');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');

const script = path.join(__dirname, '..', 'tools', 'test262', 'compare.mjs');
const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'ant-test262-compare-'));

function write(name, tests, revision = 'a'.repeat(40)) {
  const file = path.join(dir, name);
  fs.writeFileSync(file, JSON.stringify({
    test262: { revision },
    runner: { revision: 'b'.repeat(40) },
    summary: { all: { passed: 1, failed: 1, pass_percent: 50 } },
    tests
  }));
  return file;
}

function compare(results, previous) {
  const run = spawnSync(process.execPath, [script, results, previous], { encoding: 'utf8' });
  return { status: run.status, output: run.stdout };
}

const previous = write('previous.json', { a: 'PASS', b: 'PASS', c: 'FAIL x' });

try {
  const fixed = compare(write('fixed.json', { a: 'PASS', b: 'PASS', c: 'PASS' }), previous);
  assert.strictEqual(fixed.status, 0);
  assert.match(fixed.output, /1 newly passing, 0 newly failing/);

  const regressed = compare(write('regressed.json', { a: 'PASS', b: 'FAIL boom', c: 'FAIL x' }), previous);
  assert.strictEqual(regressed.status, 1);
  assert.match(regressed.output, /`b`: FAIL boom/);

  const partial = compare(write('partial.json', { a: 'PASS' }), previous);
  assert.strictEqual(partial.status, 1);
  assert.match(partial.output, /`b`: did not run/);

  const otherSuite = compare(write('other.json', { a: 'PASS' }, 'c'.repeat(40)), previous);
  assert.strictEqual(otherSuite.status, 0);

  const first = compare(write('first.json', { a: 'FAIL' }), path.join(dir, 'missing.json'));
  assert.strictEqual(first.status, 0);
  assert.match(first.output, /No previous run/);
} finally {
  fs.rmSync(dir, { recursive: true, force: true });
}

console.log('test262 compare test passed');
