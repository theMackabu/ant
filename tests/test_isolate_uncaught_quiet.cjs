const assert = require('node:assert/strict');
const { spawnSync } = require('node:child_process');

const source = `
import { Isolate } from 'ant:isolate';
for (const thread of ['own', 'current']) {
  const iso = new Isolate({ thread });
  const value = await iso.mainContext.eval('Promise.reject(new Error("guest rejection")); Promise.resolve().then(() => { throw new Error("guest throw") }); 7');
  await iso.mainContext.eval('Promise.resolve(1)', { promise: true });
  console.log(thread, value);
  iso.dispose();
}
`;

const run = spawnSync(process.execPath, ['--input-type=module', '-e', source], { encoding: 'utf8' });
assert.equal(run.status, 0, run.stderr);
assert.equal(run.stdout, 'own 7\ncurrent 7\n');
assert.equal(run.stderr, '');
console.log('ok');
