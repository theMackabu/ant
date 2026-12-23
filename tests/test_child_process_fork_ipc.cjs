const assert = require('node:assert/strict');
const path = require('node:path');
const os = require('node:os');
const fs = require('node:fs');
const { fork, spawn, spawnSync } = require('node:child_process');
const net = require('node:net');
const { pathToFileURL } = require('node:url');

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
    child.send({ kind: 'socket', id }, socket);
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
    assert.equal(child.send({ kind: 'socket', id: 9 }, socket, { keepOpen: true }), true);
    assert.equal(child.send('plain'), true);
    assert.equal(child.send('plain'), false);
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

const openFds = () => fs.readdirSync('/dev/fd').length;

async function manyStdioEntries() {
  const stdio = Array(200).fill('ignore');
  stdio[100] = 'pipe';
  stdio[199] = 'ipc';
  const before = openFds();

  const child = fork(childPath, ['many-stdio'], { stdio });
  assert.equal(child.stdio.length, 200);
  assert.equal(child.stdio.filter(Boolean).length, 1);
  child.stdio[100].end('through slot 100');
  assert.equal(await nextMessage(child), 'through slot 100');
  await once(child, 'close');

  const missing = spawn('/no/such/binary', { stdio: Array(100).fill('pipe') });
  await once(missing, 'error');
  await new Promise(resolve => setTimeout(resolve, 50));
  assert.equal(openFds(), before);

  const sync = spawnSync(process.execPath, ['-p', '1'], { stdio: ['ignore', 'pipe', ...Array(298).fill('ignore')] });
  assert.equal(sync.stdout.toString(), '1\n');
  assert.equal(sync.output.length, 300);
}

async function modulePathTypes() {
  for (const modulePath of [pathToFileURL(childPath), Buffer.from(childPath)]) {
    const child = fork(modulePath, ['info', 'x']);
    assert.deepEqual((await nextMessage(child)).argv, ['x']);
    await once(child, 'exit');
  }
  assert.throws(() => fork(new URL('http://localhost/x.js')), TypeError);
}

async function onceListenersDrainInbox() {
  const child = fork(childPath, ['late']);
  const first = await nextMessage(child);
  assert.equal(first, 'ready');
  child.send({ cmd: 'NODE_' });
  child.send('second');
  child.send('third');
  assert.deepEqual(await nextMessage(child), [{ cmd: 'NODE_' }, 'second', 'third']);
  await once(child, 'exit');
}

function run(command, args) {
  return new Promise(resolve => {
    const child = spawn(command, args, { stdio: ['ignore', 'pipe', 'inherit'] });
    let output = '';
    child.stdout.on('data', chunk => { output += chunk; });
    child.on('close', code => resolve({ code, output: output.trim() }));
  });
}

async function evalParentForksModule() {
  const source = `if (process.env.FORK_EVAL_RAN) console.log('expression reran');
    else { process.env.FORK_EVAL_RAN = '1';
      require('node:child_process').fork(${JSON.stringify(childPath)}, ['plain-argv']); }`;
  const spellings = [
    ['-e', source], [`-e${source}`], ['-p', `${source};''`], ['-pe', `${source};''`],
    ...['--e', '--ev', '--eva', '--eval'].flatMap(flag => [[`${flag}=${source}`], [flag, source]]),
  ];
  const results = await Promise.all(spellings.map(args => run(process.execPath, args)));
  for (const { code, output } of results) {
    assert.equal(code, 0);
    assert.equal(output.includes('expression reran'), false);
    assert.equal(output.includes('plain-argv []'), true);
  }
  const inherited = await run(process.execPath, ['--jitless', `--ev=${source}`]);
  assert.equal(inherited.output, 'plain-argv ["--jitless"]');
  const worker = `new (require('node:worker_threads').Worker)(${JSON.stringify(source)}, { eval: true })`;
  const nested = await run(process.execPath, ['--jitless', `--ev=${worker}`]);
  assert.equal(nested.output, 'plain-argv ["--jitless"]');
  const explicit = `require('node:child_process').fork(${JSON.stringify(childPath)}, ['plain-argv'], { execArgv: ['--jitless'] })`;
  const overridden = await run(process.execPath, ['--ev', explicit]);
  assert.equal(overridden.output, 'plain-argv ["--jitless"]');
}

