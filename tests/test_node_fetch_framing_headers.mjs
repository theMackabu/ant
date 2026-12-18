import assert from 'node:assert';
import net from 'node:net';

function attempt(init) {
  return new Promise(done => {
    let wire = '';
    const server = net.createServer(socket => {
      socket.on('error', () => {});
      socket.on('data', chunk => (wire += chunk.toString('latin1')));
      setTimeout(() => socket.end('HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok'), 100);
    });
    server.listen(0, '127.0.0.1', async () => {
      let error;
      try {
        const response = await fetch(`http://127.0.0.1:${server.address().port}/`, { ...init, signal: AbortSignal.timeout(2000) });
        await response.text();
      } catch (err) {
        error = err;
      }
      server.close();
      const [head, body = ''] = wire.split('\r\n\r\n');
      const lines = head.toLowerCase().split('\r\n');
      done({ error, body, count: name => lines.filter(line => line.startsWith(name + ':')).length, value: name => lines.find(line => line.startsWith(name + ':'))?.slice(name.length + 1).trim() });
    });
  });
}

const post = headers => ({ method: 'POST', body: 'hello', headers });

const matched = await attempt(post({ 'content-length': '5' }));
assert.strictEqual(matched.error, undefined);
assert.strictEqual(matched.value('content-length'), '5');
assert.strictEqual(matched.count('content-length'), 1);
assert.strictEqual(matched.body, 'hello');

for (const headers of [
  { 'content-length': '50' },
  { 'content-length': 'abc' },
  { 'transfer-encoding': 'chunked' },
  { 'keep-alive': 'timeout=5' },
  { upgrade: 'websocket' }
]) {
  const refused = await attempt(post(headers));
  assert.ok(refused.error instanceof TypeError, JSON.stringify(headers));
  assert.strictEqual(refused.body, '', JSON.stringify(headers));
}

const bodyless = await attempt({ headers: { 'content-length': '5' } });
assert.strictEqual(bodyless.error, undefined);
assert.strictEqual(bodyless.count('content-length'), 0);

for (const connection of ['close', 'keep-alive', 'upgrade']) {
  const result = await attempt({ headers: { connection } });
  assert.strictEqual(result.error, undefined);
  assert.strictEqual(result.count('connection'), 1, connection);
  assert.notStrictEqual(result.value('connection'), 'upgrade');
}

console.log('node fetch framing headers test passed');
