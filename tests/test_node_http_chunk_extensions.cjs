const assert = require('node:assert');
const http = require('node:http');
const net = require('node:net');

function send(port, extension) {
  return new Promise((resolve, reject) => {
    const socket = net.connect(port, '127.0.0.1', () => {
      socket.write('POST / HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\nTransfer-Encoding: chunked\r\n\r\n');
      socket.write(`5${extension}\r\nhello\r\n0\r\n\r\n`);
    });
    let data = '';
    socket.on('data', chunk => (data += chunk));
    socket.on('close', () => resolve(data));
    socket.on('error', reject);
  });
}

const bodies = [];
const server = http.createServer((req, res) => {
  let body = '';
  req.on('data', chunk => (body += chunk));
  req.on('end', () => {
    bodies.push(body);
    res.end('ok');
  });
});

server.listen(0, '127.0.0.1', async () => {
  const { port } = server.address();
  try {
    assert.match(await send(port, ''), /^HTTP\/1\.1 200 /);
    assert.match(await send(port, ';name=value'), /^HTTP\/1\.1 200 /);
    assert.match(await send(port, ';a=' + 'x'.repeat(8000)), /^HTTP\/1\.1 200 /);
    assert.deepStrictEqual(bodies, ['hello', 'hello', 'hello']);

    const rejected = await send(port, ';a=' + 'x'.repeat(40000));
    assert.match(rejected, /^HTTP\/1\.1 413 /);
    assert.strictEqual(bodies.length, 3);

    console.log('node http chunk extensions test passed');
  } finally {
    server.close();
  }
});
