const assert = require('node:assert');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { spawnSync } = require('node:child_process');

if (process.argv[2] === 'child') {
  const size = 262144;
  const head = [
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x06, 0x01, 0x60, 0x01, 0x7f, 0x01, 0x7f,
    0x03, 0x02, 0x01, 0x00, 0x05, 0x03, 0x01, 0x00, 0x05, 0x07, 0x05, 0x01, 0x01, 0x66, 0x00, 0x00,
    0x0a, 0x0c, 0x01, 0x0a, 0x00, 0x20, 0x00, 0x2d, 0x00, 0x00, 0x41, 0x07, 0x6a, 0x0b, 0x0b, 0x88,
    0x80, 0x10, 0x01, 0x00, 0x41, 0x00, 0x0b, 0x80, 0x80, 0x10
  ];
  const bytes = new Uint8Array(head.length + size);
  bytes.set(head);
  for (let i = 0; i < size; i++) bytes[head.length + i] = (i * 31 + 5) & 0xff;
  const { f } = new WebAssembly.Instance(new WebAssembly.Module(bytes)).exports;
  console.log([0, 1, 77, 4096, size - 1].map(i => f(i)).join(','));
  return;
}

const home = fs.mkdtempSync(path.join(os.tmpdir(), 'ant-wasm-cache-'));
const cache = path.join(home, '.cache', 'ant', 'wasm');
const run = (env = {}) => {
  const result = spawnSync(process.execPath, [__filename, 'child'], {
    encoding: 'utf8',
    env: { ...process.env, HOME: home, XDG_CACHE_HOME: path.join(home, '.cache'), ...env }
  });
  assert.strictEqual(result.status, 0, result.stderr);
  return result.stdout.trim();
};
const images = () => (fs.existsSync(cache) ? fs.readdirSync(cache).filter(name => name.endsWith('.sfc')) : []);
const expected = [0, 1, 77, 4096, 262143].map(i => ((i * 31 + 5) & 0xff) + 7).join(',');

try {
  assert.strictEqual(run({ ANT_WASM_CACHE: '0' }), expected);
  assert.deepStrictEqual(images(), []);

  assert.strictEqual(run(), expected);
  const stored = images();
  if (process.arch === 'arm64') assert.strictEqual(stored.length, 1);

  assert.strictEqual(run(), expected);
  assert.deepStrictEqual(images(), stored);

  for (const name of stored) {
    const file = path.join(cache, name);
    const image = fs.readFileSync(file);
    for (const cut of [image.length - 1, image.length >> 1, 40, 0]) {
      fs.writeFileSync(file, image.subarray(0, cut));
      assert.strictEqual(run(), expected);
    }
    const damaged = Buffer.from(image);
    damaged[damaged.length - 9] ^= 0x10;
    fs.writeFileSync(file, damaged);
    assert.strictEqual(run(), expected);
  }
} finally {
  fs.rmSync(home, { recursive: true, force: true });
}

console.log('wasm code cache ok');