async function editedExecArgv() {
  const forkEdited = edit => run(process.execPath, ['-e', `if (process.env.FORK_EVAL_RAN) throw new Error('reran');
    process.env.FORK_EVAL_RAN = '1'; ${edit};
    require('node:child_process').fork(${JSON.stringify(childPath)}, ['plain-argv']);`]);
  const edits = [
    ["process.execArgv.unshift('--jitless', '--pending-deprecation')", '["--jitless","--pending-deprecation"]'],
    ["process.execArgv.push('--jitless')", '["--jitless"]'],
    ["process.execArgv = ['--jitless']", '["--jitless"]'],
    ["process.execArgv = ['--jitless', '--pending-deprecation']", '["--jitless","--pending-deprecation"]'],
    ['process.execArgv = []', '[]'],
  ];
  await Promise.all(edits.map(async ([edit, expected]) => assert.equal((await forkEdited(edit)).output, `plain-argv ${expected}`, edit)));
}

function envOptionsRejectEval() {
  for (const options of ['-e 1', '--ev=1', '-p 1', '--print=1', '-p', '-e', '--repl', '--jitless -e 1']) {
    const { status, stdout, stderr } = spawnSync(process.execPath, [childPath, 'plain-argv'], {
      env: { ...process.env, ANT_OPTIONS: options }, encoding: 'utf8',
    });
    assert.equal(status, 1, options);
    assert.equal(stdout, '', options);
    assert.match(stderr, /not allowed in ANT_OPTIONS/, options);
  }
}

async function heldMessageThrows() {
  const parent = handler => `const seen = [];
    ${handler}
    const child = require('node:child_process').fork(${JSON.stringify(childPath)}, ['early']);
    setTimeout(() => child.on('message', message => {
      if (message < 2) throw new Error('held ' + message);
      seen.push(message);
      child.send('bye');
    }), 200);
    child.on('exit', () => console.log(JSON.stringify(seen)));`;

  const handled = await run(process.execPath, ['-e', parent("process.on('uncaughtException', error => seen.push(error.message));")]);
  assert.deepEqual(JSON.parse(handled.output), ['held 0', 'held 1', 2]);

  const { status, stdout, stderr } = spawnSync(process.execPath, ['-e', parent('')], { encoding: 'utf8' });
  assert.equal(status, 1);
  assert.equal(stdout, '');
  assert.match(stderr, /held 0/);
}

const connections = server => new Promise(resolve => server.getConnections((error, count) => resolve(error ? error.code : count)));

async function hold(child, server, port) {
  const client = net.connect(port, '127.0.0.1').on('error', () => {}).resume();
  const [socket] = await once(server, 'connection');
  const send = () => {
    child.send({ kind: 'socket', id: 1 }, socket);
    return nextMessage(child);
  };
  const release = () => {
    const closed = once(client, 'close');
    client.write('x\n');
    return closed;
  };
  return { send, release };
}

async function closeWaitsForLateSends() {
  const child = fork(childPath, ['handles']);
  const server = net.createServer({ pauseOnConnect: true });
  const port = await listen(server);

  const first = await hold(child, server, port);
  await first.send();
  await first.release();
  const second = await hold(child, server, port);

  let closed = false;
  const done = new Promise(resolve => server.close(() => { closed = true; resolve(); }));
  await second.send();
  await new Promise(resolve => setTimeout(resolve, 100));
  assert.equal(closed, false);
  assert.equal(await connections(server), 1);
  await second.release();
  await done;
  assert.equal(await connections(server), 0);
  child.send('bye');
  await once(child, 'exit');
}

async function exitForgetsSockets() {
  const child = fork(childPath, ['leak-channel']);
  const server = net.createServer({ pauseOnConnect: true });
  const port = await listen(server);
  const held = await hold(child, server, port);
  await held.send();

  let disconnected = false;
  child.on('disconnect', () => { disconnected = true; });
  const gone = once(child, 'close');
  child.send('exit');
  await once(child, 'exit');
  assert.equal(await connections(server), 0);
  await new Promise(resolve => server.close(resolve));
  assert.equal(disconnected, false);
  await gone;
}

