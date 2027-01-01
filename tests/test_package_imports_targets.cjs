const assert = require('node:assert');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { spawnSync } = require('node:child_process');

const root = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'ant-package-imports-')));
process.on('exit', () => fs.rmSync(root, { recursive: true, force: true }));

function write(name, content) {
  const file = path.join(root, name);
  fs.mkdirSync(path.dirname(file), { recursive: true });
  fs.writeFileSync(file, typeof content === 'string' ? content : JSON.stringify(content));
  return file;
}

write('package.json', { name: 'app', imports: {
  '#path': 'path',
  '#hooks': { node: 'async_hooks', default: './stub.js' },
  '#dep': 'dep',
  '#dep/*': 'dep/lib/*.js',
  '#lib/*': './lib/*.js',
  '#gone/*': 'dep/lib/none-*.js',
} });
write('stub.js', 'module.exports = "stub";');
write('lib/local.js', 'module.exports = "local";');
write('node_modules/dep/package.json', { exports: { '.': { require: './required.js', import: './imported.js' }, './lib/*.js': './lib/*.js' } });
write('node_modules/dep/required.js', 'module.exports = "required";');
write('node_modules/dep/imported.js', 'module.exports = "imported";');
write('node_modules/dep/lib/part.js', 'module.exports = "part";');
write('inner/node_modules/dep/index.js', 'module.exports = "nested";');
write('inner/main.js', 'module.exports = require("#dep");');

const code = (run) => { try { return run(); } catch (error) { return error.code.replace('ERR_', ''); } };
write('required.cjs', `
  const code = ${code};
  console.log(JSON.stringify([
    require('#path') === require('node:path'), typeof require('#hooks').AsyncLocalStorage,
    require('#dep'), require('#dep/part'), require('#lib/local'), require('./inner/main.js'), code(() => require('#gone/x')),
  ]));
`);
write('imported.mjs', `
  import path, { join } from '#path';
  import { AsyncLocalStorage } from '#hooks';
  import * as real from 'node:path';
  const load = (name) => import(name).then((ns) => ns.default, (error) => error.code.replace('ERR_', ''));
  console.log(JSON.stringify([
    path === real.default && join === real.join, typeof AsyncLocalStorage,
    ...await Promise.all(['#dep', '#dep/part', '#lib/local', './inner/main.js', '#gone/x'].map(load)),
  ]));
  console.log(JSON.stringify([import.meta.resolve('#path'), import.meta.resolve('#dep/part').endsWith('/dep/lib/part.js')]));
`);
write('hooked.mjs', `
  import { registerHooks } from 'node:module';
  registerHooks({ resolve: (name, context, next) => next(name, context), load: (url, context, next) => next(url, context) });
  const { join } = await import('#path');
  console.log(join('a', 'b').length, (await import('#dep/part')).default);
`);

const run = (file) => {
  const { stdout, stderr } = spawnSync(process.execPath, [path.join(root, file)], { encoding: 'utf8' });
  assert.strictEqual(stderr, '', file);
  return stdout.trim().split('\n');
};
assert.deepStrictEqual(JSON.parse(run('required.cjs')[0]), [true, 'function', 'required', 'part', 'local', 'required', 'MODULE_NOT_FOUND']);
const [loaded, resolved] = run('imported.mjs').map((line) => JSON.parse(line));
assert.deepStrictEqual(loaded, [true, 'function', 'imported', 'part', 'local', 'required', 'MODULE_NOT_FOUND']);
assert.deepStrictEqual(resolved, ['node:path', true]);
assert.deepStrictEqual(run('hooked.mjs'), ['3 part']);
console.log('ok');
