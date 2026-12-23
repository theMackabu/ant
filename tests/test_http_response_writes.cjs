const assert = require('node:assert/strict');
const http = require('node:http');
const net = require('node:net');
const { Readable, Duplex } = require('node:stream');

const wait = ms => new Promise(resolve => setTimeout(resolve, ms));

const routes = {
  '/end': (req, res) => res.end('ok'),
  '/head-end': (req, res) => { res.writeHead(200, { 'content-length': 2 }); res.end('ok'); },
  '/head-late': async (req, res) => { res.writeHead(200, { 'content-length': 2 }); await wait(80); res.end('ok'); },
  '/flush-late': async (req, res) => { res.setHeader('content-length', 2); res.flushHeaders(); assert.equal(res.headersSent, true); await wait(80); res.end('ok'); },
  '/chunks': async (req, res) => { res.write('one'); await wait(80); res.end('two'); },
  '/chunked-end': (req, res) => { res.writeHead(200); res.end('ok'); },
  '/no-body': (req, res) => { res.writeHead(304); res.end(); },
  '/big': (req, res) => res.end('z'.repeat(300000)),
  '/destroy': (req, res) => { res.writeHead(200, { 'content-length': 2 }); res.destroy(); },
};

function request(port, path, method = 'GET') {
  return new Promise(resolve => {
    const pieces = [];
    const start = Date.now();
    const socket = net.connect(port, '127.0.0.1', () => socket.write(`${method} ${path} HTTP/1.1\r\nHost: a\r\nConnection: close\r\n\r\n`));
    socket.on('data', chunk => pieces.push({ late: Date.now() - start > 40, text: chunk.toString('latin1') }));
    socket.on('error', () => {});
    socket.on('close', () => {
      const all = pieces.map(piece => piece.text).join('');
      const split = all.indexOf('\r\n\r\n');
      resolve({ pieces, head: all.slice(0, split), body: all.slice(split + 4) });
    });
  });
}

(async () => {
  const server = http.createServer((req, res) => routes[req.url](req, res));
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  const { port } = server.address();
  const shape = result => result.pieces.map(piece => piece.late);

  for (const path of ['/end', '/head-end', '/chunked-end']) {
    const result = await request(port, path);
    assert.match(result.head, /^HTTP\/1\.1 200 OK/, path);
    assert.match(result.body, /ok/, path);
    assert.equal(result.pieces.length, 1, path);
  }

  const headLate = await request(port, '/head-late');
  assert.deepEqual([shape(headLate), headLate.body], [[true], 'ok']);

  const flushLate = await request(port, '/flush-late');
  assert.deepEqual([shape(flushLate), flushLate.body], [[false, true], 'ok']);

  const chunks = await request(port, '/chunks');
  assert.deepEqual([shape(chunks), chunks.body], [[false, true], '3\r\none\r\n3\r\ntwo\r\n0\r\n\r\n']);

  const noBody = await request(port, '/no-body');
  assert.match(noBody.head, /^HTTP\/1\.1 304/);
  assert.equal(noBody.body, '');

  const head = await request(port, '/end', 'HEAD');
  assert.match(head.head, /^HTTP\/1\.1 200/);
  assert.equal(head.body, '');

  assert.equal((await request(port, '/big')).body, 'z'.repeat(300000));
  assert.deepEqual((await request(port, '/destroy')).pieces, []);
  await new Promise(resolve => server.close(resolve));

  class Options { get highWaterMark() { return 7; } }
  assert.equal(new Readable(new Options()).readableHighWaterMark, 7);
  assert.equal(new Readable(Object.create({ highWaterMark: 9 })).readableHighWaterMark, 9);
  assert.equal(new Readable(new Proxy({}, { get: (target, key) => key === 'highWaterMark' ? 11 : undefined })).readableHighWaterMark, 11);
  assert.equal(new Readable(Object.assign(Object.create(null), { objectMode: true })).readableObjectMode, true);
  assert.equal(new Readable(undefined).readableHighWaterMark, new Readable({}).readableHighWaterMark);
  assert.equal(new Duplex({ readableHighWaterMark: 3, writableHighWaterMark: 5 }).writableHighWaterMark, 5);
  assert.throws(() => new Readable({ get read() { throw new Error('getter'); } }), /getter/);

  console.log('http response writes ok');
})();
