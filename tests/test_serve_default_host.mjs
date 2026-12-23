import assert from 'node:assert/strict';
import http from 'node:http';
import net from 'node:net';

const server = Ant.serve({ port: 0, fetch: request => new Response(new URL(request.url).pathname) });
assert.ok(['::', '0.0.0.0'].includes(server.hostname), server.hostname);
assert.equal(await (await fetch(`http://127.0.0.1:${server.port}/v4`)).text(), '/v4');
assert.equal(await (await fetch(`${server.url}/url`)).text(), '/url');

const bare = await new Promise(resolve => {
  const socket = net.connect(server.port, '127.0.0.1');
  let data = '';
  socket.on('data', chunk => { data += chunk; });
  socket.on('end', () => resolve(data));
  socket.end('GET /no-host HTTP/1.0\r\n\r\n');
});
assert.equal(bare.split('\r\n\r\n')[1], '/no-host');

if (server.hostname === '::') {
  assert.equal(String(server.url), `http://[::]:${server.port}`);
  assert.equal(await (await fetch(`http://[::1]:${server.port}/v6`)).text(), '/v6');

  const node = http.createServer((request, response) => response.end(request.headers.host));
  await new Promise(resolve => node.listen(0, '::', resolve));
  const { port } = node.address();
  assert.equal(await (await fetch(`http://[::1]:${port}/`)).text(), `[::1]:${port}`);
  node.close();
}

const pinned = Ant.serve({ port: 0, hostname: '127.0.0.1', fetch: () => new Response('pinned') });
assert.equal(pinned.hostname, '127.0.0.1');
pinned.stop();
server.stop();
console.log('ok');
