const assert = require('node:assert/strict');
const { spawnSync } = require('node:child_process');
const net = require('node:net');

const listen = (host, handler) => new Promise(resolve => {
  const server = net.createServer(handler).listen(0, host, () => resolve(server));
});

function exchange(options, act) {
  return new Promise(resolve => {
    const events = [];
    let data = '';
    const socket = net.connect({ host: 'localhost', ...options });
    socket.on('connect', () => events.push('connect'));
    socket.on('error', error => events.push(`error ${error.code}`));
    socket.on('data', chunk => { data += chunk; });
    socket.on('close', () => resolve({ events, data, socket }));
    act(socket);
  });
}

const echo = socket => {
  const chunks = [];
  socket.on('data', chunk => {
    chunks.push(chunk);
    const text = Buffer.concat(chunks).toString();
    if (text.endsWith('!')) socket.end(`${text.length}:${text.slice(-8)}`);
  });
  socket.on('error', () => {});
};

(async () => {
  for (const host of ['127.0.0.1', '::1', undefined]) {
    const server = await listen(host, echo);
    const { port } = server.address();
    const ok = (data, result) => {
      assert.deepEqual(result.events, ['connect'], `${host} ${data}`);
      assert.equal(result.data, data);
    };

    ok('3:hi!', await exchange({ port }, socket => socket.on('connect', () => socket.write('hi!'))));
    ok('3:ab!', await exchange({ port, noDelay: true, keepAlive: true }, socket => { socket.write('a'); socket.write('b!'); }));
    ok('2:x!', await exchange({ port }, socket => socket.end('x!')));

    let drained = 0;
    const big = 'z'.repeat(2e6);
    ok(`2000001:${'z'.repeat(7)}!`, await exchange({ port }, socket => {
      assert.equal(socket.write(big), false);
      socket.on('drain', () => { drained++; });
      socket.write('!');
    }));
    assert.equal(drained, 1);

    assert.deepEqual((await exchange({ port }, socket => socket.destroy())).events, []);
    await Promise.all(Array.from({ length: 40 }, (_, i) => new Promise(resolve => {
      const socket = net.connect(port, i % 2 ? 'localhost' : host ?? '127.0.0.1');
      socket.on('close', resolve);
      socket.write('early');
      const wait = i >> 2;
      if (wait < 5) setImmediate(function step(left) { left > 0 ? setImmediate(step, left - 1) : socket.destroy(); }, wait);
      else setTimeout(() => socket.destroy(), wait / 4);
    })));
    await new Promise(resolve => server.close(resolve));
  }

  const failed = await exchange({ port: 1 }, socket => socket.write('lost'));
  assert.deepEqual(failed.events, ['error ECONNREFUSED']);
  assert.deepEqual((await exchange({ port: 1, host: 'nope.invalid' }, socket => socket.write('lost'))).events, ['error ENOTFOUND']);

  if (process.versions.ant) {
    const unref = spawnSync(process.execPath, ['-e', `const net = require('node:net');
      const server = net.createServer(socket => socket.unref()).listen(0, '127.0.0.1', () => {
        server.unref();
        net.connect(server.address().port, 'localhost').unref();
      });`], { encoding: 'utf8', timeout: 5000 });
    assert.deepEqual([unref.status, unref.stderr], [0, '']);
  }

  console.log('net connect fallback ok');
})();
