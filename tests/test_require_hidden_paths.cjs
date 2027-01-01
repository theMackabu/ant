const assert = require('node:assert');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { createRequire } = require('node:module');

const root = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'ant-require-hidden-')));
process.on('exit', () => fs.rmSync(root, { recursive: true, force: true }));

function write(name, content) {
  const file = path.join(root, name);
  fs.mkdirSync(path.dirname(file), { recursive: true });
  fs.writeFileSync(file, typeof content === 'string' ? content : JSON.stringify(content));
}
function pack(folder, exports, files) {
  write(`${folder}/package.json`, { name: path.basename(folder), exports });
  for (const file of files) write(`${folder}/${file}`, `module.exports = ${JSON.stringify(file)};`);
}

pack('app/node_modules/closed', { '.': './main.js', './public': './lib/public.js', './secret': null }, ['main.js', 'hidden.js', 'secret.js', 'lib/public.js', 'lib/index.js']);
pack('app/node_modules/single', './main.js', ['main.js', 'other.js']);
pack('app/node_modules/@scope/closed', './main.js', ['main.js', 'other.js']);
pack('node_modules/closed', { './hidden': './hidden.js' }, ['hidden.js']);
write('node_modules/closed/lib/public2.js', 'module.exports = "further up";');

const load = createRequire(path.join(root, 'app/main.js'));
assert.strictEqual(load('closed'), 'main.js');
assert.strictEqual(load('closed/public'), 'lib/public.js');
assert.strictEqual(load('single'), 'main.js');
assert.strictEqual(load('@scope/closed'), 'main.js');

const hidden = [
  'closed/hidden', 'closed/hidden.js', 'closed/secret', 'closed/secret.js', 'closed/lib', 'closed/lib/public.js', 'closed/lib/public2.js',
  'closed/package.json', 'closed/main.js', 'single/other', 'single/other.js', 'single/main.js', '@scope/closed/other', '@scope/closed/other.js',
];
for (const name of hidden) {
  assert.throws(() => load(name), (error) => /NOT_FOUND|NOT_EXPORTED/.test(error.code), name);
  assert.throws(() => load.resolve(name), (error) => /NOT_FOUND|NOT_EXPORTED/.test(error.code), name);
}
assert.strictEqual(createRequire(path.join(root, 'main.js'))('closed/hidden'), 'hidden.js');
console.log('ok');
