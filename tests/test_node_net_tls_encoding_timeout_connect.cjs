const assert = require('node:assert');
const { spawn } = require('node:child_process');
const fs = require('node:fs');
const https = require('node:https');
const net = require('node:net');
const path = require('node:path');
const tls = require('node:tls');

const fixture = (name) => fs.readFileSync(path.join(__dirname, 'fixtures', 'tls', name));
const serverOptions = { key: fixture('server-key.pem'), cert: fixture('server-cert.pem') };
const ca = fixture('ca-cert.pem');

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const listen = (server) => new Promise((resolve) => server.listen(0, '127.0.0.1', () => resolve(server.address().port)));
const closeServer = (server) => new Promise((resolve) => server.close(() => resolve()));

function readAll(stream) {
  return new Promise((resolve, reject) => {
    const chunks = [];
    stream.on('data', (c) => chunks.push(Buffer.isBuffer(c) ? c : Buffer.from(c)));
    stream.on('end', () => resolve(Buffer.concat(chunks)));
    stream.on('error', reject);
  });
}

let finished = false;
process.on('exit', () => assert.strictEqual(finished, true, 'test stalled before finishing'));

async function testNetWriteEndEncodings() {
  // 1. write/end with hex, base64, latin1, utf8, Buffer+hex (ignores encoding), and end(cb)
  {
    let received;
    const server = net.createServer((sock) => {
      received = readAll(sock);
      sock.on('end', () => sock.end());
    });
    const port = await listen(server);
    const client = net.connect(port, '127.0.0.1');
    await new Promise((r) => client.once('connect', r));

    client.write('6869fffe', 'hex');
    client.write('aGk=', 'base64');
    client.write('\u00fe\u00ff', 'latin1');
    client.write(Buffer.from('6869'), 'hex'); // Buffer ignores encoding -> raw ASCII "6869"
    let endCbCalled = false;
    client.end('6162', 'hex', () => { endCbCalled = true; });

    await new Promise((r) => client.once('close', r));
    const buf = await received;
    const expected = Buffer.concat([
      Buffer.from('6869fffe', 'hex'),
      Buffer.from('aGk=', 'base64'),
      Buffer.from([0xfe, 0xff]),
      Buffer.from('6869', 'utf8'),
      Buffer.from('6162', 'hex'),
    ]);
    assert.strictEqual(buf.toString('hex'), expected.toString('hex'));
    assert.strictEqual(endCbCalled, true);
    await closeServer(server);
  }

  // 2. write() with encoding BEFORE connect completes, plus end(cb) without payload
  {
    let received;
    const server = net.createServer((sock) => {
      received = readAll(sock);
      sock.on('end', () => sock.end());
    });
    const port = await listen(server);
    const client = net.connect(port, '127.0.0.1');
    client.write('deadbeef', 'hex');
    let endCb = false;
    client.end(() => { endCb = true; });
    await new Promise((r) => client.once('close', r));
    assert.strictEqual((await received).toString('hex'), 'deadbeef');
    assert.strictEqual(endCb, true);
    await closeServer(server);
  }

  // 3. Unknown encoding throws ERR_UNKNOWN_ENCODING on net.Socket
  {
    const server = net.createServer((sock) => sock.resume());
    const port = await listen(server);
    const client = net.connect(port, '127.0.0.1');
    await new Promise((r) => client.once('connect', r));

    assert.throws(() => client.write('hi', 'bogus-enc'), { code: 'ERR_UNKNOWN_ENCODING' });
    assert.throws(() => client.end('hi', 'bogus-enc'), { code: 'ERR_UNKNOWN_ENCODING' });
    assert.throws(() => client.write(Buffer.from('hi'), 'bogus-enc'), { code: 'ERR_UNKNOWN_ENCODING' });
    assert.throws(() => client.write('hi', 123), { code: 'ERR_UNKNOWN_ENCODING' });

    client.destroy();
    await new Promise((r) => client.once('close', r));
    await closeServer(server);
  }
}

