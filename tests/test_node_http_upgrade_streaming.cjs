const assert = require('node:assert/strict');
const fs = require('node:fs');
const http = require('node:http');
const https = require('node:https');
const net = require('node:net');
const path = require('node:path');
const { Duplex } = require('node:stream');
const tls = require('node:tls');

const host = '127.0.0.1';
const fixture = name => fs.readFileSync(path.join(__dirname, 'fixtures', 'tls', name));
const cert = fixture('server-cert.pem');
const key = fixture('server-key.pem');
const ca = fixture('ca-cert.pem');
const once = (target, event) => new Promise(resolve => target.once(event, resolve));
const delay = ms => new Promise(resolve => setTimeout(resolve, ms));

function headers(length) {
  return 'POST / HTTP/1.1\r\nHost: localhost\r\nConnection: Upgrade\r\nUpgrade: test\r\n' +
    'Content-Length: ' + length + '\r\n\r\n';
}

async function checkStreaming(secure) {
  let optionReads = 0;
  const options = {
    allowHalfOpen: secure,
    get shouldUpgradeCallback() {
      optionReads++;
      return req => req.url === '/';
    }
  };
  const server = secure ? https.createServer(Object.assign(options, { key, cert })) : http.createServer(options);
  assert.strictEqual(optionReads, 1);
  assert.strictEqual(server.allowHalfOpen, true);

  let read;
  server.on('connection', socket => {
    const original = socket._read;
    read = function(size) { return original.call(this, size); };
    Object.defineProperty(socket, '_read', { value: read, configurable: false, writable: true });
  });

  const upgrade = new Promise(resolve => {
    server.once('upgrade', (req, socket, head) => resolve({ req, socket, head }));
  });
  await new Promise(resolve => server.listen(0, host, resolve));

  const { port } = server.address();
  const client = secure ? tls.connect({ host, port, servername: 'localhost', ca }) : net.connect(port, host);
  const payload = Buffer.alloc(2 * 1024 * 1024, 97);
  let peer;

  try {
    client.write(headers(payload.length));
    const { req, socket, head } = await upgrade;
    peer = socket;
    assert.strictEqual(req.complete, false);
    assert.strictEqual(head.length, 0);
    assert.strictEqual(socket._read, read);
    assert.strictEqual(socket.allowHalfOpen, true);

    req.pause();
    const readable = once(req, 'readable');
    let tail = '';
    socket.on('data', chunk => { tail += chunk; });
    const fin = once(socket, 'end');
    client.write(payload);
    client.end('TAIL');
    await readable;
    await delay(30);

    assert.ok(req.readableLength > 0);
    assert.ok(req.readableLength < payload.length);
    assert.ok(socket.bytesRead < payload.length);

    let received = 0;
    const ended = once(req, 'end');
    req.on('data', chunk => { received += chunk.length; });
    req.resume();
    await ended;
    await fin;

    assert.strictEqual(req.complete, true);
    assert.strictEqual(received, payload.length);
    assert.strictEqual(tail, 'TAIL');
    assert.strictEqual(socket._read, read);

    await delay(10);
    assert.strictEqual(socket.writable, true);
    const reply = once(client, 'data');
    socket.end('OK');
    assert.strictEqual((await reply).toString(), 'OK');
  } finally {
    client.destroy();
    peer?.destroy();
    await new Promise(resolve => server.close(resolve));
  }
}

async function checkDeferredLimit() {
  const server = http.createServer();
  server.on('upgrade', () => assert.fail('oversized deferred body was handed off'));

  let response = '';
  const socket = new Duplex({
    read() {},
    write(chunk, encoding, done) {
      response += chunk;
      done();
    }
  });

  server.emit('connection', socket);
  const finished = once(socket, 'finish');
  const limit = 1024 * 1024;
  socket.push(headers(limit + 1) + 'a');
  socket.push(Buffer.alloc(limit, 97));
  await finished;
  assert.match(response, /^HTTP\/1\.1 413 /);
  socket.destroy();
}

async function checkUpgradeTimeout() {
  const server = http.createServer({ requestTimeout: 100, headersTimeout: 100, connectionsCheckingInterval: 20 });
  const upgrade = new Promise(resolve => server.once('upgrade', (req, socket) => resolve(socket)));
  await new Promise(resolve => server.listen(0, host, resolve));

  const client = net.connect(server.address().port, host);
  client.on('error', () => {});
  client.resume();

  try {
    client.write(headers(8) + 'abc');
    const socket = await upgrade;
    const error = await once(socket, 'error');
    assert.strictEqual(error.code, 'ERR_HTTP_REQUEST_TIMEOUT');
  } finally {
    client.destroy();
    await new Promise(resolve => server.close(resolve));
  }
}

const guard = setTimeout(() => assert.fail('upgrade handoff stalled'), 10000);

(async () => {
  await checkStreaming(false);
  await checkStreaming(true);
  await checkDeferredLimit();
  await checkUpgradeTimeout();
  clearTimeout(guard);
  console.log('node-http:streaming-upgrade:ok');
})().catch(error => {
  console.error(error);
  process.exit(1);
});
