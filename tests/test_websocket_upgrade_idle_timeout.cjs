const assert = require('node:assert');
const crypto = require('node:crypto');
const net = require('node:net');

const serverEvents = [];

const server = Ant.serve({
  hostname: '127.0.0.1',
  port: 0,
  fetch(request, ctx) {
    const url = new URL(request.url);
    if (url.pathname === '/default') return ctx.upgradeWebSocket(request).response;

    if (url.pathname === '/short') {
      const { socket, response } = ctx.upgradeWebSocket(request, { idleTimeout: 1 });
      const tag = url.searchParams.get('tag');
      socket.onerror = () => serverEvents.push({ tag, type: 'error' });
      socket.onclose = event => serverEvents.push({
        tag, type: 'close', code: event.code, reason: event.reason, wasClean: event.wasClean,
      });
      return response;
    }

    const errors = [];
    for (const idleTimeout of ['1', -1, NaN]) {
      try {
        ctx.upgradeWebSocket(request, { idleTimeout });
        errors.push('none');
      } catch (error) {
        errors.push(error.name);
      }
    }

    const { socket, response } = ctx.upgradeWebSocket(request, { idleTimeout: null });
    socket.onopen = () => socket.send(JSON.stringify(errors));
    return response;
  }
});

function open(path) {
  return new Promise((resolve, reject) => {
    const ws = new WebSocket(`ws://127.0.0.1:${server.port}${path}`);
    ws.onopen = () => resolve(ws);
    ws.onerror = () => reject(new Error('open failed'));
  });
}

function rawFrames(path) {
  return new Promise((resolve, reject) => {
    const frames = [];
    const startedAt = Date.now();
    let buffer = Buffer.alloc(0);
    let upgraded = false;

    const timer = setTimeout(() => {
      socket.destroy();
      reject(new Error(`timed out; frames=${JSON.stringify(frames)}`));
    }, 5000);

    const socket = net.createConnection({ host: '127.0.0.1', port: server.port }, () => {
      socket.write(
        `GET ${path} HTTP/1.1\r\n` +
        'Host: 127.0.0.1\r\n' +
        'Connection: Upgrade\r\n' +
        'Upgrade: websocket\r\n' +
        'Sec-WebSocket-Version: 13\r\n' +
        `Sec-WebSocket-Key: ${crypto.randomBytes(16).toString('base64')}\r\n` +
        '\r\n'
      );
    });

    socket.on('data', chunk => {
      buffer = Buffer.concat([buffer, chunk]);
      if (!upgraded) {
        const end = buffer.indexOf('\r\n\r\n');
        if (end === -1) return;
        upgraded = true;
        buffer = buffer.subarray(end + 4);
      }
      while (buffer.length >= 2 && buffer.length >= 2 + (buffer[1] & 0x7f)) {
        const len = buffer[1] & 0x7f;
        frames.push({ opcode: buffer[0] & 0x0f, payload: buffer.subarray(2, 2 + len), at: Date.now() - startedAt });
        buffer = buffer.subarray(2 + len);
      }
    });
    socket.on('error', reject);
    socket.on('close', () => {
      clearTimeout(timer);
      resolve(frames);
    });
  });
}

async function main() {
  const invalid = await open('/invalid');
  const errors = await new Promise(resolve => { invalid.onmessage = event => resolve(JSON.parse(event.data)); });
  assert.deepEqual(errors, ['TypeError', 'RangeError', 'RangeError']);
  invalid.close();

  const responsive = await open('/short?tag=responsive');
  const normal = await open('/default');

  const frames = await rawFrames('/short?tag=silent');
  assert.deepEqual(frames.map(frame => frame.opcode), [0x9, 0x8]);
  assert.ok(frames[0].at >= 400 && frames[0].at < 900, `ping at ${frames[0].at}ms`);
  assert.ok(frames[1].at >= 900, `close at ${frames[1].at}ms`);
  assert.equal(frames[1].payload.readUInt16BE(0), 1001);
  assert.equal(frames[1].payload.subarray(2).toString(), 'No response from ping frame.');

  await new Promise(resolve => setTimeout(resolve, 1200));

  assert.deepEqual(serverEvents, [
    { tag: 'silent', type: 'error' },
    { tag: 'silent', type: 'close', code: 1001, reason: 'No response from ping frame.', wasClean: false },
  ]);
  assert.equal(responsive.readyState, WebSocket.OPEN);
  assert.equal(normal.readyState, WebSocket.OPEN);

  responsive.close();
  normal.close();

  await server.stop(true);
  console.log('websocket:upgrade-idle-timeout:ok');
}

main().catch(error => {
  console.error(error && error.stack ? error.stack : error);
  process.exit(1);
});
