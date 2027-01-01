import assert from 'node:assert';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import Module, { createRequire, registerHooks } from 'node:module';
import { spawnSync } from 'node:child_process';
import { pathToFileURL } from 'node:url';

const root = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'ant-package-errors-')));
process.on('exit', () => fs.rmSync(root, { recursive: true, force: true }));

function write(name, content) {
  const file = path.join(root, name);
  fs.mkdirSync(path.dirname(file), { recursive: true });
  fs.writeFileSync(file, typeof content === 'string' ? content : JSON.stringify(content));
  return file;
}
const pack = (name, config) => {
  write(`node_modules/${name}/package.json`, config);
  for (const file of ['main', 'hidden', 'lib/part']) write(`node_modules/${name}/${file}.js`, `module.exports = '${file}';`);
};

pack('exp', { exports: {
  '.': './main.js', './null': null, './gone': './gone.js', './lib/*': './lib/*.js', './lib/secret/*': null,
  './outside': '../out.js', './bare': 'main.js', './number': 5, './modules': './node_modules/x.js', './up': './lib/../main.js',
  './browser': { browser: './main.js' }, './list': ['main.js', { browser: './main.js' }], './rescued': ['main.js', './main.js'], './closed': ['main.js', null],
} });
pack('single', { exports: './main.js' });
pack('conditional', { exports: { browser: './main.js' } });
pack('badmain', { exports: '../main.js' });
pack('mixed', { exports: { '.': './main.js', import: './main.js' } });
pack('numeric', { exports: { 0: './main.js' } });
pack('open', {});
pack('chosen', { exports: { require: './main.js', import: './hidden.js' } });
write('package.json', { imports: { '#ok': './ok.js', '#null': null, '#gone': './gone.js', '#outside': '../x.js', '#lib/*': './lib/*.js' } });
write('ok.js', 'module.exports = "ok";');
const importer = write('importer.mjs', 'export const load = (name) => import(name); export const resolve = (name) => import.meta.resolve(name);');
write('inner/package.json', {});
const inner = write('inner/importer.mjs', 'export const load = (name) => import(name);');

const { load, resolve } = await import(pathToFileURL(importer).href);
const { load: loadInner } = await import(pathToFileURL(inner).href);
const require = createRequire(importer);
const exp = path.join(root, 'node_modules/exp');
const from = ` imported from ${importer}`;

const caught = (run) => { try { return { value: run() }; } catch (error) { return error; } };
const settled = (promise) => promise.then((value) => ({ value }), (error) => error);

async function check(name, code, message) {
  const required = caught(() => require(name)), located = caught(() => require.resolve(name));
  const imported = await settled(load(name)), resolved = caught(() => resolve(name));
  assert.strictEqual(required.code, code, `require ${name}`);
  assert.strictEqual(located.code, code, `require.resolve ${name}`);
  assert.strictEqual(imported.code, code.replace(/^MODULE/, 'ERR_MODULE'), `import ${name}`);
  if (code !== 'MODULE_NOT_FOUND') assert.strictEqual(resolved.code, code, `import.meta.resolve ${name}`);
  if (!message) return;
  assert.strictEqual(required.message.split('\n')[0], message('').trim(), `require ${name}`);
  assert.strictEqual(imported.message, message(from), `import ${name}`);
}

const notExported = (subpath) => (by) => `Package subpath '${subpath}' is not defined by "exports" in ${exp}/package.json${by}`;
const invalidTarget = (key, target, hint = '') => (by) => `Invalid "exports" target "${target}" defined for '${key}' in the package config ${exp}/package.json${by}${hint}`;
const start = '; targets must start with "./"';

for (const name of ['null', 'hidden', 'hidden.js', 'package.json', 'lib/', 'lib/secret/x', 'browser', 'closed', ''])
  await check(`exp/${name}`, 'ERR_PACKAGE_PATH_NOT_EXPORTED', notExported(`./${name}`));
await check('single/main.js', 'ERR_PACKAGE_PATH_NOT_EXPORTED');
await check('conditional', 'ERR_PACKAGE_PATH_NOT_EXPORTED', (by) => `No "exports" main defined in ${root}/node_modules/conditional/package.json${by}`);

