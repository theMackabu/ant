const assert = require('node:assert');
const http = require('node:http');
const net = require('node:net');

function send(port, extraHeaders) {
  return new Promise((resolve, reject) => {
    let head = 'POST / HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n';
    for (let i = 0; i < extraHeaders; i++) head += `X-${i}: 1\r\n`;
    head += 'Content-Length: 5\r\n\r\nHELLO';

    const socket = net.connect(port, '127.0.0.1', () => socket.write(head));
    let data = '';
    socket.on('data', chunk => (data += chunk));
    socket.on('close', () => resolve(data));
    socket.on('error', reject);
  });
}

function run(limit, extraHeaders) {
  return new Promise((resolve, reject) => {
    let handled = 0;
    const server = http.createServer((req, res) => {
      handled++;
      req.resume();
      req.on('end', () => res.end(String(Object.keys(req.headers).length)));
    });
    if (limit !== undefined) server.maxHeadersCount = limit;
    server.listen(0, '127.0.0.1', async () => {
      try {
        const raw = await send(server.address().port, extraHeaders);
        resolve({ status: raw.split('\r\n')[0], handled });
      } catch (err) {
        reject(err);
      } finally {
        server.close();
      }
    });
  });
}

(async () => {
  assert.strictEqual(new http.Server().maxHeadersCount, null);

  const over = await run(10, 20);
  assert.match(over.status, /^HTTP\/1\.1 431 /);
  assert.strictEqual(over.handled, 0);

  const tiny = await run(1, 3);
  assert.match(tiny.status, /^HTTP\/1\.1 431 /);
  assert.strictEqual(tiny.handled, 0);

  const under = await run(30, 20);
  assert.match(under.status, /^HTTP\/1\.1 200 /);
  assert.strictEqual(under.handled, 1);

  const unlimited = await run(0, 40);
  assert.match(unlimited.status, /^HTTP\/1\.1 200 /);
  assert.strictEqual(unlimited.handled, 1);

  console.log('node http max headers count test passed');
})().catch(err => {
  console.error(err);
  process.exit(1);
});