async function testTlsWriteEndEncodings() {
  // 1. Both client & server TLSSocket write/end encodings + pre-connect write + Buffer ignores encoding
  {
    let serverReceived;
    const server = tls.createServer(serverOptions, (sock) => {
      serverReceived = readAll(sock);
      sock.write('6869fffe', 'hex');
      sock.write(Buffer.from('6869'), 'hex');
      sock.end('6162', 'hex');
    });
    const port = await listen(server);

    const client = tls.connect({ host: '127.0.0.1', port, servername: 'localhost', ca });
    client.on('error', assert.ifError);
    // Write before handshake completes
    client.write('deadbeef', 'hex');
    client.write('aGk=', 'base64');
    client.write(Buffer.from('6869'), 'hex');
    let endCb = false;
    client.end('cafebabe', 'hex', () => { endCb = true; });

    const clientReceived = await readAll(client);
    await new Promise((r) => client.once('close', r));
    await sleep(20);

    const expectedClient = Buffer.concat([
      Buffer.from('6869fffe', 'hex'),
      Buffer.from('6869', 'utf8'),
      Buffer.from('6162', 'hex'),
    ]);
    const expectedServer = Buffer.concat([
      Buffer.from('deadbeef', 'hex'),
      Buffer.from('aGk=', 'base64'),
      Buffer.from('6869', 'utf8'),
      Buffer.from('cafebabe', 'hex'),
    ]);
    assert.strictEqual(clientReceived.toString('hex'), expectedClient.toString('hex'));
    assert.strictEqual((await serverReceived).toString('hex'), expectedServer.toString('hex'));
    assert.strictEqual(endCb, true);
    await closeServer(server);
  }

  // 2. Unknown encoding throws ERR_UNKNOWN_ENCODING on TLSSocket
  {
    const server = tls.createServer(serverOptions, (sock) => sock.resume());
    const port = await listen(server);
    const client = tls.connect({ host: '127.0.0.1', port, servername: 'localhost', ca });
    await new Promise((r) => client.once('secureConnect', r));

    assert.throws(() => client.write('hi', 'bogus-enc'), { code: 'ERR_UNKNOWN_ENCODING' });
    assert.throws(() => client.end('hi', 'bogus-enc'), { code: 'ERR_UNKNOWN_ENCODING' });
    assert.throws(() => client.write(Buffer.from('hi'), 'bogus-enc'), { code: 'ERR_UNKNOWN_ENCODING' });
    assert.throws(() => client.write('hi', 123), { code: 'ERR_UNKNOWN_ENCODING' });

    client.destroy();
    await new Promise((r) => client.once('close', r));
    await closeServer(server);
  }
}

