const assert = require('node:assert');
const { AsyncLocalStorage } = require('node:async_hooks');
const { exec, execFile, spawn, spawnSync } = require('node:child_process');
const fs = require('node:fs');
const http = require('node:http');
const net = require('node:net');

const host = '127.0.0.1';

function firstUse() {
  let storage;
  const seen = [];
  const server = net.createServer(socket => {
    storage ??= new AsyncLocalStorage();
    seen.push(storage.getStore());
    storage.enterWith('connection');
    socket.end();
  });
  server.on('connection', () => {
    assert.strictEqual(storage.getStore(), 'connection');
    if (seen.length === 4) finish(seen, Array(4).fill(undefined));
  });
  server.listen(0, host, () => {
    for (let i = 0; i < 4; i++) net.connect(server.address().port, host).resume();
  });
}

function pairedEvents(create, first, second) {
  const storage = new AsyncLocalStorage();
  const resource = storage.run('parent', create);
  const seen = [];
  resource.on(first, () => {
    seen.push(storage.getStore());
    storage.enterWith('changed');
  });
  resource.on(second, () => {
    seen.push(storage.getStore());
    finish(seen, ['parent', 'changed']);
  });
}

function pipeline(retry) {
  const storage = new AsyncLocalStorage();
  const seen = [];
  const server = http.createServer((req, res) => {
    seen.push(storage.getStore());
    storage.enterWith('request');
    res.end('ok');
  });
  const expected = retry ? 'listening' : undefined;
  server.on('connection', socket => {
    assert.strictEqual(storage.getStore(), expected);
    socket.on('data', () => {
      assert.notStrictEqual(storage.getStore(), 'request');
      if (seen.length === 2) finish(seen, [expected, expected]);
    });
  });

  function listen() {
    server.listen(0, host, () => {
      if (retry) assert.throws(() => storage.run('rejected', () => server.listen(0, host)));
      const client = net.connect(server.address().port, host, () => {
        client.write('GET / HTTP/1.1\r\nHost: localhost\r\n\r\n'.repeat(2));
      });
      client.resume();
    });
  }
  if (retry) storage.run('listening', listen);
  else {
    listen();
    storage.enterWith('late');
  }
}

function firstThrow(nested = false) {
  let storage;
  process.once('uncaughtException', error => {
    assert.strictEqual(error.message, 'first');
    finish(storage.getStore(), 'throwing');
  });
  const server = net.createServer(() => {
    storage = new AsyncLocalStorage();
    storage.enterWith('throwing');
    const fail = () => { throw new Error('first'); };
    if (nested) storage.run('inner', fail);
    else fail();
  });
  server.listen(0, host, () => net.connect(server.address().port, host));
}

function firstPause() {
  const { Readable } = require('node:stream');
  const stream = new Readable({ read() {} });
  let storage;
  stream.on('pause', () => {
    storage = new AsyncLocalStorage();
    storage.enterWith('paused');
  });
  stream.pause();
  finish(storage.getStore(), 'paused');
}

function firstReadlineEvent(event) {
  const { PassThrough } = require('node:stream');
  const rl = require('node:readline').createInterface({ input: new PassThrough() });
  let storage;
  rl.on(event, () => {
    storage = new AsyncLocalStorage();
    storage.enterWith('x');
  });
  if (event === 'line') rl.write('first\n');
  else rl.close();
  const current = storage.getStore();
  setTimeout(() => finish([current, storage.getStore()], ['x', 'x']), 2);
}

function nestedReadlineInConnection() {
  const { PassThrough } = require('node:stream');
  const { createInterface } = require('node:readline');
  let storage;
  const seen = [];
  const server = net.createServer(socket => {
    seen.push(storage?.getStore());
    const rl = createInterface({ input: new PassThrough() });
    rl.on('close', () => {
      storage ??= new AsyncLocalStorage();
      storage.enterWith('inner');
    });
    rl.close();
    seen.push(storage.getStore());
    socket.end();
  });
  server.on('connection', () => {
    seen.push(storage.getStore());
    if (seen.length === 6)
      finish(seen, [undefined, 'inner', 'inner', undefined, 'inner', 'inner']);
  });
  server.listen(0, host, () => {
    for (let i = 0; i < 2; i++) net.connect(server.address().port, host).resume();
  });
}

