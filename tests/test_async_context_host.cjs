const assert = require('node:assert');
const { AsyncLocalStorage } = require('node:async_hooks');
const fs = require('node:fs');
const net = require('node:net');
const http = require('node:http');
const dns = require('node:dns');
const zlib = require('node:zlib');
const crypto = require('node:crypto');
const childProcess = require('node:child_process');
const stream = require('node:stream');
const os = require('node:os');
const path = require('node:path');

const storage = new AsyncLocalStorage();
const scratch = path.join(os.tmpdir(), `ant-async-context-host-${process.pid}.txt`);
const delay = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

function probe(name, start) {
  return new Promise((resolve, reject) => {
    const timer = setTimeout(() => reject(new Error(`${name} timed out`)), 5000);
    storage.run(name, () => start(() => {
      clearTimeout(timer);
      resolve([name, storage.getStore()]);
    }));
  });
}

const listening = (server, done) => server.listen(0, '127.0.0.1', done);
const port = (server) => server.address().port;

const probes = [
  ['fs.readFile', (done) => fs.readFile(__filename, done)],
  ['fs.stat', (done) => fs.stat(__filename, done)],
  ['fs.writeFile', (done) => fs.writeFile(scratch, 'x', done)],
  ['fs.promises', (done) => fs.promises.readFile(__filename).then(done)],
  ['fs.createReadStream', (done) => fs.createReadStream(__filename).on('data', () => {}).on('end', done)],
  ['dns.lookup', (done) => dns.lookup('localhost', done)],
  ['dns.promises', (done) => dns.promises.lookup('localhost').then(done)],
  ['zlib.gzip', (done) => zlib.gzip('hello', done)],
  ['zlib.stream', (done) => zlib.createGzip().on('data', () => {}).on('end', done).end('hello')],
  ['crypto.randomBytes', (done) => crypto.randomBytes(8, done)],
  ['crypto.pbkdf2', (done) => crypto.pbkdf2('a', 'b', 10, 8, 'sha256', done)],
  ['child.exec', (done) => childProcess.exec('echo hi', done)],
  ['child.exit', (done) => childProcess.spawn('true').on('exit', done)],
  ['child.stdout', (done) => childProcess.spawn('echo', ['hi']).stdout.once('data', done)],
  ['stream.pipeline', (done) => stream.pipeline(stream.Readable.from(['a']), new stream.PassThrough(), done)],
  ['stream.data', (done) => stream.Readable.from(['a']).once('data', done)],
  ['net.listen', (done) => {
    const server = net.createServer();
    listening(server, () => server.close(done));
  }],
  ['net.connect', (done) => {
    const server = net.createServer((socket) => socket.end());
    listening(server, () => {
      const client = net.connect(port(server), '127.0.0.1', () => {
        client.destroy();
        server.close();
        done();
      });
    });
  }],
  ['net.data', (done) => {
    const server = net.createServer((socket) => socket.end('hi'));
    listening(server, () => net.connect(port(server), '127.0.0.1').once('data', function () {
      this.destroy();
      server.close();
      done();
    }));
  }],
  ['net.close', (done) => {
    const server = net.createServer((socket) => socket.end('hi'));
    listening(server, () => net.connect(port(server), '127.0.0.1').resume().on('close', () => {
      server.close();
      done();
    }));
  }],
  ['net.connection', (done) => {
    const server = net.createServer((socket) => {
      socket.end();
      server.close();
      done();
    });
    listening(server, () => net.connect(port(server), '127.0.0.1').resume());
  }],
  ['http.request', (done) => {
    const server = http.createServer((request, response) => {
      response.end('x');
      server.close();
      done();
    });
    listening(server, () => http.get(`http://127.0.0.1:${port(server)}`, (response) => response.resume()));
  }],
  ['http.response', (done) => {
    const server = http.createServer((request, response) => response.end('x'));
    listening(server, () => http.get(`http://127.0.0.1:${port(server)}`, (response) => {
      response.resume().on('end', () => {
        server.close();
        done();
      });
    }));
  }],
  ['fetch', (done) => {
    const server = http.createServer((request, response) => response.end('x'));
    listening(server, () => fetch(`http://127.0.0.1:${port(server)}`).then((response) => response.text()).then(() => {
      server.close();
      done();
    }));
  }],
];

async function captureSites() {
  const seen = {};

  const server = storage.run('create', () => net.createServer(() => { seen.connection = storage.getStore(); }));
  await new Promise((resolve) => storage.run('listen', () => listening(server, resolve)));

  const client = storage.run('client', () => net.connect(port(server), '127.0.0.1'));
  await new Promise((resolve) => client.on('connect', () => {
    seen.connect = storage.getStore();
    resolve();
  }));
  await delay(10);
  client.destroy();
  await delay(10);
  await new Promise((resolve) => storage.run('close', () => server.close(() => {
    seen.close = storage.getStore();
    resolve();
  })));

  const explicit = storage.run('socket-create', () => new net.Socket());
  const explicitServer = net.createServer((socket) => socket.end('x'));
  await new Promise((resolve) => listening(explicitServer, resolve));
  explicit.on('connect', () => { seen.explicitConnect = storage.getStore(); });
  explicit.on('data', () => { seen.explicitData = storage.getStore(); });
  storage.run('socket-connect', () => explicit.connect(port(explicitServer), '127.0.0.1'));
  await new Promise((resolve) => explicit.on('close', resolve));
  await new Promise((resolve) => explicitServer.close(() => {
    seen.closeOutside = storage.getStore();
    resolve();
  }));

  const greeter = net.createServer((socket) => socket.write('x'));
  await new Promise((resolve) => listening(greeter, resolve));
  const paused = storage.run('paused', () => net.connect(port(greeter), '127.0.0.1'));
  paused.pause();
  paused.read(0);
  while (paused.readableLength === 0) await delay(5);
  await new Promise((resolve) => {
    paused.on('data', () => {
      seen.resumedData = storage.getStore();
      resolve();
    });
    storage.run('resume', () => paused.resume());
  });
  paused.destroy();
  greeter.close();

  const writable = storage.run('writable', () => new stream.Writable({ write(chunk, encoding, done) { done(); } }));
  writable.on('finish', () => { seen.writableFinish = storage.getStore(); });
  storage.run('end', () => writable.end());

  await delay(10);
  return seen;
}

async function main() {
  for (const [name, start] of probes) {
    const [, store] = await probe(name, start);
    assert.strictEqual(store, name);
  }

  assert.deepStrictEqual(await captureSites(), {
    connection: 'listen',
    connect: 'client',
    close: 'close',
    explicitConnect: 'socket-connect',
    explicitData: 'socket-connect',
    closeOutside: undefined,
    resumedData: 'resume',
    writableFinish: 'end',
  });

  fs.rmSync(scratch, { force: true });
  assert.strictEqual(storage.getStore(), undefined);
  console.log('ok');
}

main().catch((error) => {
  console.error(error);
  process.exit(1);
});
