import assert from 'node:assert/strict';
import * as child from './nested/import_meta_aliases_child.mjs';

const { meta, readMeta, readAsyncMeta, resolveSelf, importSelf } = child;

const filename = import.meta.filename;
let completed = 0;

function readFilename() {
  assert.strictEqual(import.meta.filename, filename);
  completed++;
}

for (let i = 0; i < 1000; i++) {
  readFilename();
  assert.strictEqual(readMeta(), meta);
  assert.strictEqual(resolveSelf(), meta.url);
}
for (let i = 0; i < 200; i++) assert.strictEqual(await importSelf(), child);
completed = 0;

for (let i = 0; i < 10; i++) setTimeout(readFilename, 0);
setTimeout(async () => {
  assert.strictEqual(completed, 10);
  assert.deepStrictEqual(new Array(10).fill(0).map(readMeta), new Array(10).fill(meta));
  assert.strictEqual(await readAsyncMeta(), meta);
  assert.strictEqual(resolveSelf(), meta.url);
  assert.strictEqual(await importSelf(), child);
  console.log('ok');
}, 20);
