const assert = require('node:assert');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { createRequire } = require('node:module');
const { pathToFileURL } = require('node:url');

const root = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'ant-linked-folder-')));
process.on('exit', () => fs.rmSync(root, { recursive: true, force: true }));

function write(file, content) {
  fs.mkdirSync(path.dirname(path.join(root, file)), { recursive: true });
  fs.writeFileSync(path.join(root, file), content);
}

function link(target, name) {
  fs.mkdirSync(path.dirname(path.join(root, name)), { recursive: true });
  fs.symlinkSync(path.join(root, target), path.join(root, name), 'dir');
}

write('real/state.js', 'module.exports = { file: __filename, folder: __dirname };');
write('real/sub/state.js', 'module.exports = {};');
write('real/data.json', '{}');
write('real/state.mjs', 'export const url = import.meta.url;');
write('real/up.js', "module.exports = require('../near');");
write('real/package.js', "module.exports = require('p');");
write('near.js', "module.exports = 'real';");
write('links/near.js', "module.exports = 'linked';");
write('node_modules/p/index.js', "module.exports = 'real';");
write('links/node_modules/p/index.js', "module.exports = 'linked';");
link('real', 'link');
link('link', 'twice');
link('real', 'links/deep');

const load = createRequire(path.join(root, 'main.js'));
const state = load('./link/state');
assert.deepStrictEqual(state, { file: path.join(root, 'real/state.js'), folder: path.join(root, 'real') });
assert.strictEqual(load.resolve('./link/state'), path.join(root, 'real/state.js'));
for (const name of ['./real/state', './twice/state', './links/deep/state.js', path.join(root, 'link/state.js')]) assert.strictEqual(load(name), state, name);
assert.strictEqual(load('./links/deep/sub/state'), load('./real/sub/state'));
assert.strictEqual(load('./link/data.json'), load('./real/data.json'));
assert.strictEqual(load('./links/deep/up'), 'real');
assert.strictEqual(load('./links/deep/package'), 'real');

(async () => {
  const linked = await import(pathToFileURL(path.join(root, 'link/state.mjs')));
  assert.strictEqual(linked, await import(pathToFileURL(path.join(root, 'real/state.mjs'))));
  assert.strictEqual(linked.url, pathToFileURL(path.join(root, 'real/state.mjs')).href);
  assert.strictEqual((await import(pathToFileURL(path.join(root, 'twice/state.js')))).default, state);
  console.log('ok');
})();
