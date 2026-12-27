const assert = require('node:assert');
const { AsyncLocalStorage } = require('node:async_hooks');
const cp = require('node:child_process');
const crypto = require('node:crypto');
const dns = require('node:dns');
const fs = require('node:fs');
const http = require('node:http');
const net = require('node:net');
const path = require('node:path');
const { Readable, Transform } = require('node:stream');
const tls = require('node:tls');
const zlib = require('node:zlib');

const als = new AsyncLocalStorage();
const store = () => String(als.getStore());
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const listen = (s) => new Promise((r) => s.listen(0, '127.0.0.1', () => r(s.address().port)));
const closeServer = (s) => new Promise((r) => s.close(() => r()));
const GET = (u) => `GET ${u} HTTP/1.1\r\nHost: x\r\n\r\n`;

const tlsFixture = (name) => fs.readFileSync(path.join(__dirname, 'fixtures', 'tls', name));
const tlsServerOpts = { key: tlsFixture('server-key.pem'), cert: tlsFixture('server-cert.pem') };
const tlsCa = tlsFixture('ca-cert.pem');

let finished = false;
process.on('exit', () => assert.strictEqual(finished, true, 'test stalled before finishing'));

async function testNetRawDataIsolation() {
  const seen = [];
  const s = net.createServer((k) => {
    k.on('data', (d) => {
      const before = store();
      als.enterWith(String(d));
      seen.push(`${d} before ${before}`);
    });
  });
  const p = await listen(s);
  const c = net.connect(p, '127.0.0.1');
  c.write('1');
  await sleep(30);
  const d = net.connect(p, '127.0.0.1');
  d.write('2');
  await sleep(30);
  c.write('3');
  await sleep(30);
  c.destroy();
  d.destroy();
  await closeServer(s);
  assert.deepStrictEqual(seen, ['1 before undefined', '2 before undefined', '3 before undefined']);
}

async function testNetEnterInConnection() {
  let n = 0;
  const seen = [];
  const s = net.createServer((k) => {
    seen.push(`conn ${store()}`);
    als.enterWith('c' + (++n));
    k.on('data', (d) => seen.push(`${d} ${store()}`));
    k.on('close', () => seen.push(`close ${store()}`));
  });
  const p = await listen(s);
  const c = net.connect(p, '127.0.0.1');
  c.write('A');
  await sleep(30);
  const d = net.connect(p, '127.0.0.1');
  d.write('B');
  await sleep(30);
  c.write('C');
  await sleep(30);
  c.destroy();
  d.destroy();
  await sleep(30);
  await closeServer(s);
  assert.deepStrictEqual(seen, [
    'conn undefined',
    'A undefined',
    'conn undefined',
    'B undefined',
    'C undefined',
    'close undefined',
    'close undefined',
  ]);
}

async function testHttpEnterInConnection() {
  let n = 0;
  const seen = [];
  const s = http.createServer((q, r) => {
    seen.push(`${q.url} ${store()}`);
    r.end('x');
  });
  s.on('connection', () => {
    seen.push(`conn ${store()}`);
    als.enterWith('c' + (++n));
  });
  const p = await listen(s);
  const c = net.connect(p, '127.0.0.1');
  c.write(GET('/1'));
  await sleep(30);
  const d = net.connect(p, '127.0.0.1');
  d.write(GET('/2'));
  await sleep(30);
  c.write(GET('/3'));
  await sleep(30);
  c.destroy();
  d.destroy();
  await closeServer(s);
  assert.deepStrictEqual(seen, [
    'conn undefined',
    '/1 undefined',
    'conn undefined',
    '/2 undefined',
    '/3 undefined',
  ]);
}

