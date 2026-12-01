const assert = require('node:assert');
const net = require('node:net');

function closedPort() {
  return new Promise((resolve, reject) => {
    const server = net.createServer();
    server.on('error', reject);
    server.listen(0, '127.0.0.1', () => {
      const { port } = server.address();
      server.close(() => resolve(port));
    });
  });
}

async function rejection(url) {
  try {
    await fetch(url);
  } catch (error) {
    return error;
  }
  assert.fail(`fetch(${url}) should reject`);
}

(async () => {
  const port = await closedPort();
  const refused = await rejection(`http://127.0.0.1:${port}/`);

  assert.ok(refused instanceof TypeError);
  assert.strictEqual(refused.message, 'fetch failed');
  assert.ok(refused.cause instanceof Error);
  assert.strictEqual(refused.cause.code, 'ECONNREFUSED');
  assert.strictEqual(refused.cause.syscall, 'connect');
  assert.strictEqual(typeof refused.cause.errno, 'number');
  assert.ok(refused.cause.message.includes('ECONNREFUSED'));
  assert.ok(refused.cause.message.includes(String(port)));

  const unresolved = await rejection('http://ant-fetch-test.invalid/');

  assert.ok(unresolved instanceof TypeError);
  assert.strictEqual(unresolved.message, 'fetch failed');
  assert.ok(unresolved.cause instanceof Error);
  assert.strictEqual(unresolved.cause.syscall, 'getaddrinfo');
  assert.strictEqual(unresolved.cause.hostname, 'ant-fetch-test.invalid');

  console.log('fetch network error cause test passed');
})().catch((error) => {
  console.error(error);
  process.exit(1);
});
