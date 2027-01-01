const assert = require('node:assert');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { pathToFileURL } = require('node:url');

const root = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'ant-import-meta-')));
process.on('exit', () => fs.rmSync(root, { recursive: true, force: true }));

const source = `
  const meta = () => import.meta;
  const url = () => import.meta.url;
  const call = (other) => other();
  module.exports = { meta, url, call };
`;
const load = (name) => {
  const file = path.join(root, name);
  fs.writeFileSync(file, source);
  return { ...require(file), expected: pathToFileURL(file).href };
};
const files = ['first.cjs', 'second.cjs', 'third.cjs'].map(load);

function check(file, other) {
  return file.url() === file.expected && file.call(other.url) === other.expected && file.meta() === file.meta();
}
for (let i = 0; i < 30000; i++) assert(check(files[i % 3], files[(i + 1) % 3]), `round ${i}`);
for (let i = 0; i < 30000; i++) assert(files[0].call(files[1].url) === files[1].expected, `round ${i}`);
assert.strictEqual(import.meta.url, pathToFileURL(__filename).href);

const plain = () => {};
const read = (target) => target.meta;
for (let i = 0; i < 5000; i++) assert.strictEqual(read(plain), undefined);
plain.meta = 'own';
assert.strictEqual(read(plain), 'own');
delete plain.meta;
assert.strictEqual(read(plain), undefined);
assert.strictEqual('meta' in Math.max, false);

Object.defineProperty(Function.prototype, 'meta', { configurable: true, get() { return this.name; } });
assert.strictEqual(read(plain), 'plain');
assert.strictEqual(read(Math.max), 'max');
assert.strictEqual(import.meta.url, pathToFileURL(__filename).href);
delete Function.prototype.meta;
assert.strictEqual(read(plain), undefined);
console.log('ok');
