import assert from 'node:assert';
import fs from 'node:fs';
import tls from 'node:tls';

const fixture = name => fs.readFileSync(new URL(`./fixtures/tls/${name}`, import.meta.url));
const ca = fixture('ca-cert.pem');
const identity = { key: fixture('server-key.pem'), cert: fixture('server-cert.pem') };
const clientCert = { key: fixture('client-key.pem'), cert: fixture('client-cert.pem') };

function connect(port, options) {
  return new Promise(resolve => {
    let text = '';
    let failed;
    const socket = tls.connect({ host: '127.0.0.1', port, servername: 'localhost', ca, ...options });
    socket.on('data', chunk => (text += chunk));
    socket.on('error', err => (failed = err));
    socket.on('close', () => resolve({ text, failed }));
  });
}

async function serve(options, run) {
  const errors = [];
  const server = tls.createServer(options, socket => {
    socket.on('error', () => {});
    socket.end(String(socket.authorized));
  });
  server.on('tlsClientError', err => errors.push(err));
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  try {
    await run(server.address().port, errors);
  } finally {
    await new Promise(resolve => server.close(resolve));
  }
}

const secureContext = tls.createSecureContext({ ...identity, ca });

await serve({ secureContext }, async (port, errors) => {
  assert.strictEqual((await connect(port)).text, 'false');
  assert.strictEqual((await connect(port, clientCert)).text, 'false');
  assert.strictEqual(errors.length, 0);
});

await serve({ secureContext, requestCert: true }, async (port, errors) => {
  assert.strictEqual((await connect(port, clientCert)).text, 'true');
  assert.notStrictEqual((await connect(port)).text, 'true');
  assert.strictEqual(errors.length, 1);
});

console.log('tls secure context ca without requestCert test passed');
