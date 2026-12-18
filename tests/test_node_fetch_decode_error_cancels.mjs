import assert from 'node:assert';
import http from 'node:http';
import zlib from 'node:zlib';

const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));
const body = zlib.gzipSync(Buffer.alloc(8 << 20, 'x'), { level: 1 });

let dropped = false;
let sentAfterJunk = 0;

const server = http.createServer(async (req, res) => {
  res.on('error', () => {});
  res.socket.on('close', () => (dropped = true));
  res.writeHead(200, { 'content-encoding': 'gzip' });
  res.write(body.subarray(0, body.length >> 1));
  await sleep(100);
  res.write(Buffer.alloc(4096, 7));

  for (let i = 0; i < 60 && !dropped; i++) {
    await sleep(50);
    res.write(Buffer.alloc(65536, 7));
    sentAfterJunk += 65536;
  }
  res.end();
});

await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));

const response = await fetch(`http://127.0.0.1:${server.address().port}/`);
await sleep(400);
await assert.rejects(response.arrayBuffer());

for (let i = 0; i < 40 && !dropped; i++) await sleep(50);
assert.ok(dropped, `the connection stayed open; the server sent ${sentAfterJunk} more bytes`);

server.close();
server.closeAllConnections();
console.log('node fetch decode error cancels test passed');
