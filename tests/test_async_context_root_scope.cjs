const assert = require('node:assert');
const { AsyncLocalStorage } = require('node:async_hooks');
const net = require('node:net');

const storage = new AsyncLocalStorage();
storage.enterWith({ id: 'root' });

function churn() {
  const garbage = [];
  for (let i = 0; i < 4000; i++) garbage.push({ i, text: `x${i}` });
  return garbage.length;
}

function rejectedConnectKeepsStore() {
  const echo = net.createServer((socket) => socket.end('x'));

  echo.listen(0, '127.0.0.1', () => {
    const seen = [];
    const socket = new net.Socket();
    const port = echo.address().port;

    socket.on('connect', () => seen.push(storage.getStore().id));
    socket.on('data', () => seen.push(storage.getStore().id));
    socket.on('close', () => {
      assert.deepStrictEqual(seen, ['first', 'first']);
      echo.close(() => console.log('ok'));
    });

    storage.run({ id: 'first' }, () => socket.connect(port, '127.0.0.1'));
    assert.throws(() => storage.run({ id: 'second' }, () => socket.connect(port, '127.0.0.1')), TypeError);
  });
}

const server = net.createServer((socket) => socket.on('data', (chunk) => socket.write(chunk)));

server.listen(0, '127.0.0.1', () => {
  const kept = [{ id: 'kept' }];
  let rounds = 0;

  const client = storage.run({ id: 'socket' }, () => net.connect(server.address().port, '127.0.0.1', () => client.write('x')));

  client.on('data', () => {
    churn();
    assert.strictEqual(storage.getStore().id, 'socket');
    assert.strictEqual(kept[0].id, 'kept');

    if (++rounds < 200) return void client.write('x');
    client.destroy();
    server.close(rejectedConnectKeepsStore);
  });
});
