import assert from 'node:assert';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { createRequire } from 'node:module';
import { pathToFileURL } from 'node:url';

const root = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'ant-import-query-')));
process.on('exit', () => fs.rmSync(root, { recursive: true, force: true }));

const write = (name, content) => fs.writeFileSync(path.join(root, name), content);
const url = (name) => pathToFileURL(path.join(root, name)).href;
const failed = (load) => load.then(() => assert.fail('loaded'), (error) => error);

write('load.mjs', 'export const load = (name, options) => import(name, options); export const resolve = (name) => import.meta.resolve(name);');
const { load, resolve } = await import(url('load.mjs'));
const require = createRequire(path.join(root, 'load.mjs'));
globalThis.runs = [];

write('value.mjs', 'runs.push(import.meta.url); export default 1; export const meta = import.meta;');
const plain = await load('./value.mjs');
const first = await load('./value.mjs?v=1');
write('value.mjs', 'runs.push(import.meta.url); export default 2; export const meta = import.meta;');
const second = await load('./value.mjs?v=2');

assert.deepStrictEqual([plain.default, first.default, second.default], [1, 1, 2]);
assert.deepStrictEqual(runs, ['', '?v=1', '?v=2'].map((query) => url('value.mjs') + query));
assert.strictEqual(second.meta.filename, path.join(root, 'value.mjs'));
assert.strictEqual(second.meta.dirname, root);
assert.strictEqual(await load('./value.mjs?v=1'), first);
assert.strictEqual(await load(`${url('value.mjs')}?v=1`), first);
assert.strictEqual(await load(`${root}/value.mjs?v=1`), first);
assert.strictEqual(await load('./value.mjs?'), plain);
assert.strictEqual(await load('./value.mjs#'), plain);
assert.strictEqual(await load('./v%61lue%2Emjs'), plain);
assert.notStrictEqual(await load('./value.mjs#part'), plain);
assert.strictEqual((await load('./value.mjs?a=/../../x&b=http://y//z')).meta.url, `${url('value.mjs')}?a=/../../x&b=http://y//z`);
assert.strictEqual(resolve('./value.mjs?a=ü b#c'), `${url('value.mjs')}?a=%C3%BC%20b#c`);

write('static.mjs', "export { meta } from './value.mjs?static'; export { meta as same } from './value.mjs?static'; export { meta as other } from './value.mjs';");
const { meta, same, other } = await load('./static.mjs?1');
assert.strictEqual(meta, same);
assert.notStrictEqual(meta, other);
assert.strictEqual(meta.url, `${url('value.mjs')}?static`);

write('data.json', '1');
const json = { with: { type: 'json' } };
assert.strictEqual((await load('./data.json?1', json)).default, 1);
write('data.json', '2');
assert.strictEqual((await load('./data.json?1', json)).default, 1);
assert.strictEqual((await load('./data.json?2', json)).default, 2);

write('common.cjs', 'exports.runs = (globalThis.commonRuns = (globalThis.commonRuns ?? 0) + 1);');
const common = await load('./common.cjs?1');
assert.strictEqual((await load('./common.cjs?2')).default, common.default);
assert.strictEqual(require('./common.cjs'), common.default);
assert.strictEqual(commonRuns, 1);

for (const name of ['broken.mjs', 'broken.cjs']) {
  write(name, "throw new Error('broken');");
  const error = await failed(load(`./${name}`));
  assert.strictEqual(await failed(load(`./${name}`)), error);
  write(name, name.endsWith('.mjs') ? 'export default "repaired";' : 'module.exports = "repaired";');
  assert.strictEqual((await load(`./${name}?again`)).default, 'repaired');
  assert.strictEqual(await failed(load(`./${name}`)), error);
}

assert.strictEqual((await load('data:text/javascript,export default "%23a?b"')).default, '#a?b');
for (const name of ['./missing.mjs?1', './value%2Fmjs', './value.mjs%00']) assert.strictEqual((await failed(load(name))).code !== undefined, true, name);
assert.throws(() => require('./common.cjs?1'), { code: 'MODULE_NOT_FOUND' });
console.log('ok');
