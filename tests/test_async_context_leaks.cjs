const assert = require('node:assert');
const { AsyncLocalStorage } = require('node:async_hooks');
const childProcess = require('node:child_process');
const crypto = require('node:crypto');
const dns = require('node:dns');
const fs = require('node:fs');
const http = require('node:http');
const net = require('node:net');
const os = require('node:os');
const path = require('node:path');
const { Worker, MessageChannel } = require('node:worker_threads');

const storage = new AsyncLocalStorage();
const scratch = fs.mkdtempSync(path.join(os.tmpdir(), 'ant-async-leaks-'));
const delay = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

function recorder() {
  const seen = [];
  const hit = () => {
    seen.push(storage.getStore());
    storage.enterWith('leak' + seen.length);
  };
  return { seen, hit };
}

const listen = (server) => new Promise((resolve) => server.listen(0, '127.0.0.1', () => resolve(server.address().port)));
const twice = (start) => async (hit) => {
  await Promise.all([0, 1].map(() => new Promise((resolve) => start(() => { hit(); resolve(); }))));
};

const cases = {
  randomBytes: twice((done) => crypto.randomBytes(8, done)),
  lookup: twice((done) => dns.lookup('localhost', done)),
  readFile: twice((done) => fs.readFile(__filename, done)),
  exec: twice((done) => childProcess.exec('true', done)),
  streamOpen: twice((done) => fs.createReadStream(__filename).on('open', done).resume()),
  childExit: twice((done) => childProcess.spawn('true').on('exit', done)),
  async childWrite(hit) {
    const child = childProcess.spawn('cat', { stdio: ['pipe', 'ignore', 'ignore'] });
    for (let i = 0; i < 2; i++) await new Promise((resolve) => child.stdin.write('x', () => { hit(); resolve(); }));
    child.stdin.end();
  },
  async signal(hit) {
    if (process.platform === 'win32') return;
    const alive = setInterval(() => {}, 1000);
    for (let i = 0; i < 2; i++) await new Promise((resolve) => {
      process.once('SIGUSR2', () => { hit(); resolve(); });
      process.kill(process.pid, 'SIGUSR2');
    });
    clearInterval(alive);
  },
  async watch(hit) {
    let changed = () => {};
    const watcher = fs.watch(scratch, () => { hit(); changed(); });
    await delay(100);
    for (let i = 0; i < 2; i++) await new Promise((resolve) => {
      changed = resolve;
      fs.writeFileSync(path.join(scratch, 'f' + i), 'x');
    });
    watcher.close();
  },
  worker(hit) {
    const worker = new Worker('const { parentPort: p } = require("node:worker_threads"); p.postMessage(1); p.postMessage(2);', { eval: true });
    worker.on('online', hit).on('message', hit);
    return new Promise((resolve) => worker.on('exit', () => { hit(); resolve(); }));
  },
  async port(hit) {
    const { port1, port2 } = new MessageChannel();
    await new Promise((resolve) => {
      let count = 0;
      port2.onmessage = () => { hit(); if (++count === 3) resolve(); };
      for (let i = 0; i < 3; i++) port1.postMessage(i);
    });
    port1.close();
  },
  async socket(hit) {
    const server = net.createServer((socket) => {
      hit();
      socket.on('data', () => { hit(); socket.end('x'); }).on('end', hit).on('close', hit);
    });
    const port = await listen(server);
    for (let i = 0; i < 2; i++) await new Promise((resolve) => {
      const client = net.connect(port, '127.0.0.1', () => { hit(); client.end('x'); });
      client.on('data', hit).on('close', () => { hit(); resolve(); });
    });
    await new Promise((resolve) => server.close(resolve));
  },
  async httpServer(hit) {
    const server = http.createServer((request, response) => { hit(); response.end('x'); });
    const port = await listen(server);
    await new Promise((resolve) => {
      let text = '';
      const client = net.connect(port, '127.0.0.1');
      client.on('data', (chunk) => { if ((text += chunk).split('HTTP/1.1 200').length === 4) { client.destroy(); resolve(); } });
      client.write('GET / HTTP/1.1\r\nHost: a\r\n\r\n'.repeat(3));
    });
    await new Promise((resolve) => server.close(resolve));
  },
};

