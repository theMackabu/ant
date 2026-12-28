import assert from 'node:assert';
import { execFile } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { graphs } from './fixtures/esm-cycles.mjs';

const helpers = `
function log(...values) { console.log(values.join(' ')); }
function t(read) {
  try { return read(); }
  catch (error) { return error.name + ': ' + (error instanceof ReferenceError ? 'TDZ' : error.message); }
}
`;

const run = (command, args, cwd) => new Promise((resolve) => {
  execFile(command, args, { cwd, encoding: 'utf8', timeout: 60000 }, (error, stdout, stderr) => {
    resolve(error ? `${stdout}${stderr}` : stdout.trimEnd());
  });
});

const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'ant-esm-cycles-'));
const problems = [];

async function check(name, { files, expected, dynamicOnly }) {
  const cwd = path.join(dir, name);
  fs.mkdirSync(cwd);
  for (const [file, source] of Object.entries(files)) {
    const text = source.trim().replace(/^ {8}/gm, '');
    fs.writeFileSync(path.join(cwd, file), file.endsWith('.mjs') ? `${text}\n${helpers}` : text);
  }
  fs.writeFileSync(path.join(cwd, 'dynamic.mjs'), "import('./main.mjs').catch((error) => console.log('failed', error.message));\n");

  for (const entry of dynamicOnly ? ['dynamic.mjs'] : ['main.mjs', 'dynamic.mjs']) {
    const actual = await run(process.execPath, [entry], cwd);
    if (actual !== expected.join('\n')) problems.push(`${name}, ${entry}:\n${actual}\ninstead of\n${expected.join('\n')}`);
  }
}

try {
  const names = Object.keys(graphs);
  await Promise.all(Array.from({ length: 6 }, async () => {
    while (names.length) {
      const name = names.shift();
      await check(name, graphs[name]);
    }
  }));
} finally {
  fs.rmSync(dir, { recursive: true, force: true });
}
assert.deepStrictEqual(problems, []);
console.log(`ok ${Object.keys(graphs).length} graphs`);
