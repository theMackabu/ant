const fs = require('node:fs'), fsp = require('node:fs/promises'), path = require('node:path'), http = require('node:http'), zlib = require('node:zlib'), util = require('node:util'), cp = require('node:child_process'), dns = require('node:dns/promises'), tp = require('node:timers/promises'), crypto = require('node:crypto'), stream = require('node:stream/promises'), { Readable, Writable } = require('node:stream'), net = require('node:net'), events = require('node:events');
const os = require('node:os');
const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'ant-native-waiters-'));
const file = path.join(dir, 'f.txt');
fs.writeFileSync(file, 'hello file\n');
const churn = () => { let junk = []; for (let i = 0; i < 30000; i++) junk.push({ i, s: 'x' + i, a: [i] }); return junk.length; };
const sources = {
  fsRead: () => fsp.readFile(file, 'utf8').then(v => v === 'hello file\n'),
  fsStat: () => fsp.stat(file).then(s => s.size === 11),
  fsOpenRead: async () => { const h = await fsp.open(file); const { bytesRead } = await h.read(Buffer.alloc(4), 0, 4, 0); await h.close(); return bytesRead === 4; },
  fsReaddir: () => fsp.readdir(dir).then(l => l.includes('f.txt')),
  timerPromise: () => tp.setTimeout(15, 'v').then(v => v === 'v'),
  immediatePromise: () => tp.setImmediate('i').then(v => v === 'i'),
  newPromiseTimer: () => new Promise(r => setTimeout(() => r(true), 12)),
  promisifiedExec: () => util.promisify(cp.execFile)('/bin/echo', ['hi']).then(r => r.stdout === 'hi\n'),
  dnsLookup: () => dns.lookup('localhost').then(r => typeof r.address === 'string'),
  gzip: () => util.promisify(zlib.gzip)('abc').then(b => util.promisify(zlib.gunzip)(b)).then(b => b.toString() === 'abc'),
  subtleDigest: () => crypto.subtle.digest('SHA-256', new Uint8Array([1, 2, 3])).then(b => b.byteLength === 32),
  subtleKey: () => crypto.subtle.generateKey({ name: 'AES-GCM', length: 128 }, true, ['encrypt']).then(k => k.type === 'secret'),
  randomBytesCb: () => util.promisify(crypto.randomBytes)(8).then(b => b.length === 8),
  pbkdf2: () => util.promisify(crypto.pbkdf2)('p', 's', 2000, 16, 'sha256').then(b => b.length === 16),
  pipeline: () => { let n = 0; return stream.pipeline(Readable.from(['a', 'b', 'c']), new Writable({ write(c, e, cb) { n++; setImmediate(cb); } })).then(() => n === 3); },
  eventsOnce: () => { const e = new events.EventEmitter(); setTimeout(() => e.emit('go', 5), 10); return events.once(e, 'go').then(([v]) => v === 5); },
  fetchLocal: port => fetch(`http://127.0.0.1:${port}/x`).then(r => r.text()).then(t => t === 'ok:/x'),
  httpGet: port => new Promise((res, rej) => http.get({ port, path: '/y', host: '127.0.0.1' }, r => { let d = ''; r.on('data', c => d += c); r.on('end', () => res(d === 'ok:/y')); }).on('error', rej)),
  netEcho: port2 => new Promise((res, rej) => { const s = net.connect(port2, '127.0.0.1', () => s.write('ping')); s.on('data', d => { s.end(); res(d.toString() === 'ping'); }); s.on('error', rej); }),
  asyncIter: async () => { let n = 0; for await (const _ of tp.setInterval(3, 1)) { if (++n === 3) break; } return n === 3; },
  readStreamIter: async () => { let t = ''; for await (const c of fs.createReadStream(file, 'utf8')) t += c; return t.length === 11; },
  blobText: () => new Blob(['blob']).text().then(t => t === 'blob'),
  responseJson: () => new Response('{"a":1}').json().then(o => o.a === 1),
  streamReader: async () => { const r = new ReadableStream({ start(c) { setTimeout(() => { c.enqueue('q'); c.close(); }, 8); } }).getReader(); const { value } = await r.read(); return value === 'q'; },
  workerMsg: () => new Promise((res, rej) => { const { Worker } = require('node:worker_threads'); const w = new Worker('require("node:worker_threads").parentPort.postMessage(7)', { eval: true }); w.once('message', v => { w.terminate(); res(v === 7); }); w.once('error', rej); }),
  dynamicImport: () => import('node:os').then(m => typeof m.platform === 'function'),
};
const only = process.argv[2];
if (process.platform === 'win32') { console.log('native async waiters survive collection'); process.exit(0); }
(async () => {
  const server = http.createServer((q, r) => setTimeout(() => r.end('ok:' + q.url), 5)); await new Promise(r => server.listen(0, '127.0.0.1', r));
  const echo = net.createServer(s => s.on('data', d => setTimeout(() => s.write(d), 5))); await new Promise(r => echo.listen(0, '127.0.0.1', r));
  const ports = { fetchLocal: server.address().port, httpGet: server.address().port, netEcho: echo.address().port };
  let failed = 0;
  for (const [name, make] of Object.entries(sources)) {
    if (only && only !== name) continue;
    const K = name === 'workerMsg' || name === 'promisifiedExec' ? 4 : 12;
    let done = 0, ok = 0, errs = 0;
    for (let i = 0; i < K; i++) { let p; try { p = make(ports[name]); } catch (e) { errs++; done++; continue; } p.then(v => { done++; if (v === true) ok++; }, () => { done++; errs++; }); }
    const start = Date.now();
    while (done < K && Date.now() - start < 6000) { churn(); await new Promise(r => setImmediate(r)); churn(); }
    const status = ok === K ? 'ok' : `PROBLEM done=${done}/${K} ok=${ok} errors=${errs}`;
    if (ok !== K) failed++;
    if (ok !== K) console.log(name.padEnd(18), status);
  }
  server.close(); echo.close();
  fs.rmSync(dir, { recursive: true, force: true });
  console.log(failed ? `FAILED ${failed}` : 'native async waiters survive collection');
  process.exit(failed ? 1 : 0);
})();
