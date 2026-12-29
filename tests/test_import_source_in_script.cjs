const assert = require('node:assert');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');

const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'ant-import-source-'));
const flags = process.execArgv.filter((flag) => flag === '--jitless');

function run(source, name = 'main.js') {
  const file = path.join(dir, name);
  fs.writeFileSync(file, source);
  const { stdout, stderr } = spawnSync(process.execPath, [...flags, file], { encoding: 'utf8' });
  return stdout.trim() || stderr.trim();
}

try {
  fs.writeFileSync(path.join(dir, 'other.mjs'), 'export default 1;');
  const kind = "console.log(typeof require, typeof module, this === module.exports, (function () { return this === undefined; })());";
  const script = 'function object true false';

  assert.strictEqual(run(kind), script);
  assert.strictEqual(run(`${kind}\nif (false) import.source('./other.mjs');`), script);
  assert.strictEqual(run(`if (false) import . source('./other.mjs');\n${kind}`), script);
  assert.strictEqual(run(`with ({ word: 'sloppy' }) console.log(word);\nif (false) import.source('./other.mjs');`), 'sloppy');
  assert.strictEqual(run(`exports.a = 1;\nimport.source('./other.mjs').catch((error) => console.log(error.code, exports.a));`), 'ERR_SOURCE_PHASE_NOT_DEFINED 1');
  assert.strictEqual(run("console.log(typeof require, typeof import.meta.url, this);"), 'undefined string undefined');
  assert.strictEqual(run("import.source('./other.mjs').catch(() => {});\nconsole.log(typeof require, typeof import.meta.url);"), 'undefined string');
  assert.match(run("console.log('ran'); import.unknown('./other.mjs');"), /SyntaxError/);
} finally {
  fs.rmSync(dir, { recursive: true, force: true });
}

console.log('ok');
