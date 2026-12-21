const assert = require('node:assert/strict');
const path = require('node:path');
const os = require('node:os');
const fs = require('node:fs');
const { fork, spawn, spawnSync } = require('node:child_process');
const net = require('node:net');

const childPath = path.join(__dirname, 'fixtures', 'fork_ipc_child.cjs');

function once(emitter, event) {
  return new Promise(resolve => emitter.once(event, (...args) => resolve(args)));
}

function nextMessage(child) {
  return once(child, 'message').then(([message]) => message);
}

async function roundTrip() {
  const child = fork(childPath, ['echo']);
  const events = [];
  child.on('disconnect', () => events.push('disconnect'));
  child.on('exit', code => events.push(`exit:${code}`));
  const closed = once(child, 'close').then(() => events.push('close'));

  assert.equal(child.connected, true);
  assert.equal(typeof child.channel.ref, 'function');
  assert.equal(child.stdout, null);
  assert.equal(child.stdio.length, 4);
  assert.equal(child.stdio[3], null);

  const payload = { text: 'é\n"quoted" ', list: [1, null, true, 1.5], nested: { deep: ['x'] } };
  assert.equal(child.send(payload), true);
  assert.deepEqual(await nextMessage(child), { echo: payload });

  const large = 'ü'.repeat(200000) + 'end';
  child.send(large);
  assert.deepEqual(await nextMessage(child), { echo: large });

  child.send({ cmd: 'NODE_FORK_IPC_TEST', value: 1 });
  assert.deepEqual(await nextMessage(child), { internal: { cmd: 'NODE_FORK_IPC_TEST', value: 1 } });

  const received = [];
  const burstDone = new Promise(resolve => {
    const onMessage = message => {
      if (message === 'burst-done') {
        child.off('message', onMessage);
        resolve();
      } else received.push(message);
    };
    child.on('message', onMessage);
  });
  child.send('burst');
  await burstDone;
  assert.deepEqual(received, Array.from({ length: 1000 }, (_, i) => i));

  let sendCallbackArg;
  child.send('callback', error => { sendCallbackArg = error; });
  await nextMessage(child);
  assert.equal(sendCallbackArg, null);

  child.send('bye');
  await closed;
  assert.deepEqual(events, ['disconnect', 'exit:0', 'close']);
  assert.equal(child.connected, false);

  const closedError = await new Promise(resolve => {
    assert.equal(child.send('late', resolve), false);
  });
  assert.equal(closedError.code, 'ERR_IPC_CHANNEL_CLOSED');

  const disconnectError = await new Promise(resolve => {
    child.once('error', resolve);
    child.disconnect();
  });
  assert.equal(disconnectError.code, 'ERR_IPC_DISCONNECTED');
}

async function childEnvironment() {
  const cwd = fs.realpathSync(os.tmpdir());
  const child = fork(childPath, ['info', 'a b', 'c'], {
    cwd,
    env: { ...process.env, FORK_IPC_TEST: 'env-ok' },
    silent: true,
  });

  assert.notEqual(child.stdout, null);
  const info = await nextMessage(child);
  await once(child, 'exit');

  assert.deepEqual(info, {
    argv: ['a b', 'c'],
    env: 'env-ok',
    cwd,
    channelFd: null,
    connected: true,
    channelRef: 'function',
  });
}

async function optionsInPlaceOfArgs() {
  const child = fork(childPath, { stdio: ['ignore', 'ignore', 'inherit', 'ipc'] });
  const [code] = await once(child, 'exit');
  assert.equal(code, 0);
}

async function listenerKeepsChildAlive() {
  const child = fork(childPath, ['listen']);
  let exited = false;
  child.on('exit', () => { exited = true; });

  await new Promise(resolve => setTimeout(resolve, 300));
  assert.equal(exited, false);

  child.disconnect();
  const [code] = await once(child, 'exit');
  assert.equal(code, 0);
}

