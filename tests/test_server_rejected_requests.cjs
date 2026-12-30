const assert = require('node:assert');
const net = require('node:net');

const LIMIT = 200000;
const chunk = `8000\r\n${'c'.repeat(0x8000)}\r\n`;
const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

const background = [];
const server = Ant.serve({
  hostname: '127.0.0.1',
  port: 0,
  maxRequestBodySize: LIMIT,
  fetch: async (request) => {
    const path = new URL(request.url).pathname;
    if (path === '/early') return new Response('no', { status: 401 });
    if (path === '/background') {
      request.text().then((text) => background.push(text.length), (error) => background.push(error.name));
      return new Response('soon');
    }
    return request.text().then((text) => new Response(String(text.length)), () => new Response('unread'));
  },
});

function send(parts, { pause = 0 } = {}) {
  return new Promise((resolve) => {
    let out = '', failure = '';
    const socket = net.connect({ port: server.port, host: '127.0.0.1', allowHalfOpen: true }, async () => {
      for (const part of parts) {
        if (socket.destroyed) return;
        socket.write(part, () => {});
        if (pause) await sleep(pause);
      }
      socket.end();
    });
    socket.setEncoding('latin1');
    socket.on('data', (data) => { out += data; });
    socket.on('error', (error) => { failure = error.code; });
    socket.on('close', () => setTimeout(() => resolve({ status: +out.split(' ')[1], count: out.split('HTTP/1.1 ').length - 1, failure }), 5));
  });
}

function openRejected(head) {
  return new Promise((resolve) => {
    let out = '';
    const socket = net.connect({ port: server.port, host: '127.0.0.1', allowHalfOpen: true }, () => socket.write(head));
    socket.setEncoding('latin1');
    socket.on('data', (data) => { out += data; });
    socket.on('end', () => resolve({ socket, out }));
    socket.on('error', () => {});
  });
}

async function isClosed(socket) {
  let failed = false;
  socket.on('error', () => { failed = true; });
  for (let i = 0; i < 5 && !failed; i++) {
    socket.write('x', () => {});
    await sleep(20);
  }
  socket.destroy();
  return failed;
}

const post = (path, connection, headers) => `POST ${path} HTTP/1.1\r\nHost: x\r\nConnection: ${connection}\r\n${headers}\r\n\r\n`;
let many = 'GET / HTTP/1.1\r\nHost: x\r\n';
for (let i = 0; i < 100000; i++) many += `h${i}: v\r\n`;

(async () => {
  const cases = [];
  for (const connection of ['close', 'keep-alive']) {
    cases.push(
      ['length over the limit', 413, [post('/', connection, 'Content-Length: 5000000'), 'b'.repeat(5000000)]],
      ['chunks over the limit', 413, [post('/', connection, 'Transfer-Encoding: chunked'), ...Array(60).fill(chunk)]],
      ['early reply', 401, [post('/early', connection, 'Content-Length: 150000'), 'b'.repeat(150000)], { pause: 5 }],
      ['early reply, then over the limit', 401, [post('/early', connection, 'Transfer-Encoding: chunked'), ...Array(40).fill(chunk)], { pause: 1 }],
      ['background reader', 200, [post('/background', connection, 'Content-Length: 150000'), 'b'.repeat(150000)], { pause: 5 }],
    );
  }
  cases.push(['too many headers', 431, [many + '\r\n']], ['bad request', 400, ['NOPE\x01 / HTTP/1.1\r\n' + 'x'.repeat(300000)]]);

  for (let round = 0; round < 8; round++) {
    const results = await Promise.all(cases.map(([, , parts, options]) => send(parts, options)));
    results.forEach((result, i) => assert.deepStrictEqual(result, { status: cases[i][1], count: 1, failure: '' }, cases[i][0]));
  }
  assert.deepStrictEqual(background, Array(16).fill(150000));

  const silent = await openRejected('NOPE\x01\r\n\r\n');
  assert.match(silent.out, / 400 /);
  await sleep(3000);
  assert.strictEqual(await isClosed(silent.socket), true);

  const uploading = await openRejected(post('/', 'close', 'Content-Length: 5000000') + 'b'.repeat(1000));
  assert.match(uploading.out, / 413 /);
  const start = Date.now();
  await server.stop();
  assert.ok(Date.now() - start < 1000);
  assert.strictEqual(await isClosed(uploading.socket), true);

  console.log('ok');
})();
