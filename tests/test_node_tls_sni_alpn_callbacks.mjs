import assert from 'node:assert';
import fs from 'node:fs';
import tls from 'node:tls';

const fixture = name => fs.readFileSync(new URL(`./fixtures/tls/${name}`, import.meta.url));
const ca = fixture('ca-cert.pem');
const altCa = fixture('alt-ca-cert.pem');
const serverOptions = { key: fixture('server-key.pem'), cert: fixture('server-cert.pem') };
const altOptions = { key: fixture('alt-server-key.pem'), cert: fixture('alt-server-cert.pem') };
const clientCert = { key: fixture('client-key.pem'), cert: fixture('client-cert.pem') };
const altClientCert = { key: fixture('alt-client-key.pem'), cert: fixture('alt-client-cert.pem') };

const once = (emitter, event) => new Promise(resolve => emitter.once(event, (...args) => resolve(args)));

async function start(options, onSecure) {
  const errors = [];
  const server = tls.createServer(options, socket => {
    socket.on('error', () => {});
    if (onSecure) onSecure(socket);
    socket.end(`${socket.servername || ''}|${socket.alpnProtocol || ''}|${socket.authorized}`);
  });
  server.on('tlsClientError', err => errors.push(err));
  server.listen(0, '127.0.0.1');
  await once(server, 'listening');
  return { server, errors, port: server.address().port };
}

function connect(port, options) {
  return new Promise(resolve => {
    let text = '';
    let alpn;
    let failed;
    const socket = tls.connect({ host: '127.0.0.1', port, ...options }, () => {
      alpn = socket.alpnProtocol;
    });
    socket.on('data', chunk => (text += chunk));
    socket.on('error', err => (failed = err));
    socket.on('close', () => resolve({ text, alpn, failed }));
  });
}

const close = server => new Promise(resolve => server.close(resolve));
const settle = () => new Promise(resolve => setTimeout(resolve, 50));

{
  const altContext = tls.createSecureContext(altOptions);
  const seen = [];
  const { server, port, errors } = await start({
    ...serverOptions,
    SNICallback(servername, callback) {
      seen.push(servername);
      if (servername === 'alt.localhost' && seen.length % 2) setTimeout(() => callback(null, altContext), 20);
      else if (servername === 'alt.localhost') callback(null, altContext);
      else if (servername === 'fail.localhost') callback(new Error('sni refused'));
      else if (servername === 'throw.localhost') throw new Error('sni threw');
      else callback(null);
    }
  });

  const plain = await connect(port, { servername: 'localhost', ca });
  assert.strictEqual(plain.failed, undefined);
  assert.strictEqual(plain.text, 'localhost||false');

  const alt = await connect(port, { servername: 'alt.localhost', ca: altCa });
  assert.strictEqual(alt.failed, undefined);
  assert.strictEqual(alt.text, 'alt.localhost||false');

  const later = await connect(port, { servername: 'alt.localhost', ca: altCa });
  assert.strictEqual(later.failed, undefined);
  assert.strictEqual(later.text, 'alt.localhost||false');
  assert.strictEqual(errors.length, 0);

  const wrongTrust = await connect(port, { servername: 'alt.localhost', ca });
  assert.ok(wrongTrust.failed);
  await settle();
  errors.length = 0;

  const refused = await connect(port, { servername: 'fail.localhost', ca });
  assert.ok(refused.failed);
  await settle();
  assert.strictEqual(errors.length, 1);
  assert.strictEqual(errors[0].message, 'sni refused');

  const threw = await connect(port, { servername: 'throw.localhost', ca });
  assert.ok(threw.failed);
  await settle();
  assert.strictEqual(errors.length, 2);
  assert.strictEqual(errors[1].message, 'sni threw');

  const after = await connect(port, { servername: 'localhost', ca });
  assert.strictEqual(after.text, 'localhost||false');
  assert.deepStrictEqual(seen.filter(name => name === 'localhost').length, 2);

  await close(server);
}

{
  const requests = [];
  const { server, port, errors } = await start({
    ...serverOptions,
    ALPNCallback(request) {
      requests.push(request);
      if (request.protocols.includes('boom')) throw new Error('alpn threw');
      if (request.protocols.includes('none')) return undefined;
      if (request.protocols.includes('bogus')) return 'not-offered';
      return request.protocols[request.protocols.length - 1];
    }
  });

  const picked = await connect(port, { servername: 'localhost', ca, ALPNProtocols: ['a', 'b'] });
  assert.strictEqual(picked.failed, undefined);
  assert.strictEqual(picked.alpn, 'b');
  assert.strictEqual(picked.text, 'localhost|b|false');
  assert.strictEqual(requests[0].servername, 'localhost');
  assert.deepStrictEqual(requests[0].protocols, ['a', 'b']);

  const noAlpn = await connect(port, { servername: 'localhost', ca });
  assert.strictEqual(noAlpn.failed, undefined);
  assert.strictEqual(requests.length, 1);

  for (const protocols of [['none'], ['boom'], ['bogus']]) {
    const result = await connect(port, { servername: 'localhost', ca, ALPNProtocols: protocols });
    assert.ok(result.failed, protocols[0]);
  }
  await settle();
  assert.strictEqual(errors.length, 3);
  assert.strictEqual(errors[1].message, 'alpn threw');
  assert.strictEqual(errors[2].code, 'ERR_TLS_ALPN_CALLBACK_INVALID_RESULT');

  const after = await connect(port, { servername: 'localhost', ca, ALPNProtocols: ['x'] });
  assert.strictEqual(after.alpn, 'x');

  await close(server);

  assert.throws(
    () => tls.createServer({ ...serverOptions, ALPNProtocols: ['a'], ALPNCallback: () => 'a' }),
    { code: 'ERR_TLS_ALPN_CALLBACK_WITH_PROTOCOLS' }
  );
}

{
  const altContext = tls.createSecureContext({ ...altOptions, ca: altCa });
  const { server, port, errors } = await start({
    ...serverOptions,
    ca,
    requestCert: true,
    SNICallback: (servername, callback) => callback(null, servername === 'alt.localhost' ? altContext : undefined)
  });

  const home = await connect(port, { servername: 'localhost', ca, ...clientCert });
  assert.strictEqual(home.failed, undefined);
  assert.strictEqual(home.text, 'localhost||true');

  const tenant = await connect(port, { servername: 'alt.localhost', ca: altCa, ...altClientCert });
  assert.strictEqual(tenant.failed, undefined);
  assert.strictEqual(tenant.text, 'alt.localhost||true');

  const crossed = await connect(port, { servername: 'alt.localhost', ca: altCa, ...clientCert });
  assert.notStrictEqual(crossed.text, 'alt.localhost||true');

  const reversed = await connect(port, { servername: 'localhost', ca, ...altClientCert });
  assert.notStrictEqual(reversed.text, 'localhost||true');

  const anonymous = await connect(port, { servername: 'alt.localhost', ca: altCa });
  assert.notStrictEqual(anonymous.text, 'alt.localhost||true');

  await settle();
  assert.ok(errors.length >= 3);
  await close(server);
}

{
  const altContext = tls.createSecureContext({ ...altOptions, ca });
  const { server, port, errors } = await start({
    ...serverOptions,
    SNICallback: (name, done) => done(null, name === 'alt.localhost' ? altContext : null)
  });

  const anonymous = await connect(port, { servername: 'alt.localhost', ca: altCa });
  assert.strictEqual(anonymous.text, 'alt.localhost||false');
  assert.strictEqual(errors.length, 0);
  await close(server);
}

console.log('node tls sni and alpn callbacks test passed');