async function testHttpReqAsyncAndResEvents() {
  const seen = [];
  const s = http.createServer(async (q, r) => {
    seen.push(`${q.url} before ${store()}`);
    als.enterWith(q.url);
    await sleep(15);
    seen.push(`${q.url} await ${store()}`);
    r.on('finish', () => seen.push(`${q.url} finish ${store()}`));
    r.on('close', () => seen.push(`${q.url} close ${store()}`));
    r.end('x', () => seen.push(`${q.url} endcb ${store()}`));
    setImmediate(() => seen.push(`${q.url} immediate ${store()}`));
    process.nextTick(() => seen.push(`${q.url} tick ${store()}`));
  });
  const p = await listen(s);
  const c = net.connect(p, '127.0.0.1');
  c.write(GET('/1'));
  await sleep(5);
  const d = net.connect(p, '127.0.0.1');
  d.write(GET('/2'));
  await sleep(80);
  c.destroy();
  d.destroy();
  await closeServer(s);

  for (const id of ['/1', '/2']) {
    assert.ok(seen.includes(`${id} before undefined`), `${id} before`);
    assert.ok(seen.includes(`${id} await ${id}`), `${id} await`);
    assert.ok(seen.includes(`${id} finish ${id}`), `${id} finish`);
    assert.ok(seen.includes(`${id} close ${id}`), `${id} close`);
    assert.ok(seen.includes(`${id} endcb ${id}`), `${id} endcb`);
    assert.ok(seen.includes(`${id} tick ${id}`), `${id} tick`);
    assert.ok(seen.includes(`${id} immediate ${id}`), `${id} immediate`);
  }
}

async function testHttpBodyChunks() {
  const seen = [];
  const s = http.createServer((q, r) => {
    als.enterWith(q.url);
    q.on('data', () => seen.push(`${q.url} data ${store()}`));
    q.on('end', () => {
      seen.push(`${q.url} end ${store()}`);
      r.end('x');
    });
  });
  const p = await listen(s);
  const POST = (u) => `POST ${u} HTTP/1.1\r\nHost: x\r\nContent-Length: 2\r\n\r\na`;
  const c = net.connect(p, '127.0.0.1');
  c.write(POST('/1'));
  await sleep(25);
  const d = net.connect(p, '127.0.0.1');
  d.write(POST('/2'));
  await sleep(25);
  c.write('b');
  await sleep(25);
  d.write('b');
  await sleep(25);
  c.destroy();
  d.destroy();
  await closeServer(s);
  assert.deepStrictEqual(seen, [
    '/1 data /1',
    '/2 data /2',
    '/1 data undefined',
    '/1 end undefined',
    '/2 data undefined',
    '/2 end undefined',
  ]);
}

async function testHttpPipelinedIsolation() {
  for (const mode of ['enterWith', 'run']) {
    const seen = [];
    const s = http.createServer((q, r) => {
      seen.push(`${q.url} before ${store()}`);
      const finish = () => {
        r.on('finish', () => seen.push(`${q.url} finish ${store()}`));
        setTimeout(() => r.end('x', () => seen.push(`${q.url} endcb ${store()}`)), 15);
      };
      if (mode === 'enterWith') {
        als.enterWith(q.url);
        finish();
      } else {
        als.run(q.url, finish);
      }
    });
    const p = await listen(s);
    const c = net.connect(p, '127.0.0.1');
    c.write(GET('/1') + GET('/2') + GET('/3'));
    await sleep(140);
    c.destroy();
    await closeServer(s);

    for (const id of ['/1', '/2', '/3']) {
      assert.ok(seen.includes(`${id} before undefined`), `${mode}: ${id} leaked (${JSON.stringify(seen)})`);
      assert.ok(seen.includes(`${id} finish ${id}`), `${mode}: ${id} finish lost store`);
      assert.ok(seen.includes(`${id} endcb ${id}`), `${mode}: ${id} endcb lost store`);
    }
  }
}

async function testRootBeforeServerAndListenInRun() {
  // Server created & listened inside root context retains it across requests after leaving root
  {
    const seen = [];
    let s;
    const p = await als.run('root', () => {
      s = http.createServer((q, r) => {
        seen.push(`${q.url} ${store()}`);
        als.enterWith(q.url);
        r.end('x');
      });
      return listen(s);
    });
    const c = net.connect(p, '127.0.0.1');
    c.write(GET('/1'));
    await sleep(25);
    c.write(GET('/2'));
    await sleep(25);
    const d = net.connect(p, '127.0.0.1');
    d.write(GET('/3'));
    await sleep(25);
    c.destroy();
    d.destroy();
    await closeServer(s);
    assert.deepStrictEqual(seen, ['/1 root', '/2 root', '/3 root']);
  }

  // listen() inside als.run propagates to server connections
  {
    const seen = [];
    const s = http.createServer((q, r) => {
      seen.push(`${q.url} ${store()}`);
      r.end('x');
    });
    const p = await als.run('L', () => listen(s));
    const c = net.connect(p, '127.0.0.1');
    c.write(GET('/1'));
    await sleep(30);
    c.destroy();
    await closeServer(s);
    assert.deepStrictEqual(seen, ['/1 L']);
  }
}

