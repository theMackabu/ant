import assert from 'node:assert';
import http from 'node:http';
import zlib from 'node:zlib';

const TAIL_SIZE = 64 << 20;
const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));

function sendTail(res, head) {
  const piece = Buffer.alloc(1 << 20, 0x41);
  let sent = 0;
  res.write(head);
  (function next() {
    if (sent >= TAIL_SIZE) return res.end();
    sent += piece.length;
    if (res.write(piece)) setImmediate(next);
    else res.once('drain', next);
  })();
}

const server = http.createServer((req, res) => {
  res.on('error', () => {});
  res.writeHead(200, { 'content-encoding': 'gzip' });
  sendTail(res, req.url === '/junk-after-end' ? zlib.gzipSync(Buffer.from('hello world')) : Buffer.from('this is not gzip'));
});

await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
const base = `http://127.0.0.1:${server.address().port}`;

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
  const growth = await peakGrowth(async () => {
    const response = await fetch(`${base}/junk-after-end`);
    assert.strictEqual(await response.text(), 'hello world');
    await sleep(700);
  });
  assert.ok(growth < 48, `bytes after the end of a gzip body grew memory by ${Math.round(growth)} MiB`);
}

{
  const growth = await peakGrowth(async () => {
    const response = await fetch(`${base}/not-gzip`);
    await assert.rejects(response.text());
    await sleep(700);
  });
  assert.ok(growth < 48, `bytes after a failed gzip body grew memory by ${Math.round(growth)} MiB`);
}

server.close();
server.closeAllConnections();
console.log('fetch decoding tail test passed');
