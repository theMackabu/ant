const assert = require('node:assert');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { createRequire } = require('node:module');
const { pathToFileURL } = require('node:url');

const root = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'ant-require-lookup-')));
process.on('exit', () => fs.rmSync(root, { recursive: true, force: true }));

function write(file, content = `module.exports = ${JSON.stringify(file)};`) {
  fs.mkdirSync(path.dirname(path.join(root, file)), { recursive: true });
  fs.writeFileSync(path.join(root, file), content);
}

function check(from, name, file) {
  const load = createRequire(path.join(root, from));
  if (!file) return assert.throws(() => load(name), { code: 'MODULE_NOT_FOUND' }, name);
  assert.strictEqual(load(name), file, name);
  assert.strictEqual(load.resolve(name), path.join(root, file), name);
}

write('index.js');
write('file.js');
write('folder/index.js');
write('main/package.json', '{"main":"./gone/../entry.js"}');
write('main/entry.js');

check('x.js', './missing/..', 'index.js');
check('x.js', './missing/../file', 'file.js');
check('x.js', './a/b/../../file.js', 'file.js');
check('x.js', './missing/../folder', 'folder/index.js');
check('x.js', './missing/../main/', 'main/entry.js');
check('x.js', `${root}/missing/../file`, 'file.js');
check('x.js', './file.js/..', 'index.js');
check('x.js', './file.js/');
check('x.js', './file.js/.');
check('x.js', './missing/../missing');

write('node_modules/empty/index.js');
fs.mkdirSync(path.join(root, 'inner/node_modules/empty'), { recursive: true });
write('node_modules/nameless/index.js');
write('inner/node_modules/nameless/package.json', '{}');
write('node_modules/part/lib/a.js');
write('inner/node_modules/part/index.js');
write('node_modules/single.js');
fs.mkdirSync(path.join(root, 'inner/node_modules/single'));
write('node_modules/@scope/name/index.js');
fs.mkdirSync(path.join(root, 'inner/node_modules/@scope/name'), { recursive: true });

check('inner/x.js', 'empty', 'node_modules/empty/index.js');
check('inner/x.js', 'empty/', 'node_modules/empty/index.js');
check('inner/x.js', 'nameless', 'node_modules/nameless/index.js');
check('inner/x.js', 'part', 'inner/node_modules/part/index.js');
check('inner/x.js', 'part/lib/a', 'node_modules/part/lib/a.js');
check('inner/x.js', 'single', 'node_modules/single.js');
check('inner/x.js', '@scope/name', 'node_modules/@scope/name/index.js');

for (const [name, config] of [['badmain', '{"main":"gone.js"}'], ['badexports', '{"exports":"./gone.js"}']]) {
  write(`node_modules/${name}/index.js`);
  write(`inner/node_modules/${name}/package.json`, config);
  check('inner/x.js', name);
}
write('node_modules/broken/index.js');
write('inner/node_modules/broken/package.json', '{');
assert.throws(() => createRequire(path.join(root, 'inner/x.js'))('broken'));

(async () => {
  write('inner/load.mjs', 'export const load = async (name) => (await import(name)).default;');
  const { load } = await import(pathToFileURL(path.join(root, 'inner/load.mjs')));
  assert.strictEqual(await load('../missing/../file.js'), 'file.js');
  await assert.rejects(load('empty'), { code: 'ERR_MODULE_NOT_FOUND' });
  console.log('ok');
})();
