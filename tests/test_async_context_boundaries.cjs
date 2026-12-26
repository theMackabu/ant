const assert = require('node:assert');
const { AsyncLocalStorage } = require('node:async_hooks');
const { spawn, spawnSync } = require('node:child_process');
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
    // Queue multiple accepts in one poll, with no microtask checkpoint between them.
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
      // The request's store must not escape to other socket listeners.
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

function finish(seen, expected) {
  assert.deepStrictEqual(seen, expected);
  console.log('ok');
  process.exit(0);
}

const cases = {
  firstUse,
  openReady: () => pairedEvents(() => fs.createReadStream(__filename), 'open', 'ready'),
  exitClose: () => pairedEvents(() => spawn(process.execPath, ['--version'], { stdio: 'ignore' }), 'exit', 'close'),
  rejectedListen: () => pipeline(true),
  lateStartup: () => pipeline(false),
};

// Startup mappings and the first AsyncLocalStorage are isolate-wide.
if (process.argv[2]) {
  setTimeout(() => assert.fail('callback did not fire'), 5000);
  cases[process.argv[2]]();
} else {
  for (const name of Object.keys(cases)) {
    const child = spawnSync(process.execPath, [__filename, name], { encoding: 'utf8' });
    assert.strictEqual(child.status, 0, name + ' ' + child.stderr);
    assert.strictEqual(child.stdout.trim(), 'ok', name);
  }
  console.log('ok');
}