async function pipelinedRun() {
  const seen = [];
  const server = http.createServer((request, response) => {
    seen.push(storage.getStore());
    storage.run(request.url, () => setTimeout(() => response.end('x'), 2));
  });
  const port = await listen(server);
  await new Promise((resolve) => {
    let text = '';
    const client = net.connect(port, '127.0.0.1');
    client.on('data', (chunk) => { if ((text += chunk).split('HTTP/1.1 200').length === 4) { client.destroy(); resolve(); } });
    client.write(['/a', '/b', '/c'].map((url) => `GET ${url} HTTP/1.1\r\nHost: a\r\n\r\n`).join(''));
  });
  await new Promise((resolve) => server.close(resolve));
  assert.deepStrictEqual(seen, [undefined, undefined, undefined]);
}

async function socketTimeout() {
  const server = net.createServer((socket) => socket.on('error', () => {}));
  const port = await listen(server);
  const client = net.connect(port, '127.0.0.1');
  const never = () => assert.fail('disarmed timeout fired');
  client.setTimeout(1000, never);
  client.setTimeout(0, never);
  assert.strictEqual(client.listenerCount('timeout'), 0);
  const store = await new Promise((resolve) => {
    client.on('timeout', () => resolve(storage.getStore()));
    storage.run('armed', () => client.setTimeout(20));
  });
  client.destroy();
  await new Promise((resolve) => server.close(resolve));
  assert.strictEqual(store, 'armed');
}

async function sharedListeners() {
  const server = net.createServer();
  const seen = new Promise((resolve) => {
    server.on('connection', () => storage.enterWith('first'));
    server.on('connection', (socket) => { resolve(storage.getStore()); socket.destroy(); });
  });
  const port = await listen(server);
  net.connect(port, '127.0.0.1').on('error', () => {});
  assert.strictEqual(await seen, 'first');
  await new Promise((resolve) => server.close(resolve));
}

async function uncaught() {
  const server = http.createServer(() => {
    storage.enterWith('handler');
    throw new Error('expected');
  });
  const port = await storage.run('listen', () => listen(server));
  const client = net.connect(port, '127.0.0.1');
  client.on('error', () => {});
  const store = await new Promise((resolve) => {
    process.once('uncaughtException', () => resolve(storage.getStore()));
    client.write('GET / HTTP/1.1\r\nHost: a\r\n\r\n');
  });
  client.destroy();
  server.closeAllConnections();
  server.close();
  assert.strictEqual(store, 'handler');
}

async function builtinServer() {
  if (typeof Ant === 'undefined') return;
  let count = 0;
  const server = Ant.serve({
    hostname: '127.0.0.1',
    port: 0,
    fetch(request) {
      const seen = String(storage.getStore());
      storage.enterWith('leak' + ++count);
      if (request.url.endsWith('/throw')) throw new Error('expected');
      return new Response(seen);
    },
  });
  const seen = [];
  for (const url of ['/', '/', '/throw', '/', '/']) {
    const response = await fetch(`http://127.0.0.1:${server.port}${url}`);
    const text = await response.text();
    if (url === '/') seen.push(text);
  }
  server.stop();
  assert.deepStrictEqual(seen, ['undefined', 'undefined', 'undefined', 'undefined']);
}

async function main() {
  const only = process.argv[2];
  for (const [name, start] of Object.entries(cases)) {
    if (only && only !== name) continue;
    const { seen, hit } = recorder();
    await start(hit);
    if (name !== 'signal' || process.platform !== 'win32') assert.ok(seen.length >= 2, name);
    assert.deepStrictEqual(seen, seen.map(() => undefined), name);
  }
  for (const check of [pipelinedRun, socketTimeout, sharedListeners, uncaught, builtinServer])
    if (!only || only === check.name) await check();
  fs.rmSync(scratch, { recursive: true, force: true });
  console.log('ok');
  process.exit(0);
}

main().catch((error) => {
  console.error(error);
  process.exit(1);
});