function synchronousSocketEvent() {
  const storage = new AsyncLocalStorage();
  const server = net.createServer(socket => {
    const seen = [];
    socket.on('pause', () => {
      seen.push(storage.getStore());
      storage.enterWith('listener');
    });
    storage.run('caller', () => {
      socket.pause();
      seen.push(storage.getStore());
    });
    seen.push(storage.getStore());
    finish(seen, ['caller', 'listener', 'listen']);
  });
  storage.run('listen', () => server.listen(0, host, () => net.connect(server.address().port, host)));
}

function closeListeners(storage, start, expected) {
  const seen = [];
  const resource = storage.run('start', () => start(() => {
    seen.push(storage.getStore());
    storage.enterWith('callback');
  }));
  resource.prependListener('close', () => {
    seen.push(storage.getStore());
    storage.enterWith('first');
  });
  resource.on('close', () => finish([...seen, storage.getStore()], [expected, 'first', 'callback']));
}

function firstExecFile() {
  let storage;
  const child = execFile(process.execPath, ['--version'], () => {
    storage = new AsyncLocalStorage();
    storage.enterWith('callback');
  });
  child.on('close', () => finish(storage.getStore(), 'callback'));
}

function lateExec() {
  const seen = [];
  const child = execFile(process.execPath, ['--version'], () => {
    seen.push(storage.getStore());
    storage.enterWith('callback');
  });
  const storage = new AsyncLocalStorage();
  storage.enterWith('late');
  child.on('close', () => finish([...seen, storage.getStore()], [undefined, 'callback']));
}

function serverClose(protocol, mode) {
  const secure = protocol === 'tls';
  const storage = new AsyncLocalStorage();
  const tls = require('node:tls');
  const fixture = name => fs.readFileSync(__dirname + '/fixtures/tls/' + name + '.pem');
  const server = secure
    ? tls.createServer({ key: fixture('server-key'), cert: fixture('server-cert') })
    : net.createServer();
  if (mode === 'inactive') {
    return closeListeners(storage, cb => server.close(error => {
      assert.strictEqual(error.code, 'ERR_SERVER_NOT_RUNNING');
      cb();
    }), 'start');
  }
  storage.run('listen', () => server.listen(0, host, () => {
    if (mode === 'idle') return closeListeners(storage, cb => server.close(cb), 'start');
    server.once(secure ? 'secureConnection' : 'connection', socket => {
      socket.on('close', () => storage.enterWith('socket'));
      if (mode === 'destroy') {
        closeListeners(storage, cb => server.close(cb), 'destroy');
        storage.run('destroy', () => socket.destroy());
      } else {
        closeListeners(storage, cb => server.close(cb), secure ? 'listen' : undefined);
        socket.end();
      }
    });
    const port = server.address().port;
    const client = secure
      ? tls.connect({ host, port, servername: 'localhost', ca: fixture('ca-cert') })
      : net.connect(port, host);
    client.resume();
  }));
}

function firstStreamEvent(readable) {
  const { Readable, Writable } = require('node:stream');
  const stream = readable ? Readable.from(['x']) : new Writable({ write(c, e, done) { done(); } });
  let storage;
  stream.on(readable ? 'end' : 'finish', () => {
    storage = new AsyncLocalStorage();
    storage.enterWith('first');
  });
  stream.on('close', () => finish(storage.getStore(), 'first'));
  if (readable) stream.resume();
  else stream.end('x');
}

function disableRoot() {
  const { MessageChannel } = require('node:worker_threads');
  const storage = new AsyncLocalStorage();
  const other = new AsyncLocalStorage();
  storage.enterWith('root');
  other.enterWith('other');
  const { port1, port2 } = new MessageChannel();
  const seen = [];
  port1.on('message', () => {
    seen.push(storage.getStore());
    assert.strictEqual(other.getStore(), seen.length === 3 ? undefined : 'other');
    storage.disable();
    if (seen.length === 2) other.disable();
    if (seen.length === 3) finish(seen, ['root', undefined, undefined]);
    else port2.postMessage(1);
  });
  port2.postMessage(1);
}

function nestedDisable() {
  const { MessageChannel } = require('node:worker_threads');
  const a = new AsyncLocalStorage();
  const b = new AsyncLocalStorage();
  a.enterWith('root');
  const { port1, port2 } = new MessageChannel();
  port1.on('message', n => {
    if (n === 2) finish(a.getStore(), 'root');
    b.run('inner', () => a.disable());
    assert.strictEqual(a.getStore(), undefined);
    port2.postMessage(2);
  });
  port2.postMessage(1);
}

