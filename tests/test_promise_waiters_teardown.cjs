const assert = require('node:assert');
const fs = require('node:fs');
const { spawnSync } = require('node:child_process');

if (process.argv[2] === 'child') {
  const never = () => new Promise(() => {});
  const keep = [];
  for (let i = 0; i < 3000; i++) {
    const p = never();
    keep.push(p, (async () => { await p; })());
    keep.push((async () => { for await (const _ of { [Symbol.asyncIterator]: () => ({ next: () => p }) }) {} })());
  }
  for (let r = 0; r < 20; r++) { let junk = []; for (let i = 0; i < 50000; i++) junk.push({ i }); }
  globalThis.keep = keep;
  console.log('pending', keep.length);
} else {
  const guard = '/usr/lib/libgmalloc.dylib';
  const guarded = process.platform === 'darwin' && fs.existsSync(guard);
  const variants = [{}, { MallocScribble: '1', MallocPreScribble: '1' }];
  if (guarded) variants.push({ DYLD_INSERT_LIBRARIES: guard });

  for (const extra of variants) {
    const result = spawnSync(process.execPath, [__filename, 'child'], { encoding: 'utf8', env: { ...process.env, ...extra }, timeout: 240000 });
    assert.strictEqual(result.status, 0, `${JSON.stringify(extra)}: ${result.signal} ${result.stderr.slice(-2000)}`);
    assert.match(result.stdout, /pending 9000/);
  }
  console.log('promise waiters survive teardown');
}