async function testClientEventsAndDestroyInRun() {
  {
    const seen = [];
    const s = net.createServer((k) => k.end('hi'));
    const p = await listen(s);
    als.run('run', () => {
      const c = net.connect(p, '127.0.0.1');
      for (const e of ['connect', 'data', 'end', 'close']) c.on(e, () => seen.push(`${e} ${store()}`));
    });
    await sleep(40);
    const c2 = net.connect(p, '127.0.0.1');
    c2.on('connect', () => als.enterWith('E'));
    c2.on('data', () => seen.push(`c2 data ${store()}`));
    c2.on('close', () => seen.push(`c2 close ${store()}`));
    await sleep(40);
    seen.push(`after ${store()}`);
    await closeServer(s);
    assert.deepStrictEqual(seen, [
      'connect run',
      'data run',
      'end run',
      'close run',
      'c2 data undefined',
      'c2 close undefined',
      'after undefined',
    ]);
  }

  {
    const seen = [];
    const srv = net.createServer((k) => {
      k.on('error', () => {});
      k.on('close', () => seen.push(`srv close ${store()}`));
      setTimeout(() => als.run('D', () => k.destroy()), 10);
    });
    const p = await listen(srv);
    const c = net.connect(p, '127.0.0.1');
    c.on('close', () => seen.push(`cli close ${store()}`));
    c.on('end', () => seen.push(`cli end ${store()}`));
    c.resume();
    await sleep(60);
    await closeServer(srv);
    assert.strictEqual(seen.length, 3);
    for (const line of seen) assert.ok(line.endsWith(' undefined'), `destroyInRun leaked: ${line}`);
  }
}

async function testStreamsZlibFsChild() {
  // zlib created outside run sees undefined; created inside run('Z') sees 'Z'
  {
    const seen = [];
    const z = zlib.createGzip();
    z.on('data', () => seen.push(`data ${store()}`));
    z.on('end', () => seen.push(`end ${store()}`));
    als.run('W', () => {
      z.write('x');
      z.end('y');
    });
    await sleep(50);
    assert.ok(seen.length >= 2);
    for (const line of seen) assert.ok(line.endsWith(' undefined'), `zlib leaked: ${line}`);
  }
  {
    const seen = [];
    const z = als.run('Z', () => zlib.createGzip());
    z.on('data', () => seen.push(`data ${store()}`));
    z.on('end', () => seen.push(`end ${store()}`));
    als.run('W', () => {
      z.write('x');
      z.end('y');
    });
    await sleep(50);
    assert.ok(seen.length >= 2);
    for (const line of seen) assert.ok(line.endsWith(' Z'), `zlib lost creation store: ${line}`);
  }

  // JS Readable and Transform keep caller store
  {
    const seen = [];
    const r = new Readable({ read() {} });
    r.on('data', () => seen.push(`r ${store()}`));
    await sleep(5);
    als.run('W', () => r.push('x'));
    await sleep(10);
    const t = new Transform({ transform(c, e, f) { f(null, c); } });
    t.on('data', () => seen.push(`t ${store()}`));
    await sleep(5);
    als.run('W', () => t.write('x'));
    await sleep(10);
    assert.deepStrictEqual(seen, ['r W', 't W']);
  }

  // fs.createReadStream
  {
    const seen = [];
    const s = fs.createReadStream(__filename);
    als.run('W', () => s.on('data', () => seen.push(`data ${store()}`)));
    s.on('close', () => seen.push(`close ${store()}`));
    await sleep(50);
    assert.ok(seen.length >= 2);
    for (const line of seen) assert.ok(line.endsWith(' undefined'), `fsStream leaked: ${line}`);
  }

  // child_process spawn exit enterWith does not leak to second child
  {
    await new Promise((r) => cp.spawn('true').on('exit', () => { als.enterWith('X'); r(); }));
    await sleep(10);
    const next = await new Promise((r) => cp.spawn('true').on('exit', () => r(store())));
    assert.strictEqual(next, 'undefined');
  }
}

