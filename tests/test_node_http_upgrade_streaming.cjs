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

async function connectUpgrade(server, secure, length) {
  const upgrade = new Promise(resolve => {
    server.on('upgrade', (req, socket, head) => resolve({ req, socket, head }));
  });
  await new Promise(resolve => server.listen(0, host, resolve));

  const { port } = server.address();
  const client = secure ? tls.connect({ host, port, servername: 'localhost', ca }) : net.connect(port, host);
  client.write(headers(length));

  const { req, socket, head } = await upgrade;
  assert.strictEqual(req.complete, false);
  assert.strictEqual(head.length, 0);
  return { client, req, socket };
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

  const payload = Buffer.alloc(2 * 1024 * 1024, 97);
  const { client, req, socket } = await connectUpgrade(server, secure, payload.length);

  try {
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
    assert.strictEqual(socket.read(), null);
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
    socket.destroy();
    await new Promise(resolve => server.close(resolve));
  }
}

async function waitForBackpressure(req) {
  while (!req.complete && req.readableLength < req.readableHighWaterMark) await delay(5);
  assert.strictEqual(req.complete, false);
}

async function checkUnreadBody(secure, mode) {
  const server = secure ? https.createServer({ key, cert }) : http.createServer();
  const length = mode === 'read' ? 512 * 1024 : 5;
  const { client, req, socket } = await connectUpgrade(server, secure, length);
  const ended = once(req, 'end');
  let tail = '';

  function readTail() {
    let chunk;
    while ((chunk = socket.read()) !== null) tail += chunk;
  }

  try {
    if (mode === 'data') socket.on('data', chunk => { tail += chunk; });
    if (mode === 'readable') socket.on('readable', readTail);

    client.write(Buffer.concat([Buffer.alloc(length, 97), Buffer.from('TAIL')]));

    if (mode === 'read') {
      await waitForBackpressure(req);
      assert.strictEqual(socket.read(), null);
    }

    await ended;
    assert.strictEqual(req.complete, true);
    assert.strictEqual(req.readableLength, 0);

    if (mode === 'read') {
      while (socket.readableLength < 4) await delay(5);
      readTail();
    }

    const fin = once(socket, 'end');
    client.end();
    await fin;
    assert.strictEqual(tail, 'TAIL');
  } finally {
    client.destroy();
    socket.destroy();
    await new Promise(resolve => server.close(resolve));
  }
}

async function checkPartialRead(secure, mode) {
  const server = secure ? https.createServer({ key, cert }) : http.createServer();
  const length = 512 * 1024;
  const { client, req, socket } = await connectUpgrade(server, secure, length);
  const ended = once(req, 'end');
  const frame = Promise.withResolvers();
  let poll;

  function readFrame() {
    const chunk = socket.read(5);
    if (chunk !== null) frame.resolve(chunk);
  }

  try {
    client.write(Buffer.concat([Buffer.alloc(length, 97), Buffer.from('TAIL')]));
    await waitForBackpressure(req);

    socket.unshift(Buffer.from('A'));
    assert.strictEqual(socket.readableLength, 1);

    if (mode === 'readable') socket.on('readable', readFrame);
    else poll = setInterval(readFrame, 5);

    const chunk = await frame.promise;
    await ended;
    assert.strictEqual(chunk.toString(), 'ATAIL');
    assert.strictEqual(req.complete, true);
    assert.strictEqual(req.readableLength, 0);
  } finally {
    clearInterval(poll);
    client.destroy();
    socket.destroy();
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
  for (const secure of [false, true]) {
    await checkStreaming(secure);
    await checkUnreadBody(secure, 'data');
    await checkUnreadBody(secure, 'readable');
    await checkUnreadBody(secure, 'read');
    await checkPartialRead(secure, 'read');
    await checkPartialRead(secure, 'readable');
  }

  await checkDeferredLimit();
  await checkUpgradeTimeout();
  clearTimeout(guard);
  console.log('node-http:streaming-upgrade:ok');
})().catch(error => {
  console.error(error);
  process.exit(1);
});
