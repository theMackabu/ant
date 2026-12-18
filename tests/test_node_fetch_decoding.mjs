import assert from 'node:assert';
import crypto from 'node:crypto';
import http from 'node:http';
import zlib from 'node:zlib';

const encoders = {
  identity: body => body,
  gzip: zlib.gzipSync,
  deflate: zlib.deflateSync,
  br: zlib.brotliCompressSync
};

const payloads = {
  empty: Buffer.alloc(0),
  small: Buffer.from('hello world'),
  text: Buffer.from('lorem ipsum '.repeat(40000)),
  random: crypto.randomBytes(300000),
  zeros: Buffer.alloc(4 << 20)
};

const BOMB_SIZE = 256 << 20;

const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));
const digest = bytes => crypto.createHash('sha256').update(bytes).digest('hex');

async function compressZeros(total) {
  const stream = zlib.createBrotliCompress({ params: { [zlib.constants.BROTLI_PARAM_QUALITY]: 3 } });
  const chunks = [];
  stream.on('data', chunk => chunks.push(chunk));

  const piece = Buffer.alloc(1 << 20);
  for (let sent = 0; sent < total; sent += piece.length) {
    if (!stream.write(piece)) await new Promise(resolve => stream.once('drain', resolve));
  }

  stream.end();
  await new Promise(resolve => stream.once('end', resolve));
  return Buffer.concat(chunks);
}

const bomb = await compressZeros(BOMB_SIZE);

const server = http.createServer((req, res) => {
  const url = new URL(req.url, 'http://localhost');
  res.on('error', () => {});

  if (url.pathname === '/bomb') {
    res.writeHead(200, { 'content-encoding': 'br' });
    return res.end(bomb);
  }

  const encoding = url.searchParams.get('encoding');
  const mode = url.searchParams.get('mode');
  let body = encoders[encoding](payloads[url.searchParams.get('payload')]);

  if (mode === 'corrupt') {
    body = Buffer.from(body);
    for (let i = 10; i < body.length; i += 7) body[i] ^= 0xff;
  }

  const header = url.searchParams.get('header') ?? encoding;
  res.writeHead(200, encoding === 'identity' ? {} : { 'content-encoding': header });
  if (mode !== 'drip') return res.end(body);

  let offset = 0;
  (function next() {
    if (offset >= body.length) return res.end();
    res.write(body.subarray(offset, (offset += 997)));
    setImmediate(next);
  })();
});

await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
const base = `http://127.0.0.1:${server.address().port}`;

const readers = {
  async arrayBuffer(response) {
    return Buffer.from(await response.arrayBuffer());
  },
  async iterate(response) {
    const chunks = [];
    for await (const chunk of response.body) chunks.push(chunk);
    return Buffer.concat(chunks);
  },
  async readSlowly(response) {
    const reader = response.body.getReader();
    const chunks = [];
    for (;;) {
      const { done, value } = await reader.read();
      if (done) return Buffer.concat(chunks);
      chunks.push(value);
      await sleep(0);
    }
  }
};

for (const encoding of Object.keys(encoders)) {
  for (const payload of Object.keys(payloads)) {
    for (const mode of ['whole', 'drip']) {
      if (mode === 'drip' && payload === 'zeros') continue;
      const url = `${base}/?encoding=${encoding}&payload=${payload}&mode=${mode}`;
      const expected = digest(payloads[payload]);

      for (const [name, read] of Object.entries(readers))
        assert.strictEqual(digest(await read(await fetch(url))), expected, `${encoding} ${payload} ${mode} ${name}`);
    }
  }
}

for (const [encoding, header] of [['gzip', 'GZIP'], ['gzip', 'x-gzip'], ['br', 'Br'], ['deflate', 'Deflate']]) {
  const response = await fetch(`${base}/?encoding=${encoding}&payload=text&mode=whole&header=${header}`);
  assert.strictEqual((await response.text()).length, payloads.text.length, header);
}

for (const encoding of ['gzip', 'deflate', 'br']) {
  const response = await fetch(`${base}/?encoding=${encoding}&payload=text&mode=corrupt`);
  await assert.rejects(response.arrayBuffer(), `${encoding} corrupt`);
}

{
  const response = await fetch(`${base}/?encoding=gzip&payload=text&mode=whole`);
  await sleep(100);
  assert.strictEqual((await response.text()).length, payloads.text.length, 'read after the transfer finished');
}

{
  const response = await fetch(`${base}/?encoding=br&payload=zeros&mode=whole`);
  const reader = response.body.getReader();
  assert.ok((await reader.read()).value.length > 0);
  await reader.cancel();
}

async function peakGrowth(action) {
  const before = process.memoryUsage().rss;
  let peak = 0;
  const sample = setInterval(() => {
    peak = Math.max(peak, process.memoryUsage().rss - before);
  }, 20);
  try {
    await action();
  } finally {
    clearInterval(sample);
  }
  return Math.max(peak, process.memoryUsage().rss - before) / (1 << 20);
}

{
  let response;
  const unread = await peakGrowth(async () => {
    response = await fetch(`${base}/bomb`);
    await sleep(500);
  });
  assert.ok(unread < 96, `unread 256 MiB response grew memory by ${Math.round(unread)} MiB`);

  let total = 0;
  for await (const chunk of response.body) total += chunk.length;
  assert.strictEqual(total, BOMB_SIZE);
}

server.close();
server.closeAllConnections();
console.log('node fetch decoding test passed');
