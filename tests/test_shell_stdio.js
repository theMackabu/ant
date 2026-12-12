import assert from 'node:assert';
import { spawnSync } from 'node:child_process';
import { fileURLToPath } from 'node:url';
import { $ } from 'ant:shell';

if (process.argv[2] === 'child') {
  const sh = new $.Shell().stdio('inherit');
  assert.throws(() => sh.stdio('invalid'), TypeError);
  assert.throws(() => sh`echo invalid`.stdio('invalid'), TypeError);

  const result = await sh`echo first; echo second >&2`.quiet(false);
  assert.strictEqual(result.stdout.length, 0);
  assert.strictEqual(result.stderr.length, 0);
  assert.strictEqual(result.text(), '');
  assert.strictEqual(await sh`echo private`.stdio('capture').text(), 'private\n');
  assert.strictEqual(await $`echo default`.text(), 'default\n');

  const child = 'const fs = require("node:fs"); fs.writeSync(1, fs.readFileSync(0)); fs.writeSync(2, "child-err\\n");';
  const external = await $`${process.execPath} -e ${child}`.stdio('inherit');
  assert.strictEqual(external.stdout.length, 0);
  assert.strictEqual(external.stderr.length, 0);

  const buffer = new Uint8Array(3);
  await sh`printf abc > ${buffer}`;
  assert.strictEqual(Buffer.from(buffer).toString(), 'abc');
  await sh`echo "$(echo nested)"; echo merged 2>&1; echo final >&2`;
  const failed = await sh`exit 7`.nothrow();
  assert.strictEqual(failed.exitCode, 7);
  assert.strictEqual(failed.stderr.length, 0);
  assert.strictEqual(await sh.stdio('capture')`echo reset`.text(), 'reset\n');
} else {
  const result = spawnSync(process.execPath, [fileURLToPath(import.meta.url), 'child'], {
    input: 'piped input\n', encoding: 'utf8', timeout: 10000
  });
  assert.strictEqual(result.status, 0, result.stderr);
  assert.strictEqual(result.stdout, 'first\npiped input\nnested\nmerged\n');
  assert.strictEqual(result.stderr, 'second\nchild-err\nfinal\n');
  console.log('ant:shell inherited stdio passed');
}
