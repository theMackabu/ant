const assert = require('node:assert');
const { spawnSync } = require('node:child_process');

const requireResult = spawnSync(process.execPath, [
  '-e',
  "console.log(typeof require('ant:shell'));",
], { encoding: 'utf8' });

if (requireResult.error) throw requireResult.error;

assert.equal(requireResult.status, 0, requireResult.stderr);
assert.equal(requireResult.stdout.trim(), 'object');

function run(args, input) {
  const result = spawnSync(process.execPath, args, { input, encoding: 'utf8' });
  if (result.error) throw result.error;
  return result;
}

const detected = [
  [['-e', "import { spawnSync } from 'node:child_process'; console.log(typeof spawnSync);"], undefined, 'function'],
  [['-e', "let x = 1; export { x }; console.log('ran');"], undefined, 'ran'],
  [['-e', 'const v = await Promise.resolve(7); console.log(v);'], undefined, '7'],
  [['-e', 'console.log(typeof require, typeof import.meta);'], undefined, 'undefined object'],
  [['-'], "export const z = 1; console.log('ran');", 'ran'],
  [[], "import fs from 'node:fs'; console.log(typeof fs.readFileSync);", 'function'],
];

for (const [args, input, expected] of detected) {
  const result = run(args, input);
  assert.equal(result.status, 0, result.stderr);
  assert.equal(result.stdout.trim(), expected);
}

const scriptResult = run(['-e', 'console.log(typeof require, typeof module, __filename);']);
assert.equal(scriptResult.status, 0, scriptResult.stderr);
assert.equal(scriptResult.stdout.trim(), 'function object [eval]');

for (const args of [['--input-type=commonjs', '-e', 'export const a = 1;'], ['-e', 'let x = ; export {};']]) {
  const result = run(args);
  assert.notEqual(result.status, 0);
  assert.match(result.stderr, /SyntaxError/);
}

const moduleResult = spawnSync(process.execPath, [
  '--input-type=module',
  '-e',
  "import { spawnSync } from 'node:child_process'; console.log(typeof spawnSync);",
], { encoding: 'utf8' });

if (moduleResult.error) throw moduleResult.error;

assert.equal(moduleResult.status, 0, moduleResult.stderr);
assert.equal(moduleResult.stdout.trim(), 'function');

const exportResult = spawnSync(process.execPath, [
  '--input-type=module',
  '-e',
  "export const value = 42; console.log('export-ok');",
], { encoding: 'utf8' });

if (exportResult.error) throw exportResult.error;

assert.equal(exportResult.status, 0, exportResult.stderr);
assert.equal(exportResult.stdout.trim(), 'export-ok');

console.log('cli eval type module');
