const assert = require('node:assert/strict');
const { AsyncLocalStorage } = require('node:async_hooks');
const fs = require('node:fs');
const net = require('node:net');
const path = require('node:path');
const tls = require('node:tls');

const fixture = name => fs.readFileSync(path.join(__dirname, 'fixtures', 'tls', name));
const host = '127.0.0.1';
const serverOptions = { key: fixture('server-key.pem'), cert: fixture('server-cert.pem') };
const clientOptions = { host, servername: 'localhost', ca: fixture('ca-cert.pem') };
const storage = new AsyncLocalStorage();

const listen = server => new Promise(resolve => server.listen(0, host, resolve));
const close = server => new Promise(resolve => server.close(resolve));
const once = (socket, event) => new Promise(resolve => socket.once(event, resolve));
const connectEvent = secure => secure ? 'secureConnect' : 'connect';

function connect(secure, port) {
  return secure ? tls.connect({ ...clientOptions, port }) : net.connect(port, host);
}

function record(events, label) {
  return err => {
    assert.ifError(err);
    events.push(label);
  };
}

async function exchange(secure, send, early = true) {
  const chunks = [];
  const { promise: finished, resolve: finish } = Promise.withResolvers();
  let serverEnds = 0;

  function onFinish(err) {
    assert.ifError(err);
    serverEnds++;
    finish();
  }

  function accept(socket) {
    socket.on('data', chunk => chunks.push(chunk));
    socket.on('end', () => socket.end(onFinish));
    socket.once('close', () => assert.strictEqual(serverEnds, 1));
  }

  const server = secure ? tls.createServer(serverOptions, accept) : net.createServer(accept);
  await listen(server);

  const client = connect(secure, server.address().port);
  const closed = once(client, 'close');
  client.on('error', assert.ifError);

  if (early) send(client);
  else client.once(connectEvent(secure), () => send(client));

  await Promise.all([closed, finished]);
  await close(server);

  assert.strictEqual(serverEnds, 1);
  return Buffer.concat(chunks);
}

async function checkWrites(secure) {
  const events = [];
  const invalid = () => events.push('invalid');
  const unknown = { code: 'ERR_UNKNOWN_ENCODING' };

  const received = await exchange(secure, client => {
    client.once(connectEvent(secure), () => events.push('connected'));

    assert.throws(() => client.write('x', 'bogus'), unknown);
    assert.throws(() => client.end('x', 'bogus'), unknown);
    assert.throws(() => client.write(Buffer.alloc(0), 'bogus'), unknown);
    assert.throws(() => client.write(null, invalid), { code: 'ERR_STREAM_NULL_VALUES' });
    assert.throws(() => client.write(undefined, invalid), { code: 'ERR_INVALID_ARG_TYPE' });

    client.write('', record(events, 'empty'));
    client.write('00ff', 'hex');
    client.write('YQ==', 'base64');
    client.write(Buffer.from('62'), 'hex');
    client.write(Buffer.from('c'), 'buffer');
    client.write('\ud800');
    client.write('\ud800', 'UTF-8');
    client.write('\ud800', '');
    client.end('é', 'latin1', record(events, 'end'));
    events.push('returned');
  });

  assert.strictEqual(received.toString('hex'), '00ff61363263efbfbdefbfbdefbfbde9');
  assert.deepStrictEqual(events, ['returned', 'connected', 'empty', 'end']);
}

async function checkCompletion(secure, early) {
  const events = [];
  const empty = early ? Buffer.alloc(0) : '';

  function completed(label, err) {
    assert.ifError(err);
    if (process.versions.ant) assert.strictEqual(storage.getStore(), label);
    events.push(label);
  }

  function send(client) {
    const onEnd = err => {
      completed('end', err);
      client.destroy();
    };

    storage.run('data', () => client.write('6162', 'hex', err => completed('data', err)));
    storage.run('empty', () => client.write(empty, err => completed('empty', err)));
    storage.run('end', () => client.end(onEnd));
    events.push('returned');
  }

  const received = await exchange(secure, send, early);

  assert.strictEqual(received.toString(), 'ab');
  assert.deepStrictEqual(events, ['returned', 'data', 'empty', 'end']);
}

async function checkQueuedWrites(secure, early) {
  const callbacks = [];
  const payload = Buffer.alloc(2 * 1024 * 1024, 'abcde');
  const sequence = Array.from({ length: 35 }, (_, i) => i);

  function send(client) {
    for (const i of sequence) client.write(Buffer.from([i]), record(callbacks, i));

    client.write(payload.toString('hex'), 'hex', record(callbacks, 'payload'));
    client.write('', record(callbacks, 'empty'));
    client.end(null, record(callbacks, 'end'));
    client.end(record(callbacks, 'again'));
  }

  const received = await exchange(secure, send, early);

  assert.deepStrictEqual(callbacks, [...sequence, 'payload', 'empty', 'end', 'again']);
  assert.ok(received.equals(Buffer.concat([Buffer.from(sequence), payload])));
}