async function testTlsSocketTimeout() {
  // 1. Fires once when idle, resets on activity, setTimeout(0) disables, no timeout after close
  {
    const server = tls.createServer(serverOptions, (sock) => {
      sock.on('data', (d) => sock.write(d));
    });
    const port = await listen(server);

    // Idle firing + single-shot while idle
    const client1 = tls.connect({ host: '127.0.0.1', port, servername: 'localhost', ca });
    await new Promise((r) => client1.once('secureConnect', r));
    let timeouts = 0;
    let cbCount = 0;
    client1.on('timeout', () => { timeouts++; });
    client1.setTimeout(50, () => { cbCount++; });
    assert.strictEqual(client1.timeout, 50);
    await sleep(160);
    assert.strictEqual(timeouts, 1, 'idle TLSSocket should emit timeout once');
    assert.strictEqual(cbCount, 1, 'setTimeout callback should run once');

    // Activity re-arms the idle timer
    client1.write('ping');
    await new Promise((r) => client1.once('data', r));
    await sleep(110);
    assert.strictEqual(timeouts, 2, 'activity should re-arm TLSSocket timeout');

    // setTimeout(0) disables timer
    client1.setTimeout(0);
    assert.strictEqual(client1.timeout, 0);
    client1.write('ping2');
    await new Promise((r) => client1.once('data', r));
    await sleep(110);
    assert.strictEqual(timeouts, 2, 'setTimeout(0) should disable TLSSocket timeout');

    client1.destroy();
    await new Promise((r) => client1.once('close', r));

    // Close before deadline suppresses timeout
    const client2 = tls.connect({ host: '127.0.0.1', port, servername: 'localhost', ca });
    await new Promise((r) => client2.once('secureConnect', r));
    let afterClose = 0;
    client2.setTimeout(50, () => { afterClose++; });
    client2.destroy();
    await new Promise((r) => client2.once('close', r));
    await sleep(100);
    assert.strictEqual(afterClose, 0, 'closed TLSSocket must not emit timeout');

    await closeServer(server);
  }

  // 2. TLSSocket timeout timer must be unref'd (does not keep process alive by itself)
  {
    const server = tls.createServer(serverOptions, (sock) => sock.resume());
    const port = await listen(server);

    const script = `
      const fs = require('node:fs');
      const tls = require('node:tls');
      const ca = fs.readFileSync(${JSON.stringify(path.join(__dirname, 'fixtures', 'tls', 'ca-cert.pem'))});
      const c = tls.connect({ host: '127.0.0.1', port: ${port}, servername: 'localhost', ca }, () => {
        c.setTimeout(10000);
        c.unref();
      });
    `;
    const started = Date.now();
    const res = await new Promise((resolve, reject) => {
      const child = spawn(process.execPath, ['-e', script], { stdio: ['ignore', 'pipe', 'pipe'] });
      let stderr = '';
      child.stderr.on('data', (d) => { stderr += d; });
      const killer = setTimeout(() => {
        child.kill('SIGKILL');
        reject(new Error(`TLSSocket timeout timer kept process alive (>3000ms): ${stderr}`));
      }, 3000);
      child.on('exit', (code, signal) => {
        clearTimeout(killer);
        resolve({ code, signal, stderr });
      });
    });
    const elapsed = Date.now() - started;
    assert.strictEqual(res.code, 0, `child failed (signal=${res.signal}): ${res.stderr}`);
    assert.ok(elapsed < 2000, `TLSSocket timeout timer kept process alive (${elapsed}ms)`);
    await closeServer(server);
  }

  // 3. https.Server timeout fires on idle HTTPS socket, while upgraded wss socket is unaffected
  {
    let serverTimeouts = 0;
    const server = https.createServer(serverOptions, (req, res) => {
      res.end('ok');
    });
    server.setTimeout(70, (sock) => {
      serverTimeouts++;
      sock.destroy();
    });
    server.on('upgrade', (req, sock) => {
      sock.write('HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n\r\n');
      sock.on('data', (d) => {
        if (d.toString() === 'ping') sock.write('pong');
      });
    });
    const port = await listen(server);

    // Idle HTTPS connection hits server.timeout
    const idle = tls.connect({ host: '127.0.0.1', port, servername: 'localhost', ca });
    await new Promise((r) => idle.once('close', r));
    assert.strictEqual(serverTimeouts, 1, 'idle HTTPS socket should trigger server.timeout');

    // Upgraded WSS connection stays alive past server.timeout
    const upgraded = tls.connect({ host: '127.0.0.1', port, servername: 'localhost', ca });
    await new Promise((r) => upgraded.once('secureConnect', r));
    upgraded.write('GET /ws HTTP/1.1\r\nHost: localhost\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n\r\n');
    const hdr = await new Promise((r) => upgraded.once('data', r));
    assert.ok(hdr.toString().startsWith('HTTP/1.1 101'));
    await sleep(160);
    assert.strictEqual(serverTimeouts, 1, 'upgraded WSS socket must not trigger server.timeout');
    upgraded.write('ping');
    const pong = await new Promise((r) => upgraded.once('data', r));
    assert.strictEqual(pong.toString(), 'pong');
    upgraded.destroy();
    await new Promise((r) => upgraded.once('close', r));
    await closeServer(server);
  }
}

