const assert = require('node:assert');
const { spawnSync } = require('node:child_process');

const leak = 'const keep = []; for (;;) keep.push({ a: keep.length, b: [1, 2, 3], c: "x".repeat(100) + keep.length })';
const churn = 'let n = 0; for (let i = 0; i < 2e6; i++) n += [i, { i }, "s" + i].length; console.log(n)';
const caught = 'const keep = []; try { for (;;) keep.push([keep.length]) } catch { console.log("caught") }';

function run(flags, source) {
  return spawnSync(process.execPath, [...flags, '-e', source], { encoding: 'utf8' });
}

const leaked = run(['--max-old-space-size=64'], leak);
assert.notStrictEqual(leaked.status, 0);
assert.match(leaked.stderr, /heap limit of 64 MiB/);
assert.match(leaked.stderr, /JavaScript heap out of memory/);

const spaced = run(['--max-old-space-size', '64'], leak);
assert.notStrictEqual(spaced.status, 0);
assert.match(spaced.stderr, /JavaScript heap out of memory/);

const uncatchable = run(['--max-old-space-size=64'], caught);
assert.notStrictEqual(uncatchable.status, 0);
assert.doesNotMatch(uncatchable.stdout, /caught/);

const churned = run(['--max-old-space-size=64'], churn);
assert.strictEqual(churned.status, 0, churned.stderr);
assert.strictEqual(churned.stdout.trim(), '6000000');

const limit = run(['--max-old-space-size=64'], 'console.log(require("node:v8").getHeapStatistics().heap_size_limit)');
assert.strictEqual(limit.stdout.trim(), String(64 * 1024 * 1024));

console.log('ok');
