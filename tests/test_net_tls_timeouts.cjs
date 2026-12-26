const assert = require('node:assert/strict');
const fs = require('node:fs');
const net = require('node:net');
const path = require('node:path');
const tls = require('node:tls');

const host = '127.0.0.1';
const fixture = name => fs.readFileSync(path.join(__dirname, 'fixtures', 'tls', name));
const serverOptions = { key: fixture('server-key.pem'), cert: fixture('server-cert.pem') };
const clientOptions = { host, servername: 'localhost', ca: fixture('ca-cert.pem') };
const listen = server => new Promise(resolve => server.listen(0, host, resolve));
const close = server => new Promise(resolve => server.close(resolve));
const once = (socket, event) => new Promise(resolve => socket.once(event, resolve));
const delay = ms => new Promise(resolve => setTimeout(resolve, ms));
const payload = Buffer.alloc(8 * 1024 * 1024);

async function checkThrowingOptions() {
  const server = net.createServer(socket => {
    socket.destroy();
    assert.fail('tls.connect opened a socket after an option getter threw');
  });

  await listen(server);
  const { port } = server.address();

  for (const key of ['timeout', 'rejectUnauthorized']) {
    const failure = new Error(key);
    const options = { host, port, get [key]() { throw failure; } };

    assert.throws(() => tls.connect(options), err => err === failure);
    assert.throws(() => tls.connect(port, options), err => err === failure);
    assert.throws(() => tls.connect(port, host, options), err => err === failure);
  }

  const failure = new Error('protocol');
  const protocols = ['h2'];
  Object.defineProperty(protocols, 0, { get() { throw failure; } });

  assert.throws(() => tls.connect({ host, port, ALPNProtocols: protocols }), err => err === failure);
  assert.throws(() => tls.createServer({ ...serverOptions, ALPNProtocols: protocols }), err => err === failure);

  for (const key of ['ca', 'key', 'cert']) {
    const options = { get [key]() { throw failure; } };
    assert.throws(() => tls.createSecureContext(options), err => err === failure);
  }

  await delay(50);
  await close(server);
}

async function checkPendingLookup() {
  const options = { host: 'pending.test', port: 80, lookup() {} };
  const sockets = [
    net.connect({ ...options, timeout: 100 }),
    new net.Socket().setTimeout(100).connect(options),
    net.connect(options).setTimeout(100),
  ];

  const guard = setTimeout(() => assert.fail('stalled lookup did not time out'), 175);
  const timeouts = sockets.map(socket => once(socket, 'timeout'));
  sockets[2].write('x');

  await Promise.all(timeouts);
  clearTimeout(guard);
  for (const socket of sockets) socket.destroy();
}

async function checkEarlyCancellation(secure) {
  const server = net.createServer(socket => socket.destroy());
  await listen(server);

  const { port } = server.address();
  const socket = secure ? tls.connect({ ...clientOptions, port }) : net.connect(port, host);
  const closed = once(socket, 'close');
  const cause = new Error('destroyed');
  const results = [];

  socket.on('error', err => assert.strictEqual(err, cause));
  socket.write('');
  socket.write('buffered', err => results.push(err));
  socket.end(err => results.push(err));
  socket.destroy(cause);

  await closed;
  await close(server);

  assert.strictEqual(results.length, 2);
  for (const error of results) assert.strictEqual(error, cause);
}

async function withPair(secure, check) {
  const { promise: accepted, resolve: accept } = Promise.withResolvers();
  const server = secure ? tls.createServer(serverOptions, accept) : net.createServer(accept);
  await listen(server);

  const { port } = server.address();
  const client = secure ? tls.connect({ ...clientOptions, port }) : net.connect(port, host);
  await once(client, secure ? 'secureConnect' : 'connect');

  const peer = await accepted;
  peer.on('error', () => {});
  peer.pause();
  try {
    await check(client, peer);
  } finally {
    client.destroy();
    peer.destroy();
    await close(server);
  }
}

function checkTimeoutArguments(socket) {
  for (const duration of [0.5, 1.75, 2 ** 31]) {
    socket.setTimeout(duration, undefined);
    assert.strictEqual(socket.timeout, duration);
  }

  socket.setTimeout(0);
  for (const callback of [null, false, 'invalid', {}]) {
    assert.throws(() => socket.setTimeout(100, callback), { code: 'ERR_INVALID_ARG_TYPE' });
    assert.throws(() => socket.setTimeout(0, callback), { code: 'ERR_INVALID_ARG_TYPE' });
  }
}

async function checkWriteCompletion(socket, peer) {
  checkTimeoutArguments(socket);

  const timeout = once(socket, 'timeout');
  socket.setTimeout(300);
  const { promise: written, resolve } = Promise.withResolvers();
  let pending = true;
  socket.write(payload, err => {
    pending = false;
    resolve(err);
  });

  await delay(150);
  assert.ok(pending, 'write drained before the peer resumed');
  peer.resume();

  assert.ifError(await written);
  const completed = Date.now();
  await timeout;
  assert.ok(Date.now() - completed >= 225, 'write completion did not restart the idle timer');
}

async function checkStalledWrite(socket) {
  let completed = false;
  socket.write(payload, err => { completed = !err; });

  const timeout = once(socket, 'timeout');
  socket.setTimeout(100);

  const writer = setInterval(() => socket.write('queued'), 30);
  const guard = setTimeout(() => assert.fail('buffered writes kept a stalled socket alive'), 700);

  await timeout;
  clearInterval(writer);
  clearTimeout(guard);
  assert.strictEqual(completed, false);
}

async function checkCancellation(socket, cause) {
  const errors = [];
  const results = [];
  const closed = once(socket, 'close');
  socket.on('error', err => errors.push(err));

  socket.write(payload, err => results.push(err));
  socket.write('', err => results.push(err));
  socket.write('buffered', err => results.push(err));
  socket.end(err => results.push(err));

  await delay(10);
  assert.strictEqual(results.length, 0);
  socket.destroy(cause);
  await closed;

  assert.strictEqual(results.length, 4);
  assert.strictEqual(results[0].code, 'ECANCELED');
  assert.deepStrictEqual(errors, cause ? [cause] : []);

  for (const error of results.slice(1)) {
    if (cause) assert.strictEqual(error, cause);
    else assert.strictEqual(error.code, 'ECANCELED');
  }
}

const guard = setTimeout(() => assert.fail('socket timeout tests stalled'), 10000);

(async () => {
  await checkThrowingOptions();
  await checkPendingLookup();

  for (const secure of [false, true]) {
    await checkEarlyCancellation(secure);
    await withPair(secure, checkWriteCompletion);
    await withPair(secure, checkStalledWrite);
    await withPair(secure, socket => checkCancellation(socket));
    await withPair(secure, socket => checkCancellation(socket, new Error('destroyed')));
  }

  clearTimeout(guard);
  console.log('PASS');
})().catch(err => {
  console.error(err);
  process.exit(1);
});
