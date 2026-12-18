const assert = require('node:assert');
const zlib = require('node:zlib');

function run(first, second, level, strategy) {
  return new Promise((resolve, reject) => {
    const chunks = [];
    const deflate = zlib.createDeflate();
    deflate.on('data', chunk => chunks.push(chunk));
    deflate.on('error', reject);
    deflate.on('end', () => resolve(Buffer.concat(chunks)));
    deflate.write(first);
    deflate.params(level, strategy, err => {
      if (err) return reject(err);
      deflate.end(second);
    });
  });
}

(async () => {
  for (let round = 0; round < 40; round++) {
    const first = Buffer.alloc(70000 + round, round & 0xff);
    const second = Buffer.from('tail-' + round + '-'.repeat(round * 37));
    const packed = await run(first, second, round % 10, round % 3);
    assert.deepStrictEqual(zlib.inflateSync(packed), Buffer.concat([first, second]));
  }

  for (let round = 0; round < 40; round++) {
    const deflate = zlib.createDeflateRaw();
    deflate.on('error', () => {});
    deflate.resume();
    deflate.write(Buffer.alloc(70000, 1));
    deflate.params(9, 0, () => {});
    deflate.write(Buffer.alloc(70000, 2));
    deflate.destroy();
  }

  console.log('node zlib params test passed');
})().catch(err => {
  console.error(err);
  process.exit(1);
});