async function testTlsRejectUnauthorized() {
  const server = tls.createServer(serverOptions, (sock) => {
    sock.end('hello-tls');
  });
  const port = await listen(server);

  async function expectRejected(label, opts) {
    let connected = false;
    let err = null;
    await new Promise((resolve) => {
      const c = tls.connect({ host: '127.0.0.1', port, servername: 'localhost', ...opts });
      c.on('secureConnect', () => { connected = true; c.destroy(); });
      c.on('error', (e) => { err = e; });
      c.on('close', resolve);
    });
    assert.strictEqual(connected, false, `${label}: untrusted cert must be rejected`);
    assert.ok(err instanceof Error, `${label}: expected error on untrusted cert`);
  }

  // Omitted, undefined, true, and non-false falsy values MUST all reject untrusted certs
  await expectRejected('omitted', {});
  await expectRejected('undefined', { rejectUnauthorized: undefined });
  await expectRejected('true', { rejectUnauthorized: true });
  await expectRejected('null', { rejectUnauthorized: null });
  await expectRejected('0', { rejectUnauthorized: 0 });
  await expectRejected('empty-string', { rejectUnauthorized: '' });

  // Explicit rejectUnauthorized: false connects with authorized === false and authorizationError set
  {
    const c = tls.connect({ host: '127.0.0.1', port, servername: 'localhost', rejectUnauthorized: false });
    c.on('error', assert.ifError);
    await new Promise((r) => c.once('secureConnect', r));
    assert.strictEqual(c.authorized, false);
    assert.strictEqual(c.authorizationError, 'UNABLE_TO_VERIFY_LEAF_SIGNATURE');
    const data = await readAll(c);
    assert.strictEqual(data.toString(), 'hello-tls');
  }

  // rejectUnauthorized: false still verifies, and reports the real outcome
  for (const [servername, authorized, authorizationError] of [
    ['localhost', true, null],
    ['wrong.example', false, 'ERR_TLS_CERT_ALTNAME_INVALID'],
  ]) {
    for (const trust of [{ ca }, { secureContext: tls.createSecureContext({ ca }) }]) {
      const c = tls.connect({ host: '127.0.0.1', port, servername, rejectUnauthorized: false, ...trust });
      c.on('error', assert.ifError);
      await new Promise((r) => c.once('secureConnect', r));
      assert.strictEqual(c.authorized, authorized, servername);
      assert.strictEqual(c.authorizationError, authorizationError, servername);
      await readAll(c);
    }
  }
  await expectRejected('wrong servername', { ca, servername: 'wrong.example' });

  // Never authorized before the handshake, or after a failed one
  for (const options of [{}, { ca }, { rejectUnauthorized: false }]) {
    const c = tls.connect({ host: '127.0.0.1', port, servername: 'localhost', ...options });
    assert.strictEqual(c.authorized, false);
    const rejected = await new Promise((r) => {
      c.once('secureConnect', () => r(false));
      c.once('error', () => r(true));
    });
    assert.strictEqual(rejected, Object.keys(options).length === 0);
    if (rejected) assert.strictEqual(c.authorized, false);
    else await readAll(c);
  }

  // Shared secureContext must NOT be mutated by rejectUnauthorized: false
  {
    const sharedCtx = tls.createSecureContext({});
    const c1 = tls.connect({
      host: '127.0.0.1',
      port,
      servername: 'localhost',
      secureContext: sharedCtx,
      rejectUnauthorized: false,
    });
    c1.on('error', assert.ifError);
    await new Promise((r) => c1.once('secureConnect', r));
    assert.strictEqual(c1.authorized, false);
    assert.ok(c1.authorizationError);
    await readAll(c1);

    // Subsequent default connection using the SAME sharedCtx must still reject
    await expectRejected('sharedContext-after-false', { secureContext: sharedCtx });
    // And a plain default connection must still reject
    await expectRejected('default-after-false', {});
  }

  await closeServer(server);
}

async function testTlsConnectTrailingUndefined() {
  const server = tls.createServer(serverOptions, (sock) => sock.end('ok'));
  const port = await listen(server);
  const opts = { host: '127.0.0.1', port, servername: 'localhost', ca };

  async function expectConnect(label, createSocket) {
    const c = createSocket();
    c.on('error', assert.ifError);
    await new Promise((r) => c.once('secureConnect', r));
    assert.strictEqual(c.authorized, true, `${label}: should be authorized`);
    const data = await readAll(c);
    assert.strictEqual(data.toString(), 'ok', `${label}: data mismatch`);
  }

  await expectConnect('(opts)', () => tls.connect(opts));
  await expectConnect('(opts, undefined)', () => tls.connect(opts, undefined));
  await expectConnect('(opts, undefined, undefined)', () => tls.connect(opts, undefined, undefined));
  await expectConnect('(port, host, opts, undefined)', () => tls.connect(port, '127.0.0.1', { servername: 'localhost', ca }, undefined));
  await expectConnect('(port, opts, undefined)', () => tls.connect(port, { host: '127.0.0.1', servername: 'localhost', ca }, undefined));
  await expectConnect('(opts, null)', () => tls.connect(opts, null));
  await expectConnect('(port, host, opts) prefers opts.port', () => tls.connect(1, '127.0.0.1', opts));
  await expectConnect('(port, host, opts) prefers opts.host', () => tls.connect(port, '256.1.1.1', opts));

  await closeServer(server);
}

