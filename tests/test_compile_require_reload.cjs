const assert = require('node:assert');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');

const ant = path.resolve(process.execPath);
const runtime = path.join(path.dirname(ant), 'ant-runtime');
if (!fs.existsSync(runtime)) {
  console.log('skip without the ant-runtime build target');
  process.exit(0);
}

const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'ant-require-reload-'));
const run = (command, args) => {
  const result = spawnSync(command, args, { cwd: dir, encoding: 'utf8' });
  assert.strictEqual(result.status, 0, result.stderr);
  return result.stdout;
};

try {
  fs.writeFileSync(path.join(dir, 'unit.cjs'), 'globalThis.runs = (globalThis.runs || 0) + 1; exports.run = runs; exports.file = __filename;');
  fs.writeFileSync(path.join(dir, 'data.json'), '{ "version": 1 }');
  fs.writeFileSync(path.join(dir, 'main.cjs'), `
    const key = require.resolve('./unit.cjs'), jsonKey = require.resolve('./data.json');
    const first = require('./unit.cjs'), json = require('./data.json');
    const again = () => { delete require.cache[key]; return require('./unit.cjs'); };
    const second = again(), third = again();
    console.log(first.run, second.run, third.run, require('./unit.cjs') === third, require.cache[key].exports === third, first.file === third.file);
    delete require.cache[jsonKey];
    console.log(require('./data.json').version, require('./data.json') === json);
  `);
  const expected = '1 2 3 true true true\n1 false\n';
  assert.strictEqual(run(ant, ['main.cjs']), expected);
  run(ant, ['compile', '--runtime', runtime, '-o', 'app', 'main.cjs']);
  assert.strictEqual(run(path.join(dir, 'app'), []), expected);
  console.log('ok');
} finally {
  fs.rmSync(dir, { recursive: true, force: true });
}