async function testThrowingListenerAndHostSweep() {
  // Throwing listener preserves uncaughtException context without leaking to subsequent reads
  {
    const seen = [];
    const onUncaught = () => seen.push(`uncaught ${store()}`);
    process.on('uncaughtException', onUncaught);
    let n = 0;
    const s = net.createServer((k) => {
      k.on('data', (d) => {
        seen.push(`${d} ${store()}`);
        if (n++ === 0) {
          als.enterWith('T');
          throw new Error('boom');
        }
      });
    });
    const p = await listen(s);
    const c = net.connect(p, '127.0.0.1');
    c.write('1');
    await sleep(30);
    c.write('2');
    await sleep(30);
    const d = net.connect(p, '127.0.0.1');
    d.write('3');
    await sleep(30);
    c.destroy();
    d.destroy();
    await closeServer(s);
    process.off('uncaughtException', onUncaught);
    assert.deepStrictEqual(seen, ['1 undefined', 'uncaught T', '2 undefined', '3 undefined']);
  }

  // Host callback sweep: enterWith inside any host callback must not leak to next connection
  async function checkNoLeak(name, start) {
    let done;
    const p = new Promise((r) => { done = r; });
    let nextSeen = null;
    const s = net.createServer((k) => {
      nextSeen = store();
      k.destroy();
    });
    const port = await listen(s);
    start(() => { als.enterWith(name); done(); });
    await p;
    await sleep(15);
    await new Promise((r) => {
      als.exit(() => {
        const c = net.connect(port, '127.0.0.1');
        c.on('close', r);
        c.on('error', () => {});
      });
    });
    await sleep(15);
    await closeServer(s);
    assert.strictEqual(nextSeen, 'undefined', `${name} leaked ambient context: ${nextSeen}`);
  }

  await checkNoLeak('fs.readFile', (f) => fs.readFile(__filename, f));
  await checkNoLeak('fs.stat', (f) => fs.stat(__filename, f));
  await checkNoLeak('dns.lookup', (f) => dns.lookup('localhost', f));
  await checkNoLeak('exec', (f) => cp.exec('true', f));
  await checkNoLeak('spawn.exit', (f) => cp.spawn('true').on('exit', f));
  await checkNoLeak('gzip', (f) => zlib.gzip('x', f));
  await checkNoLeak('randomBytes', (f) => crypto.randomBytes(8, f));
  await checkNoLeak('setTimeout', (f) => setTimeout(f, 1));
  await checkNoLeak('setImmediate', (f) => setImmediate(f));
  await checkNoLeak('nextTick', (f) => process.nextTick(f));
  await checkNoLeak('listening', (f) => { const s = net.createServer(); s.listen(0, () => { f(); s.close(); }); });
  await checkNoLeak('server.close', (f) => { const s = net.createServer(); s.listen(0, () => s.close(f)); });
  await checkNoLeak('spawn.stdout', (f) => cp.spawn('echo', ['x']).stdout.once('data', f));
  await checkNoLeak('fs.createReadStream', (f) => fs.createReadStream(__filename).once('data', f));
}

async function testTlsHostIsolation() {
  const seen = [];
  let n = 0;
  const s = tls.createServer(tlsServerOpts, (k) => {
    seen.push(`conn ${store()}`);
    als.enterWith('tls' + (++n));
    k.on('data', (d) => {
      seen.push(`data ${d} ${store()}`);
      als.enterWith('data' + d);
      k.end('ok');
    });
    k.on('close', () => seen.push(`close ${store()}`));
  });
  const p = await listen(s);

  for (const tag of ['1', '2']) {
    const c = tls.connect({ host: '127.0.0.1', port: p, servername: 'localhost', ca: tlsCa });
    c.on('error', assert.ifError);
    c.write(tag);
    c.resume();
    await new Promise((r) => c.once('close', r));
    await sleep(20);
  }
  await closeServer(s);
  assert.deepStrictEqual(seen, [
    'conn undefined',
    'data 1 undefined',
    'close undefined',
    'conn undefined',
    'data 2 undefined',
    'close undefined',
  ]);
}

