const assert = require('node:assert');
const fs = require('node:fs');
const net = require('node:net');
const path = require('node:path');
const tls = require('node:tls');

const fixture = name => fs.readFileSync(path.join(__dirname, 'fixtures', 'tls', name));
const host = '127.0.0.1';

async function checkWrites(secure) {
  const chunks = [];
  let emptyWrites = 0;
  let clientEnds = 0;
  let serverEnds = 0;
  function accept(socket) {
    socket.on('data', chunk => chunks.push(chunk));
    socket.on('end', () => socket.end(() => { serverEnds++; }));
  }

  const server = secure
    ? tls.createServer({ key: fixture('server-key.pem'), cert: fixture('server-cert.pem') }, accept)
    : net.createServer(accept);
  await new Promise(resolve => server.listen(0, host, resolve));
  const { port } = server.address();
  const client = secure
    ? tls.connect({ host, port, servername: 'localhost', ca: fixture('ca-cert.pem') })
    : net.connect(port, host);
  const closed = new Promise(resolve => client.once('close', resolve));

  assert.throws(() => client.write('x', 'bogus'), { code: 'ERR_UNKNOWN_ENCODING' });
  assert.throws(() => client.end('x', 'bogus'), { code: 'ERR_UNKNOWN_ENCODING' });
  client.write('', () => { emptyWrites++; });
  client.write('00ff', 'hex');
  client.write('YQ==', 'base64');
  client.write(Buffer.from('62'), 'hex');
  client.end('é', 'latin1', () => { clientEnds++; });

  await closed;
  await new Promise(resolve => server.close(resolve));
  assert.strictEqual(Buffer.concat(chunks).toString('hex'), '00ff613632e9');
  assert.strictEqual(emptyWrites, 1);
  assert.strictEqual(clientEnds, 1);
  assert.strictEqual(serverEnds, 1);
}

const timeout = setTimeout(() => { throw new Error('socket encoding test timed out'); }, 5000);
(async () => {
  await checkWrites(false);
  await checkWrites(true);
  clearTimeout(timeout);
  console.log('PASS');
})().catch(err => {
  console.error(err);
  process.exit(1);
});
