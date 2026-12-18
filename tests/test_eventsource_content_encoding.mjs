import assert from 'node:assert';
import http from 'node:http';
import zlib from 'node:zlib';

const encoders = {
  identity: body => body,
  gzip: zlib.gzipSync,
  deflate: zlib.deflateSync,
  br: zlib.brotliCompressSync
};

const events = Array.from({ length: 200 }, (_, i) => `data: message ${i} ${'x'.repeat(i)}\n\n`).join('');

const server = http.createServer((req, res) => {
  const url = new URL(req.url, 'http://localhost');
  const encoding = url.searchParams.get('encoding');
  let body = encoders[encoding](Buffer.from(events));

  if (url.searchParams.has('corrupt')) {
    body = Buffer.from(body);
    for (let i = 10; i < body.length; i += 7) body[i] ^= 0xff;
  }

  const headers = { 'content-type': 'text/event-stream' };
  if (encoding !== 'identity') headers['content-encoding'] = url.searchParams.get('header') ?? encoding;
  res.writeHead(200, headers);

  let offset = 0;
  (function next() {
    if (offset >= body.length) return;
    res.write(body.subarray(offset, (offset += 257)));
    setImmediate(next);
  })();
});

await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
const base = `http://127.0.0.1:${server.address().port}/`;

function collect(query, wanted) {
  return new Promise((resolve, reject) => {
    const received = [];
    const source = new EventSource(base + query);
    const timer = setTimeout(() => finish(new Error(`${query}: received ${received.length} events`)), 5000);

    function finish(error) {
      clearTimeout(timer);
      source.close();
      if (error) reject(error);
      else resolve(received);
    }

    source.onmessage = event => {
      received.push(event.data);
      if (received.length === wanted) finish();
    };
    source.onerror = () => {
      if (wanted === 0) finish();
    };
  });
}

for (const [encoding, header] of [['identity'], ['gzip'], ['deflate'], ['br'], ['gzip', 'GZIP'], ['gzip', 'x-gzip']]) {
  const query = `?encoding=${encoding}` + (header ? `&header=${header}` : '');
  const received = await collect(query, 200);
  assert.strictEqual(received[0], 'message 0 ', query);
  assert.strictEqual(received[199], `message 199 ${'x'.repeat(199)}`, query);
}

for (const encoding of ['gzip', 'deflate', 'br']) {
  assert.deepStrictEqual(await collect(`?encoding=${encoding}&corrupt`, 0), [], encoding);
}

server.close();
server.closeAllConnections();
console.log('eventsource content encoding test passed');