async function checkFailure(secure) {
  const server = net.createServer();
  await listen(server);
  const { port } = server.address();
  await close(server);

  const client = connect(secure, port);
  const closed = once(client, 'close');
  const errors = [];

  client.on('error', err => assert.strictEqual(err.code, 'ECONNREFUSED'));
  client.write('61', 'hex', err => errors.push(err));
  client.write('', err => errors.push(err));
  client.end(err => errors.push(err));

  assert.strictEqual(errors.length, 0);
  await closed;

  assert.strictEqual(errors.length, 3);
  assert.ok(errors.every(err => err instanceof Error));
  assert.strictEqual(errors[2].code, 'ECONNREFUSED');
}

async function checkLookup() {
  const chunks = [];
  const server = net.createServer(socket => {
    socket.on('data', chunk => chunks.push(chunk));
    socket.on('end', () => socket.end());
  });
  await listen(server);

  function lookup(name, options, done) {
    if (options.all) setImmediate(done, null, [{ address: host, family: 4 }]);
    else setImmediate(done, null, host, 4);
  }

  const client = net.connect({ host: 'local.test', port: server.address().port, lookup });
  const closed = once(client, 'close');

  client.end('6162', 'hex', assert.ifError);
  await closed;
  await close(server);

  assert.strictEqual(Buffer.concat(chunks).toString(), 'ab');
}

async function checkLookupFailure(deferred) {
  const failure = new Error('lookup failed');
  const errors = [];
  const writes = [];
  const ends = [];

  function lookup(name, options, done) {
    if (deferred) setImmediate(done, failure);
    else done(failure);
  }

  function onEnd(err) {
    if (process.versions.ant) assert.strictEqual(storage.getStore(), 'failed end');
    ends.push(err);
  }

  const client = net.connect({ host: 'local.test', port: 80, lookup });
  const closed = once(client, 'close');

  client.once('error', err => errors.push(err));
  client.write('61', 'hex', err => writes.push(err));
  storage.run('failed end', () => client.end('x', onEnd));

  assert.strictEqual(errors.length + ends.length + writes.length, 0);
  await closed;
  await new Promise(resolve => setImmediate(resolve));

  assert.strictEqual(errors.length, 1);
  assert.strictEqual(errors[0], failure);
  assert.strictEqual(writes.length, 1);
  assert.ok(writes[0] instanceof Error);
  assert.strictEqual(ends.length, 1);
  assert.strictEqual(ends[0], failure);
}

async function checkRepeatedEnd(secure) {
  const events = [];
  const { promise: afterClose, resolve } = Promise.withResolvers();

  function send(client) {
    client.end(err => {
      assert.ifError(err);
      events.push('first');
      client.end(error => events.push(error?.code));
    });

    client.end(record(events, 'second'));
    events.push('returned');
  }

  await exchange(secure, client => {
    client.once('close', () => client.end(resolve));
    client.once(connectEvent(secure), () => send(client));
  });

  assert.deepStrictEqual(events, ['returned', 'first', 'second', 'ERR_STREAM_ALREADY_FINISHED']);
  assert.strictEqual((await afterClose).code, 'ERR_STREAM_ALREADY_FINISHED');
}

async function checkAbortedEnd(secure, chunk) {
  const failure = new Error('explicit destroy');
  const errors = [];
  const ends = [];
  const writes = [];
  const repeated = [];

  const server = net.createServer(socket => socket.destroy());
  await listen(server);

  const client = connect(secure, server.address().port);
  const closed = once(client, 'close');

  client.on('error', err => {
    errors.push(err);
    if (err === failure) client.destroy();
  });

  client.write('a', err => writes.push(err));
  client.end(err => ends.push(err));

  if (chunk === undefined) client.destroy(failure);
  else client.end(chunk, err => repeated.push(err));

  await closed;
  await close(server);

  assert.strictEqual(errors.length, 1);
  assert.strictEqual(ends.length, 1);
  assert.strictEqual(writes.length, 1);

  if (chunk === undefined) {
    assert.strictEqual(errors[0], failure);
    assert.strictEqual(ends[0], failure);
    assert.strictEqual(writes[0].code, 'ERR_SOCKET_CLOSED_BEFORE_CONNECTION');
    return;
  }

  assert.strictEqual(errors[0].code, 'ERR_STREAM_WRITE_AFTER_END');
  assert.strictEqual(repeated.length, 1);
  assert.strictEqual(repeated[0].code, 'ERR_STREAM_WRITE_AFTER_END');
}

const timeout = setTimeout(() => {
  throw new Error('socket encoding test timed out');
}, 5000);

(async () => {
  for (const secure of [false, true]) {
    await checkWrites(secure);
    await checkCompletion(secure, true);
    await checkCompletion(secure, false);
    await checkQueuedWrites(secure, true);
    await checkQueuedWrites(secure, false);
    await checkFailure(secure);
    await checkRepeatedEnd(secure);
    await checkAbortedEnd(secure);
    await checkAbortedEnd(secure, '');
    await checkAbortedEnd(secure, Buffer.alloc(0));
  }

  await checkLookup();
  await checkLookupFailure(false);
  await checkLookupFailure(true);

  clearTimeout(timeout);
  console.log('PASS');
})().catch(err => {
  console.error(err);
  process.exit(1);
});
