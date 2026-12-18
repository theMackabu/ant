import assert from 'node:assert';
import http from 'node:http';
import zlib from 'node:zlib';

const large = Buffer.alloc(2 << 20, 0x61);
const server = http.createServer((req, res) => {
  if (req.url === '/large') return res.end(large);
  if (req.url === '/gzip') {
    res.writeHead(200, { 'content-encoding': 'gzip' });
    return res.end(zlib.gzipSync(large));
  }
  res.end('hello world');
});

await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
const base = `http://127.0.0.1:${server.address().port}`;

async function within(promise, label) {
  let timer;
  const expired = new Promise((_, reject) => {
    timer = setTimeout(() => reject(new Error(`${label} did not settle`)), 5000);
  });
  try {
    return await Promise.race([promise, expired]);
  } finally {
    clearTimeout(timer);
  }
}

{
  const response = await fetch(`${base}/`);
  const copy = response.clone();
  assert.deepStrictEqual(
    await within(Promise.all([response.text(), copy.text()]), 'both copies'),
    ['hello world', 'hello world']
  );
}

{
  const response = await fetch(`${base}/`);
  const copy = response.clone();
  assert.strictEqual(await within(copy.text(), 'clone only'), 'hello world');
  assert.strictEqual(await within(response.text(), 'original after clone'), 'hello world');
}

for (const path of ['/large', '/gzip']) {
  const response = await fetch(base + path);
  const copy = response.clone();
  const [first, second] = await within(Promise.all([response.arrayBuffer(), copy.arrayBuffer()]), path);
  assert.strictEqual(first.byteLength, large.length, path);
  assert.strictEqual(second.byteLength, large.length, path);
}

{
  const response = await fetch(`${base}/large`);
  const copy = response.clone();
  const second = copy.clone();
  const sizes = await within(
    Promise.all([response, copy, second].map(async item => (await item.arrayBuffer()).byteLength)),
    'three copies'
  );
  assert.deepStrictEqual(sizes, [large.length, large.length, large.length]);
}

server.close();
console.log('node fetch clone test passed');
