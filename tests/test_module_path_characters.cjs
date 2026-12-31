const assert = require('node:assert');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { spawnSync } = require('node:child_process');
const { pathToFileURL } = require('node:url');

const root = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'ant-path-characters-')));
process.on('exit', () => fs.rmSync(root, { recursive: true, force: true }));

for (const name of ['a#b', 'a?b', 'a%b', 'a%23b', '[id]', '~x', 'a b', 'a&b=c+d', 'ü', '(group)']) {
  const folder = path.join(root, name);
  fs.mkdirSync(folder);
  fs.writeFileSync(path.join(folder, 'main.mjs'), `
    import { Worker } from 'node:worker_threads';
    import value from './value.cjs';
    console.log(JSON.stringify([import.meta.url, import.meta.filename, import.meta.resolve('./value.cjs'), value]));
    new Worker(new URL('./worker.mjs', import.meta.url));
  `);
  fs.writeFileSync(path.join(folder, 'value.cjs'), 'module.exports = __filename;');
  fs.writeFileSync(path.join(folder, 'worker.mjs'), 'console.log(JSON.stringify(import.meta.url));');

  const { stdout, stderr } = spawnSync(process.execPath, [path.join(folder, 'main.mjs')], { encoding: 'utf8' });
  const lines = stdout.trim().split('\n').filter(Boolean).map((line) => JSON.parse(line));
  const file = (base) => path.join(folder, base);
  assert.deepStrictEqual(lines, [
    [pathToFileURL(file('main.mjs')).href, file('main.mjs'), pathToFileURL(file('value.cjs')).href, file('value.cjs')],
    pathToFileURL(file('worker.mjs')).href,
  ], `${name}: ${stderr}`);
}

console.log('ok');