async function throwingSendCallbacks() {
  const source = `const seen = [];
    process.on('uncaughtException', error => seen.push(error.message));
    const child = require('node:child_process').fork(${JSON.stringify(childPath)}, ['echo']);
    for (let i = 0; i < 3; i++) child.send(i, () => { throw new Error('callback ' + i); });
    child.send('bye');
    child.on('exit', () => console.log(JSON.stringify(seen)));`;
  const { output } = await run(process.execPath, ['-e', source]);
  assert.deepEqual(JSON.parse(output), ['callback 0', 'callback 1', 'callback 2']);
}

async function countsMatchTheirQueries() {
  const child = fork(childPath, ['handles']);
  const server = net.createServer({ pauseOnConnect: true });
  const port = await listen(server);
  const first = await hold(child, server, port);
  await first.send();
  const second = await hold(child, server, port);

  const done = new Promise(resolve => server.close(resolve));
  await new Promise(resolve => setTimeout(resolve, 50));
  child.send('drop');
  for (const until = Date.now() + 100; Date.now() < until;);

  const recount = await new Promise(resolve => server.getConnections(() => {
    const held = second.send();
    const counted = connections(server);
    resolve(Promise.all([counted, held]));
  }));
  assert.equal(recount[0], 1);
  await second.release();
  await done;
  child.send('bye');
  await once(child, 'exit');
}

async function reentrantSend() {
  const child = fork(childPath, ['handles']);
  const server = net.createServer({ pauseOnConnect: true });
  const port = await listen(server);
  const sockets = [];
  server.on('connection', socket => sockets.push(socket));
  const clients = [await hold(child, server, port), await hold(child, server, port)];

  const before = openFds();
  let nested = false;
  const received = once(child, 'message');
  child.send({ kind: 'socket', id: 1, toJSON() {
    if (!nested) child.send({ kind: 'socket', id: 2 }, sockets[0]);
    nested = true;
    return { kind: 'socket', id: 1 };
  } }, sockets[1]);
  await received;
  await Promise.all(clients.map(client => client.release()));
  await new Promise(resolve => server.close(resolve));
  await new Promise(resolve => setTimeout(resolve, 50));
  const released = clients.length + sockets.length + 1;
  assert.equal(before - openFds(), released);
  child.send('bye');
  await once(child, 'exit');
}

async function lifecycleAcrossRuntimes() {
  const parent = path.join(__dirname, 'fixtures', 'fork_ipc_lifecycle_parent.cjs');
  const node = spawnSync('node', ['--version']).status === 0 ? 'node' : null;
  if (!node) console.log('node not found: skipping mixed-runtime ipc checks');

  const pairs = [[process.execPath, process.execPath]];
  if (node) pairs.push([process.execPath, node], [node, process.execPath]);
  const runs = pairs.flatMap(pair => ['json', 'advanced'].map(mode => [...pair, mode]));

  await Promise.all(runs.map(async ([from, to, mode]) => {
    const { code, output } = await run(from, [parent, to, mode]);
    const label = `${path.basename(from)} -> ${path.basename(to)} (${mode})`;
    assert.equal(code, 0, label);
    assert.deepEqual(JSON.parse(output), {
      late: [1, 2, 3],
      connections: [2, 1, 0],
      replies: [[0, 2], [1, 2], [2, 2]],
      disconnected: ['ERR_CHILD_CLOSED_BEFORE_REPLY', 'ERR_CHILD_CLOSED_BEFORE_REPLY', 1],
      order: ['release', 'closed'],
      crash: ['ERR_CHILD_CLOSED_BEFORE_REPLY', 'closed'],
    }, label);
  }));
}

(async () => {
  await roundTrip();
  await advancedSerialization();
  await modulePathTypes();
  await onceListenersDrainInbox();
  await evalParentForksModule();
  await editedExecArgv();
  envOptionsRejectEval();
  await heldMessageThrows();
  await throwingSendCallbacks();
  if (process.platform !== 'win32') {
    await manyStdioEntries();
    await handlePassing('json');
    await handlePassing('advanced');
    await lifecycleAcrossRuntimes();
    await closeWaitsForLateSends();
    await exitForgetsSockets();
    await reentrantSend();
    await countsMatchTheirQueries();
  }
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