async function spawnWithIpcSlot() {
  const child = spawn(process.execPath, [childPath, 'info'], { stdio: ['ignore', 'inherit', 'inherit', 'ipc'] });
  assert.equal(typeof child.send, 'function');
  const info = await nextMessage(child);
  assert.equal(info.connected, true);
  await once(child, 'close');
}

async function plainSpawnHasNoChannel() {
  const child = spawn(process.execPath, [childPath, 'plain']);
  assert.equal(child.connected, false);
  assert.equal(child.send, undefined);

  let output = '';
  child.stdout.on('data', chunk => { output += chunk; });
  await once(child, 'close');
  assert.deepEqual(JSON.parse(output), { send: 'undefined', connected: null });
}

async function failedSpawnKeepsSendCallable() {
  const child = fork(childPath, { execPath: path.join(os.tmpdir(), 'fork-ipc-missing-binary') });
  const spawnError = once(child, 'error');
  const closed = once(child, 'close');
  assert.equal(typeof child.send, 'function');
  const [error] = await spawnError;
  assert.equal(error.code, 'ENOENT');
  await closed;
}

function validation() {
  assert.throws(() => fork(childPath, ['x'], { stdio: ['pipe', 'pipe', 'pipe'] }), { code: 'ERR_CHILD_PROCESS_IPC_REQUIRED' });
  assert.throws(() => fork(childPath, 'x'), { code: 'ERR_INVALID_ARG_TYPE' });
  assert.throws(() => fork(42), { code: 'ERR_INVALID_ARG_TYPE' });
  assert.throws(() => fork(childPath, [], { serialization: 'nope' }), { code: 'ERR_INVALID_ARG_VALUE' });
  assert.throws(() => spawn('true', [], { stdio: ['pipe', 'pipe', 'pipe', 'ipc', 'ipc'] }), { code: 'ERR_IPC_ONE_PIPE' });
  assert.throws(() => spawnSync('true', [], { stdio: ['pipe', 'pipe', 'pipe', 'ipc'] }), { code: 'ERR_IPC_SYNC_FORK' });

  const child = fork(childPath, ['listen']);
  assert.throws(() => child.send(undefined), { code: 'ERR_MISSING_ARGS' });
  assert.throws(() => child.send(Symbol('x')), { code: 'ERR_INVALID_ARG_TYPE' });
  assert.throws(() => child.send(() => {}), { code: 'ERR_INVALID_ARG_TYPE' });
  assert.throws(() => child.send(1n), { code: 'ERR_INVALID_ARG_TYPE' });
  assert.throws(() => child.send('x', {}), { code: 'ERR_INVALID_HANDLE_TYPE' });
  assert.throws(() => child.send('x', undefined, 5), { code: 'ERR_INVALID_ARG_TYPE' });
  assert.throws(() => child.send({ big: 1n }), TypeError);
  child.disconnect();
  return once(child, 'exit');
}

async function advancedSerialization() {
  const child = fork(childPath, ['advanced'], { serialization: 'advanced' });
  const circular = { name: 'circular' };
  circular.self = circular;

  const send = async value => {
    child.send(value);
    return nextMessage(child);
  };

  let reply = await send(new Map([[1, new Set(['a'])], ['big', 2n ** 80n]]));
  assert.equal(reply.tag, '[object Map]');
  assert.deepEqual([...reply.back.get(1)], ['a']);
  assert.equal(reply.back.get('big'), 2n ** 80n);

  reply = await send(Buffer.from('héllo'));
  assert.equal(reply.buffer, true);
  assert.equal(reply.back.toString(), 'héllo');

  reply = await send(new Float64Array([1.5, -2.5]));
  assert.deepEqual([...reply.back], [1.5, -2.5]);
  assert.equal(reply.tag, '[object Float64Array]');

  reply = await send({ when: new Date(86400000), missing: undefined, pattern: /x+/gi, nan: NaN });
  assert.equal(reply.back.when.getTime(), 86400000);
  assert.equal('missing' in reply.back, true);
  assert.equal(String(reply.back.pattern), '/x+/gi');
  assert.equal(Number.isNaN(reply.back.nan), true);

  reply = await send(circular);
  assert.equal(reply.back.self, reply.back);

  const large = 'ü'.repeat(150000);
  reply = await send(large);
  assert.equal(reply.back, large);

  child.send('bye');
  const [code] = await once(child, 'exit');
  assert.equal(code, 0);
}

