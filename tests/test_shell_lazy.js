import assert from 'node:assert';
import { spawnSync } from 'node:child_process';
import { $ } from 'ant:shell';
import { builtins, lookupBuiltin } from 'ant:internal/shell/builtins';

const probe = spawnSync(process.execPath, ['-e', 'import { $ } from "ant:shell"; console.log($.escape("ok"))'], {
  encoding: 'utf8',
  env: { ...process.env, ANT_DEBUG: 'dump/compile:trace' }
});
assert.strictEqual(probe.status, 0, probe.stderr);
assert.strictEqual(probe.stdout.trim(), 'ok');
const modules = probe.stderr.match(/\[compile\] start kind=program mode=2\b/g) ?? [];
assert.strictEqual(modules.length, 2, 'only the entry script and shell API should compile');

const names = Object.keys(builtins).sort();
const loaded = name => typeof builtins[name].run === 'function';

assert.strictEqual($.escape('a b'), '"a b"');
assert.deepStrictEqual($.braces('v{1..3}'), ['v1', 'v2', 'v3']);
assert.throws(() => $`if`, SyntaxError);
assert.ok(!names.some(loaded));

const help = await $`help`.text();
assert.deepStrictEqual(help.trim().split('\n').pop().split(' '), names);
assert.ok(loaded('help'));
assert.ok(!loaded('echo'));
assert.ok(!loaded('read'));

const [first, second] = await Promise.all([$`echo first`.text(), $`printf second`.text()]);
assert.strictEqual(first, 'first\n');
assert.strictEqual(second, 'second');
assert.ok(loaded('echo'));
assert.ok(!loaded('read'));
assert.strictEqual(await $`printf hello | { read value; echo "$value"; }`.text(), 'hello\n');
assert.ok(loaded('read'));

for (const name of names) assert.strictEqual(typeof lookupBuiltin(name).run, 'function', name);
assert.deepStrictEqual(Object.keys(builtins).sort(), names);
assert.strictEqual(builtins[':'].special, true);
assert.strictEqual(builtins.true.special, false);
assert.strictEqual(builtins['.'], builtins.source);
assert.strictEqual(builtins.read.stdin, true);

console.log('ant:shell lazy initialization passed');