function portClose() {
  const { MessageChannel } = require('node:worker_threads');
  const storage = new AsyncLocalStorage();
  storage.enterWith('root');
  const a = new MessageChannel();
  const b = new MessageChannel();
  a.port1.on('close', () => {
    storage.enterWith('closed');
    b.port2.postMessage(1);
  });
  b.port1.on('message', () => finish(storage.getStore(), 'root'));
  a.port1.close();
}

function portCreation() {
  const { MessageChannel } = require('node:worker_threads');
  const storage = new AsyncLocalStorage();
  const { port1, port2 } = storage.run('created', () => new MessageChannel());
  port1.on('message', () => {
    assert.strictEqual(storage.getStore(), 'created');
    storage.enterWith('message');
    port1.close();
  });
  port1.on('close', () => finish(storage.getStore(), 'created'));
  storage.enterWith('late');
  port2.postMessage(1);
}

function transferredPort(sync) {
  const { MessageChannel, receiveMessageOnPort } = require('node:worker_threads');
  const storage = new AsyncLocalStorage();
  const receiver = storage.run('receiver', () => new MessageChannel());
  const sent = storage.run('sender', () => new MessageChannel());
  function use(port) {
    port.on('message', () => finish(storage.getStore(), sync ? 'poll' : undefined));
    sent.port2.postMessage('go');
  }
  if (!sync) receiver.port1.on('message', port => {
    assert.strictEqual(storage.getStore(), 'receiver');
    use(port);
  });
  receiver.port2.postMessage(sent.port1, [sent.port1]);
  storage.enterWith('late');
  if (sync) storage.run('poll', () => use(receiveMessageOnPort(receiver.port1).message));
}

function workerMessagePort() {
  const { Worker } = require('node:worker_threads');
  const storage = new AsyncLocalStorage();
  storage.enterWith('startup');
  process.once('workerMessage', port => {
    assert.strictEqual(storage.getStore(), 'startup');
    port.on('message', () => finish(storage.getStore(), undefined));
  });
  new Worker(`
    const { MessageChannel, postMessageToThread } = require('node:worker_threads');
    const { port1, port2 } = new MessageChannel();
    port2.postMessage('go');
    postMessageToThread(0, port1, [port1]);
  `, { eval: true });
}

function dnsPromise() {
  const storage = new AsyncLocalStorage();
  storage.enterWith('startup');
  process.once('unhandledRejection', error => {
    assert.strictEqual(error.code, 'ENOTFOUND');
    finish(storage.getStore(), 'lookup');
  });
  storage.run('lookup', () => require('node:dns').promises.lookup('invalid host name'));
}

function lateStore(schedule) {
  let storage;
  schedule(() => finish(storage.getStore(), undefined));
  storage = new AsyncLocalStorage();
  storage.enterWith('late');
}

function readLine(done) {
  require('node:readline').createInterface({ input: process.stdin }).once('line', done);
}

function watchFile(done) {
  const file = require('node:path').join(require('node:os').tmpdir(), 'ant-watch-context-' + process.pid);
  fs.writeFileSync(file, 'a');
  fs.watchFile(file, { interval: 20 }, () => {
    fs.unwatchFile(file);
    fs.unlinkSync(file);
    done();
  });
  setTimeout(() => fs.writeFileSync(file, 'abcd'), 100);
}

function registerSource(mode, register) {
  const storage = new AsyncLocalStorage();
  const start = () => register(() => finish(storage.getStore(), 'S'));
  if (mode === 'timer') return setTimeout(() => storage.run('S', start), 5);
  if (mode === 'run') return storage.run('S', start);
  storage.enterWith('S');
  start();
}

function firstGzip() {
  const zlib = require('node:zlib');
  let storage;
  const seen = [];
  let ended = 0;
  for (let i = 0; i < 4; i++) {
    const stream = zlib.createGzip();
    stream.on('data', () => {
      storage ??= new AsyncLocalStorage();
      seen.push(storage.getStore());
      storage.enterWith(seen.length);
    });
    stream.on('end', () => {
      if (++ended !== 4) return;
      assert.ok(seen.length >= 4);
      finish(seen, Array(seen.length).fill(undefined));
    });
    stream.end('x');
  }
}

