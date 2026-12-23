const assert = require('node:assert/strict');
const net = require('node:net');

const connect = options => new Promise(resolve => {
  const started = Date.now();
  const socket = net.connect(options);
  const done = outcome => {
    socket.destroy();
    resolve({ ...outcome, elapsed: Date.now() - started });
  };
  socket.on('connect', () => done({ address: socket.remoteAddress }));
  socket.on('error', error => done({ code: error.code, message: error.message }));
});

const answers = list => (host, options, callback) => {
  assert.equal(options.all, true);
  setImmediate(callback, null, list);
};

(async () => {
  const server = net.createServer(socket => socket.end());
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  const { port } = server.address();

  const unreachable = { address: '10.255.255.1', family: 4 };
  const local = { address: '127.0.0.1', family: 4 };

  const fallback = await connect({ host: 'two.addresses.test', port, lookup: answers([unreachable, local]), autoSelectFamilyAttemptTimeout: 50 });
  assert.equal(fallback.address, '127.0.0.1');
  assert.ok(fallback.elapsed < 5000, `fell back after ${fallback.elapsed}ms`);

  const single = await connect({ host: 'one.address.test', port, lookup: (host, options, callback) => callback(null, [local]) });
  assert.equal(single.address, '127.0.0.1');

  const refused = await connect({ host: 'closed.test', port, lookup: answers([{ address: '::1', family: 6 }, local]) });
  assert.equal(refused.address, '127.0.0.1');

  const failed = await connect({ host: 'missing.test', port, lookup: (host, options, callback) => callback(new Error('no such host')) });
  assert.equal(failed.message, 'no such host');

  const empty = await connect({ host: 'empty.test', port, lookup: answers([]) });
  assert.equal(empty.code, 'ENOTFOUND');

  let called = false;
  const literal = await connect({ host: '127.0.0.1', port, lookup: () => { called = true; } });
  assert.equal(literal.address, '127.0.0.1');
  assert.equal(called, false);

  assert.throws(() => net.connect({ host: 'x.test', port, lookup: 1 }), TypeError);

  const early = net.connect({ host: 'slow.test', port, lookup: (host, options, callback) => setTimeout(callback, 20, null, [local]) });
  early.on('error', () => {});
  early.destroy();
  await new Promise(resolve => setTimeout(resolve, 60));

  server.close();
  console.log('net connect attempt timeout ok');
})();