// A non-string encoding is rejected, and stringifying it must not reach a half-finished write
async function testNonStringEncodings() {
  const onSocket = (sock) => sock.on('error', () => {}).resume();
  for (const [server, connect, ready] of [
    [net.createServer(onSocket), (port) => net.connect(port, '127.0.0.1'), 'connect'],
    [
      tls.createServer(serverOptions, onSocket),
      (port) => tls.connect({ host: '127.0.0.1', port, servername: 'localhost', ca }),
      'secureConnect',
    ],
  ]) {
    const port = await listen(server);
    for (const method of ['write', 'end']) {
      for (const data of ['hello', Buffer.from('hello')]) {
        for (const open of [true, false]) {
          const c = connect(port);
          c.on('error', () => {});
          if (open) await new Promise((r) => c.once(ready, r));
          for (const encoding of [5, true, ['utf8']]) {
            assert.throws(() => c[method](data, encoding), { code: 'ERR_UNKNOWN_ENCODING' });
          }
          const hostile = { toString() { c.destroy(); return 'utf8'; } };
          assert.throws(() => c[method](data, hostile), { code: 'ERR_UNKNOWN_ENCODING' });
          c.destroy();
        }
      }
    }
    await closeServer(server);
  }
}

const netAndTls = () => [
  [(on) => net.createServer(on), (port, o) => net.connect({ host: '127.0.0.1', port, ...o }), 'connect'],
  [
    (on) => tls.createServer(serverOptions, on),
    (port, o) => tls.connect({ host: '127.0.0.1', port, servername: 'localhost', ca, ...o }),
    'secureConnect',
  ],
];

async function testInheritedRejectUnauthorized() {
  const server = tls.createServer(serverOptions, (s) => s.on('error', () => {}).resume());
  const port = await listen(server);
  const outcome = (...args) => new Promise((resolve) => {
    const c = tls.connect(...args);
    c.on('secureConnect', () => { resolve('connected'); c.destroy(); });
    c.on('error', () => resolve('rejected'));
  });
  Object.prototype.rejectUnauthorized = false;
  try {
    assert.strictEqual(await outcome({ host: '127.0.0.1', port }), 'rejected');
    assert.strictEqual(await outcome(port, '127.0.0.1', {}), 'rejected');
  } finally {
    delete Object.prototype.rejectUnauthorized;
  }
  assert.strictEqual(await outcome({ host: '127.0.0.1', port, rejectUnauthorized: false }), 'connected');
  await closeServer(server);
}

async function testEndWithoutDataCallsBack() {
  for (const [create, connect, ready] of netAndTls()) {
    const server = create((s) => { s.on('error', () => {}); s.resume(); s.on('end', () => s.end()); });
    const port = await listen(server);
    for (const args of [[undefined], [null], [null, 'utf8'], [undefined, undefined], ['']]) {
      const c = connect(port);
      c.on('error', assert.ifError);
      c.resume();
      await new Promise((r) => c.once(ready, r));
      await new Promise((r) => c.end(...args, r));
      c.destroy();
    }
    await closeServer(server);
  }
}