function handoff(duplex) {
  const { Duplex } = require('node:stream');
  const storage = new AsyncLocalStorage();
  const seen = [];
  const server = storage.run('created', () => http.createServer((req, res) => {
    seen.push(storage.getStore());
    storage.enterWith(req.url);
    res.end('ok');
    if (seen.length === 3) finish(seen, ['manual', 'manual', 'manual']);
  }));
  const attach = socket => storage.run('manual', () => server.emit('connection', socket));
  const send = write => {
    const get = 'GET / HTTP/1.1\r\nHost: localhost\r\n\r\n';
    storage.run('first', () => write(Buffer.from(get + get)));
    setImmediate(() => storage.run('later', () => write(Buffer.from(get))));
  };
  if (duplex) {
    const socket = new Duplex({ read() {}, write(chunk, encoding, done) { done(); } });
    attach(socket);
    send(chunk => socket.push(chunk));
  } else {
    const listener = net.createServer(attach);
    listener.listen(0, host, () => {
      const client = net.connect(listener.address().port, host, () => send(chunk => client.write(chunk)));
      client.resume();
    });
  }
}

function finish(seen, expected) {
  assert.deepStrictEqual(seen, expected);
  console.log('ok');
  process.exit(0);
}

const cases = {
  firstUse,
  firstThrow,
  firstRunThrow: () => firstThrow(true),
  firstExecFile,
  firstPause,
  nestedFirstEmit: () => setTimeout(() => firstReadlineEvent('close'), 2),
  startupFirstEmit: () => firstReadlineEvent('close'),
  firstReadlineWrite: () => firstReadlineEvent('line'),
  nestedReadlineInConnection,
  synchronousSocketEvent,
  netClose: () => serverClose('net', 'idle'),
  tlsClose: () => serverClose('tls', 'idle'),
  netDrainClose: () => serverClose('net', 'destroy'),
  tlsDrainClose: () => serverClose('tls', 'destroy'),
  netEndClose: () => serverClose('net', 'end'),
  tlsEndClose: () => serverClose('tls', 'end'),
  netInactiveClose: () => serverClose('net', 'inactive'),
  tlsInactiveClose: () => serverClose('tls', 'inactive'),
  execClose: () => closeListeners(new AsyncLocalStorage(), cb => exec('echo ok', cb), 'start'),
  execFileClose: () => closeListeners(new AsyncLocalStorage(), cb => execFile(process.execPath, ['--version'], cb), 'start'),
  lateExec,
  firstEnd: () => firstStreamEvent(true),
  firstFinish: () => firstStreamEvent(false),
  disableRoot,
  nestedDisable,
  portClose,
  portCreation,
  transferredPort: () => transferredPort(false),
  polledPort: () => transferredPort(true),
  workerMessagePort,
  dnsPromise,
  lateGzip: () => lateStore(done => {
    const gzip = require('node:zlib').createGzip();
    gzip.resume();
    setImmediate(() => gzip.end('x', done));
  }),
  lateFs: () => lateStore(done => fs.createReadStream(__filename).on('open', done).resume()),
  lateConnect: () => lateStore(done => {
    const server = net.createServer(socket => socket.end());
    server.listen(0);
    net.connect(server.address().port, host, done);
  }),
  lateRandomBytes: () => lateStore(done => require('node:crypto').randomBytes(16, done)),
  lateLookup: () => lateStore(done => require('node:dns').lookup('localhost', done)),
  lateStdin: () => lateStore(readLine),
  lateWatch: () => lateStore(watchFile),
  firstGzip,
  duplexHandoff: () => handoff(true),
  socketHandoff: () => handoff(false),
  openReady: () => pairedEvents(() => fs.createReadStream(__filename), 'open', 'ready'),
  exitClose: () => pairedEvents(() => spawn(process.execPath, ['--version'], { stdio: 'ignore' }), 'exit', 'close'),
  rejectedListen: () => pipeline(true),
  lateStartup: () => pipeline(false),
};

for (const mode of ['root', 'run', 'timer']) {
  cases[mode + 'Stdin'] = () => registerSource(mode, readLine);
  cases[mode + 'Watch'] = () => registerSource(mode, watchFile);
}

if (process.argv[2]) {
  setTimeout(() => assert.fail('callback did not fire'), 5000);
  cases[process.argv[2]]();
} else {
  for (const name of Object.keys(cases)) {
    const input = name.endsWith('Stdin') ? 'hi\n' : undefined;
    const child = spawnSync(process.execPath, [__filename, name], { encoding: 'utf8', input });
    assert.strictEqual(child.status, 0, name + ' ' + child.stderr);
    assert.strictEqual(child.stdout.trim(), 'ok', name);
  }
  console.log('ok');
}
