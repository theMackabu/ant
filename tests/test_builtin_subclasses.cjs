const assert = require('node:assert');
const crypto = require('node:crypto');
const http = require('node:http');
const zlib = require('node:zlib');
const tls = require('node:tls');
const { ChildProcess } = require('node:child_process');

const extend = (Base) => class extends Base {
  field = 'field';
  own() { return this.field; }
};

const check = (object, Base, Derived) => {
  assert.ok(object instanceof Derived && object instanceof Base, Base.name);
  assert.strictEqual(Object.getPrototypeOf(object), Derived.prototype, Base.name);
  assert.strictEqual(object.own(), 'field', Base.name);
  return object;
};

const make = (Base, ...args) => {
  const Derived = extend(Base);
  return check(new Derived(...args), Base, Derived);
};

const query = make(URLSearchParams, 'a=1&b=2');
query.append('c', '3');
assert.strictEqual(query.toString(), 'a=1&b=2&c=3');
for (const init of [{ a: 1 }, [['a', '1']], new URLSearchParams('a=1')]) assert.strictEqual(make(URLSearchParams, init).get('a'), '1');
assert.strictEqual(Object.getPrototypeOf(new URLSearchParams()), URLSearchParams.prototype);
assert.strictEqual(Object.getPrototypeOf(new URL('http://a/?x=1').searchParams), URLSearchParams.prototype);

make(ChildProcess);
make(tls.SecureContext);

const text = Buffer.from('compressed '.repeat(500));
const run = (stream, input) => new Promise((resolve, reject) => {
  const chunks = [];
  stream.on('data', (chunk) => chunks.push(chunk)).on('end', () => resolve(Buffer.concat(chunks))).on('error', reject);
  stream.end(input);
});

const compress = async () => {
  const pairs = [['Gzip', 'Gunzip'], ['Gzip', 'Unzip'], ['Deflate', 'Inflate'], ['DeflateRaw', 'InflateRaw'], ['BrotliCompress', 'BrotliDecompress']];
  for (const [pack, unpack] of pairs) {
    const packed = await run(make(zlib[pack]), text);
    assert.ok(packed.length < text.length / 10, pack);
    assert.ok((await run(make(zlib[unpack]), packed)).equals(text), unpack);
    assert.strictEqual(Object.getPrototypeOf(zlib[`create${pack}`]()), zlib[pack].prototype);
  }
  let chunks = 0;
  class Counted extends zlib.Gzip {
    _transform(chunk, encoding, callback) { chunks++; super._transform(chunk, encoding, callback); }
  }
  assert.ok(zlib.gunzipSync(await run(new Counted(), text)).equals(text));
  assert.ok(chunks > 0);
};

const serve = () => new Promise((resolve) => {
  const server = http.createServer((request, response) => {
    response.writeHead(200, { 'content-type': 'text/event-stream' });
    response.write('data: hello\n\n');
  });
  server.on('upgrade', (request, socket) => {
    const accept = crypto.createHash('sha1').update(request.headers['sec-websocket-key'] + '258EAFA5-E914-47DA-95CA-C5AB0DC85B11').digest('base64');
    socket.on('error', () => {});
    socket.write(`HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ${accept}\r\n\r\n`);
    socket.write(Buffer.concat([Buffer.from([0x81, 5]), Buffer.from('hello')]));
  });
  server.listen(0, '127.0.0.1', () => resolve(server));
});

const receive = (Base, url) => new Promise((resolve, reject) => {
  const Derived = extend(Base);
  const source = check(new Derived(url), Base, Derived);
  source.onmessage = function (event) {
    try {
      assert.strictEqual(this, source);
      assert.strictEqual(this.own(), 'field');
      assert.strictEqual(event.data, 'hello');
      resolve(source);
    } catch (error) { reject(error); }
  };
  source.onerror = () => reject(new Error(`${Base.name} failed`));
});

(async () => {
  await compress();
  const server = await serve(), address = `127.0.0.1:${server.address().port}`;
  if (typeof EventSource === 'function') (await receive(EventSource, `http://${address}/`)).close();
  const socket = await receive(WebSocket, `ws://${address}/`);
  socket.onerror = null;
  socket.close();
  console.log('ok');
  process.exit(0);
})();