await check('exp/outside', 'ERR_INVALID_PACKAGE_TARGET', invalidTarget('./outside', '../out.js', start));
await check('exp/bare', 'ERR_INVALID_PACKAGE_TARGET', invalidTarget('./bare', 'main.js', start));
await check('exp/number', 'ERR_INVALID_PACKAGE_TARGET', invalidTarget('./number', '5', start));
await check('exp/modules', 'ERR_INVALID_PACKAGE_TARGET', invalidTarget('./modules', './node_modules/x.js'));
await check('exp/up', 'ERR_INVALID_PACKAGE_TARGET', invalidTarget('./up', './lib/../main.js'));
await check('exp/list', 'ERR_INVALID_PACKAGE_TARGET', invalidTarget('./list', 'main.js', start));
await check('badmain', 'ERR_INVALID_PACKAGE_TARGET');
assert.strictEqual(require('exp/rescued'), 'main');
assert.strictEqual(require('exp/lib/part'), 'lib/part');

await check('exp/lib/../../x', 'ERR_INVALID_MODULE_SPECIFIER');
await check('mixed', 'ERR_INVALID_PACKAGE_CONFIG');
await check('numeric', 'ERR_INVALID_PACKAGE_CONFIG');

await check('exp/gone', 'MODULE_NOT_FOUND', (by) => `Cannot find module '${exp}/gone.js'${by}`);
await check('exp/lib/none', 'MODULE_NOT_FOUND', (by) => `Cannot find module '${exp}/lib/none.js'${by}`);
await check('open/none', 'MODULE_NOT_FOUND');
await check('missing', 'MODULE_NOT_FOUND');

await check('#null', 'ERR_PACKAGE_IMPORT_NOT_DEFINED');
await check('#none', 'ERR_PACKAGE_IMPORT_NOT_DEFINED');
await check('#', 'ERR_INVALID_MODULE_SPECIFIER');
await check('#outside', 'ERR_INVALID_PACKAGE_TARGET');
await check('#gone', 'MODULE_NOT_FOUND');
assert.strictEqual(require('#ok'), 'ok');
assert.strictEqual((await settled(loadInner('#ok'))).code, 'ERR_PACKAGE_IMPORT_NOT_DEFINED');
assert.strictEqual(caught(() => createRequire(inner)('#ok')).code, 'MODULE_NOT_FOUND');

for (const name of ['@scope', '@', '.hidden', 'open\\main', './a%2fb.js']) {
  assert.strictEqual((await settled(load(name))).code, 'ERR_INVALID_MODULE_SPECIFIER', name);
  assert.strictEqual(caught(() => require(name)).code, 'MODULE_NOT_FOUND', name);
}

const url = pathToFileURL(root).href;
for (const [name, expected] of Object.entries({
  './none.js': '/none.js', './none.js?a#b': '/none.js?a#b', '../up/none': '/../up/none', './folder/': '/folder/', './x/..': '/',
  'exp/gone': '/node_modules/exp/gone.js', 'open/none.js': '/node_modules/open/none.js', '#gone': '/gone.js',
})) assert.strictEqual(resolve(name), new URL(url + expected).href, name);
assert.strictEqual(caught(() => resolve('missing')).code, 'ERR_MODULE_NOT_FOUND');

const locate = (name) => caught(() => Module._resolveFilename(name, { id: importer, filename: importer, paths: [path.join(root, 'node_modules')] }));
assert.strictEqual(locate('./ok').value, path.join(root, 'ok.js'));
assert.strictEqual(locate('chosen').value, path.join(root, 'node_modules/chosen/main.js'));
assert.strictEqual(locate('fs').value, 'fs');
for (const name of ['./none', './none.js', 'missing', 'exp/gone']) assert.strictEqual(locate(name).code, 'MODULE_NOT_FOUND', name);
assert.strictEqual(locate('exp/hidden').code, 'ERR_PACKAGE_PATH_NOT_EXPORTED');

const evaluated = spawnSync(process.execPath, ['--input-type=module', '-e', 'console.log(import.meta.resolve("./none.js"), import.meta.resolve("../none/"))'], { cwd: path.join(root, 'inner'), encoding: 'utf8' });
assert.strictEqual(evaluated.stdout.trim(), `${url}/inner/none.js ${url}/none/`, evaluated.stderr);

const hooks = registerHooks({ resolve: (name, context, next) => next(name, context) });
for (const [name, code] of [['exp/hidden', 'ERR_PACKAGE_PATH_NOT_EXPORTED'], ['exp/outside', 'ERR_INVALID_PACKAGE_TARGET'], ['#none', 'ERR_PACKAGE_IMPORT_NOT_DEFINED']])
  assert.strictEqual((await settled(load(name))).code, code, `hooked ${name}`);
assert.strictEqual((await load('exp')).default, 'main');
hooks.deregister();
console.log('ok');