async function testSetTimeoutArguments() {
  for (const [create, connect, ready] of netAndTls()) {
    const server = create((s) => s.on('error', () => {}).resume());
    const port = await listen(server);
    const c = connect(port);
    c.on('error', () => {});
    await new Promise((r) => c.once(ready, r));
    const cb = () => assert.fail('removed timeout listener must not fire');
    c.setTimeout(50, cb);
    c.setTimeout(0, cb);
    assert.strictEqual(c.listenerCount('timeout'), 0);
    for (const bad of [-1, NaN, Infinity]) assert.throws(() => c.setTimeout(bad), { code: 'ERR_OUT_OF_RANGE' });
    for (const bad of ['10', undefined, null]) assert.throws(() => c.setTimeout(bad), { code: 'ERR_INVALID_ARG_TYPE' });
    await sleep(80);
    c.destroy();
    await closeServer(server);
  }
}

async function testTlsTimeoutOption() {
  const server = net.createServer((s) => s.on('error', () => {}).resume());
  const port = await listen(server);
  const c = tls.connect({ host: '127.0.0.1', port, ca, timeout: 50 });
  c.on('error', () => {});
  await new Promise((r) => c.once('timeout', r));
  c.destroy();
  await closeServer(server);
}

// A reader that is slower than the timeout, but never idle, must get everything
async function testTimeoutWhileWriteDrains() {
  const size = 24 * 1024 * 1024;
  for (const [create, connect] of netAndTls()) {
    let timeouts = 0;
    const server = create((s) => {
      s.on('error', () => {});
      s.setTimeout(700, () => { timeouts++; s.destroy(); });
      s.end(Buffer.alloc(size, 1));
    });
    const port = await listen(server);
    const c = connect(port);
    let received = 0;
    let unpaused = 0;
    c.on('error', () => {});
    c.on('data', (d) => {
      received += d.length;
      unpaused += d.length;
      if (unpaused < 1024 * 1024) return;
      unpaused = 0;
      c.pause();
      setTimeout(() => c.resume(), 50);
    });
    await new Promise((r) => c.once('close', r));
    assert.strictEqual(received, size);
    assert.strictEqual(timeouts, 0);
    await closeServer(server);
  }
}

// ... but a reader that stops altogether must still time out
async function testTimeoutWhenWriteStalls() {
  for (const [create, connect] of netAndTls()) {
    let fired;
    const timedOut = new Promise((r) => { fired = r; });
    const server = create((s) => {
      s.on('error', () => {});
      s.setTimeout(200, () => { s.destroy(); fired(); });
      s.write(Buffer.alloc(32 * 1024 * 1024, 1));
    });
    const port = await listen(server);
    const c = connect(port);
    c.on('error', () => {});
    c.once('data', () => c.pause());
    await timedOut;
    c.destroy();
    await closeServer(server);
  }
}

async function testDestroyWithQueuedWrite() {
  for (const [create, connect, ready] of netAndTls()) {
    const server = create((s) => { s.on('error', () => {}); s.pause(); });
    const port = await listen(server);
    const c = connect(port);
    const errors = [];
    const results = [];
    c.on('error', (e) => errors.push(e));
    await new Promise((r) => c.once(ready, r));
    c.write(Buffer.alloc(16 * 1024 * 1024), (e) => results.push(e?.code));
    c.write(Buffer.alloc(1024), (e) => results.push(typeof e?.code));
    await sleep(20);
    const closed = new Promise((r) => c.once('close', r));
    c.destroy();
    assert.strictEqual(await closed, false);
    await sleep(20);
    assert.deepStrictEqual(errors, []);
    if (ready === 'secureConnect') assert.deepStrictEqual(results, ['ECANCELED', 'string']);
    server.close();
  }
}

(async () => {
  await testDestroyWithQueuedWrite();
  await testInheritedRejectUnauthorized();
  await testEndWithoutDataCallsBack();
  await testSetTimeoutArguments();
  await testTlsTimeoutOption();
  await testTimeoutWhileWriteDrains();
  await testTimeoutWhenWriteStalls();
  await testNetWriteEndEncodings();
  await testNonStringEncodings();
  await testTlsWriteEndEncodings();
  await testTlsSocketTimeout();
  await testTlsRejectUnauthorized();
  await testTlsConnectTrailingUndefined();
  finished = true;
  console.log('PASS: net/tls encoding, TLSSocket timeout, rejectUnauthorized, tls.connect trailing undefined');
})().catch((err) => {
  console.error(err);
  process.exit(1);
});