function request(port, payload) {
  return new Promise((resolve, reject) => {
    const socket = net.connect(port, '127.0.0.1');
    let data = '';
    if (payload) socket.write(payload);
    socket.on('data', chunk => { data += chunk; });
    socket.on('error', reject);
    socket.on('close', () => resolve(data));
  });
}

function listen(server) {
  return new Promise(resolve => server.listen(0, '127.0.0.1', () => resolve(server.address().port)));
}

async function handlePassing(serialization) {
  const child = fork(childPath, ['handles'], { serialization });

  const shared = net.createServer(socket => socket.end('from-parent'));
  const sharedPort = await listen(shared);
  child.send('server', shared);
  assert.deepEqual(await nextMessage(child), { got: 'server', server: true, port: sharedPort });

  await new Promise(resolve => shared.close(resolve));
  assert.equal(await request(sharedPort), 'from-child');
  assert.equal(await request(sharedPort), 'from-child');

  let nextId = 0;
  const messages = [];
  child.on('message', message => messages.push(message));

  const front = net.createServer({ pauseOnConnect: true }, socket => {
    const id = ++nextId;
    assert.equal(child.send({ kind: 'socket', id }, socket), id === 1);
    child.send('plain');
  });

  const frontPort = await listen(front);
  const replies = await Promise.all([request(frontPort, 'a\n'), request(frontPort, 'b\n'), request(frontPort, 'c\n')]);
  assert.deepEqual(replies.map(reply => reply.replace(/:\d$/, '')).sort(), ['echo:a', 'echo:b', 'echo:c']);
  assert.deepEqual(replies.map(reply => reply.slice(-1)).sort(), ['1', '2', '3']);

  while (messages.length < 6) await nextMessage(child);
  assert.equal(messages.filter(message => message.got === 'socket' && message.socket).length, 3);
  assert.equal(messages.filter(message => message.got === 'plain' && message.handle).length, 3);
  await new Promise(resolve => front.close(resolve));

  const kept = net.createServer({ pauseOnConnect: true }, socket => {
    child.send({ kind: 'socket', id: 9 }, socket, { keepOpen: true });
    socket.write('parent-first|', () => socket.destroy());
  });
  const keptPort = await listen(kept);
  assert.equal(await request(keptPort, 'k\n'), 'parent-first|echo:k:9');
  await new Promise(resolve => kept.close(resolve));

  child.send('bye');
  const [code] = await once(child, 'exit');
  assert.equal(code, 0);
}

async function spawnFailureOrdering() {
  const child = spawn(path.join(os.tmpdir(), 'fork-ipc-missing-binary'));
  const order = [];
  child.on('error', () => order.push('error'));
  child.on('close', () => order.push('close'));
  process.nextTick(() => order.push('tick'));
  await new Promise(resolve => setImmediate(resolve));
  assert.deepEqual(order, ['error', 'tick']);
  await once(child, 'close');
}

(async () => {
  await roundTrip();
  await advancedSerialization();
  await handlePassing('json');
  await handlePassing('advanced');
  await spawnFailureOrdering();
  await childEnvironment();
  await optionsInPlaceOfArgs();
  await listenerKeepsChildAlive();
  await spawnWithIpcSlot();
  await plainSpawnHasNoChannel();
  await failedSpawnKeepsSendCallable();
  await validation();
  console.log('child_process fork ipc ok');
})().catch(error => {
  console.error(error);
  process.exit(1);
});