async function testTlsWriteCallbackKeepsCallerStore() {
  const s = tls.createServer(tlsServerOpts, (k) => k.on('error', () => {}).resume());
  const p = await listen(s);
  const c = tls.connect({ host: '127.0.0.1', port: p, servername: 'localhost', ca: tlsCa });
  c.on('error', assert.ifError);
  const write = (tag) => new Promise((r) => als.run(tag, () => c.write(tag, () => r(store()))));

  await new Promise((r) => c.once('secureConnect', r));
  assert.strictEqual(await write('a'), 'a');
  assert.strictEqual(await write('b'), 'b');
  c.destroy();
  await closeServer(s);
}

async function testHttpHandlerStartsOutsideResumersStore() {
  const seen = [];
  const s = http.createServer((q, r) => {
    seen.push(store());
    als.run(q.url, () => {
      setTimeout(() => {
        q.on('data', () => {});
        q.on('end', () => r.end('x'));
      }, 20);
    });
  });
  const p = await listen(s);
  const c = net.connect(p, '127.0.0.1');
  c.resume();
  const post = (u, n) => `POST ${u} HTTP/1.1\r\nHost: x\r\nContent-Length: ${n}\r\n\r\n${'b'.repeat(n)}`;
  for (let i = 0; i < 6; i++) {
    c.write(post('/u' + i, i % 2 ? 200000 : 10));
    await sleep(5);
  }
  for (let i = 0; i < 100 && seen.length < 6; i++) await sleep(20);
  c.destroy();
  await closeServer(s);
  assert.deepStrictEqual(seen, Array(6).fill('undefined'));
}

async function testTlsServerCallbacksDoNotLeakStore() {
  const seen = [];
  const s = tls.createServer({
    ...tlsServerOpts,
    SNICallback(name, cb) {
      seen.push('sni ' + store());
      als.enterWith('sni');
      cb(null, null);
    },
    ALPNCallback({ protocols }) {
      seen.push('alpn ' + store());
      als.enterWith('alpn');
      return protocols[0];
    },
  }, (k) => {
    seen.push('conn ' + store());
    k.on('error', () => {});
    k.end();
  });
  const p = await listen(s);
  const c = tls.connect({ host: '127.0.0.1', port: p, servername: 'localhost', ca: tlsCa, ALPNProtocols: ['h1'] });
  c.on('error', assert.ifError);
  c.resume();
  await new Promise((r) => c.once('close', r));
  await closeServer(s);
  // the order of the two callbacks is up to the TLS library
  assert.deepStrictEqual(seen.sort(), ['alpn undefined', 'conn undefined', 'sni undefined']);
}

async function testSocketTimeoutKeepsCallerStore() {
  for (const [s, connect, ready] of [
    [net.createServer((k) => k.on('error', () => {})), (p) => net.connect(p, '127.0.0.1'), 'connect'],
    [
      tls.createServer(tlsServerOpts, (k) => k.on('error', () => {})),
      (p) => tls.connect({ host: '127.0.0.1', port: p, servername: 'localhost', ca: tlsCa }),
      'secureConnect',
    ],
  ]) {
    const p = await listen(s);
    const c = als.run('connect', () => connect(p));
    c.on('error', () => {});
    await new Promise((r) => c.once(ready, r));
    const fired = (arm) => new Promise((r) => {
      c.once('timeout', () => r(store()));
      arm();
    });
    assert.strictEqual(await fired(() => als.run('T', () => c.setTimeout(20))), 'T');
    assert.strictEqual(await fired(() => als.exit(() => c.setTimeout(20))), 'undefined');
    c.destroy();
    await closeServer(s);
  }
}

(async () => {
  await testHttpHandlerStartsOutsideResumersStore();
  await testTlsServerCallbacksDoNotLeakStore();
  await testSocketTimeoutKeepsCallerStore();
  await testNetRawDataIsolation();
  await testNetEnterInConnection();
  await testHttpEnterInConnection();
  await testHttpReqAsyncAndResEvents();
  await testHttpBodyChunks();
  await testHttpPipelinedIsolation();
  await testRootBeforeServerAndListenInRun();
  await testClientEventsAndDestroyInRun();
  await testStreamsZlibFsChild();
  await testThrowingListenerAndHostSweep();
  await testTlsHostIsolation();
  await testTlsWriteCallbackKeepsCallerStore();
  finished = true;
  console.log('PASS: async context isolation across net, tls, http, streams, zlib, fs, child_process');
})().catch((err) => {
  console.error(err);
  process.exit(1);
});
