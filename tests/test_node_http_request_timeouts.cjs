const assert = require('node:assert');
const http = require('node:http');
const net = require('node:net');

function exchange(port, parts, waitMs) {
  return new Promise((resolve, reject) => {
    const started = Date.now();
    let data = '';
    const socket = net.connect(port, '127.0.0.1', () => {
      for (const part of parts) socket.write(part);
    });
    const timer = setTimeout(() => {
      socket.destroy();
      resolve({ data, closed: false, elapsed: Date.now() - started });
    }, waitMs);
    socket.on('data', chunk => (data += chunk));
    socket.on('error', () => {});
    socket.on('close', () => {
      clearTimeout(timer);
      resolve({ data, closed: true, elapsed: Date.now() - started });
    });
  });
}

let handled = 0;
const server = http.createServer(
  { headersTimeout: 300, requestTimeout: 600, connectionsCheckingInterval: 100, keepAliveTimeout: 0 },
  (req, res) => {
    handled++;
    req.resume();
    req.on('end', () => res.end('ok'));
  }
);

assert.strictEqual(server.headersTimeout, 300);
assert.strictEqual(server.requestTimeout, 600);
assert.strictEqual(new http.Server().headersTimeout, 60000);
assert.strictEqual(new http.Server().requestTimeout, 300000);

server.listen(0, '127.0.0.1', async () => {
  const { port } = server.address();
  try {
    const complete = await exchange(port, ['GET / HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n'], 3000);
    assert.match(complete.data, /^HTTP\/1\.1 200 /);
    assert.strictEqual(handled, 1);

    const slowHeaders = await exchange(port, ['GET / HTTP/1.1\r\nHost: x\r\nX-Slow: '], 3000);
    assert.strictEqual(slowHeaders.closed, true);
    assert.match(slowHeaders.data, /^HTTP\/1\.1 408 /);
    assert.ok(slowHeaders.elapsed >= 250, `closed after ${slowHeaders.elapsed} ms`);
    assert.strictEqual(handled, 1);

    const silent = await exchange(port, [], 3000);
    assert.strictEqual(silent.closed, true);

    const slowBody = await exchange(port, ['POST / HTTP/1.1\r\nHost: x\r\nContent-Length: 10\r\n\r\nabc'], 3000);
    assert.strictEqual(slowBody.closed, true);
    assert.doesNotMatch(slowBody.data, /^HTTP\/1\.1 200 /);
    assert.strictEqual(handled, 2);

    const strayLine = await exchange(port, ['GET / HTTP/1.1\r\nHost: x\r\n\r\n\r\n'], 900);
    assert.match(strayLine.data, /^HTTP\/1\.1 200 /);
    assert.strictEqual(strayLine.closed, false, `closed after ${strayLine.elapsed} ms`);

    const after = await exchange(port, ['GET / HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n'], 3000);
    assert.match(after.data, /^HTTP\/1\.1 200 /);

    console.log('node http request timeouts test passed');
  } finally {
    server.close();
  }
});
