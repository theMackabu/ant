const assert = require('node:assert/strict');
const { spawnSync } = require('node:child_process');

const cases = [
  ["require('node:net').connect(1, '127.0.0.1')", 'connect ECONNREFUSED 127.0.0.1:1', { code: 'ECONNREFUSED', syscall: 'connect', address: '127.0.0.1', port: 1 }],
  ["require('node:net').connect('/no/such/socket')", 'connect ENOENT /no/such/socket', { code: 'ENOENT', syscall: 'connect', address: '/no/such/socket' }],
  ["require('node:net').connect(80, 'nope.invalid')", 'getaddrinfo ENOTFOUND nope.invalid', { code: 'ENOTFOUND', syscall: 'getaddrinfo', hostname: 'nope.invalid' }],
  ["require('node:tls').connect(1, '127.0.0.1')", 'connect ECONNREFUSED 127.0.0.1:1', { code: 'ECONNREFUSED', syscall: 'connect' }],
  ["require('node:fs').createReadStream('/no/such/file').resume()", /ENOENT/, { code: 'ENOENT' }],
  ["require('node:fs').createWriteStream('/no/such/file')", /ENOENT/, { code: 'ENOENT' }],
  ["(z => { z.end('garbage'); return z; })(require('node:zlib').createGunzip())", 'incorrect header check', {}],
  ["new (require('node:stream').Readable)({ read() {} }).destroy(new Error('boom'))", 'boom', {}],
  ["(w => { w.write('x'); return w; })(new (require('node:stream').Writable)({ write(c, e, done) { done(new Error('boom')); } }))", 'boom', {}],
];

function run(source) {
  const { status, stdout, stderr } = spawnSync(process.execPath, ['-e', source], { encoding: 'utf8' });
  return { status, stdout: stdout.trim(), stderr };
}

const print = `error => console.log(JSON.stringify({ message: error.message, ...error }))`;

for (const [source, message, fields] of cases) {
  const unhandled = run(`${source}; setTimeout(() => console.log('survived'), 500);`);
  assert.equal(unhandled.status, 1, source);
  assert.equal(unhandled.stdout, '', source);

  for (const handled of [`${source}.on('error', ${print})`, `process.on('uncaughtException', ${print}); ${source}`]) {
    const { status, stdout, stderr } = run(handled);
    assert.equal(stderr, '', handled);
    assert.equal(status, 0, handled);
    const error = JSON.parse(stdout);
    if (message instanceof RegExp) assert.match(error.message, message);
    else assert.equal(error.message, message);
    for (const key of Object.keys(fields)) assert.equal(error[key], fields[key], `${source} ${key}`);
  }
}

const quiet = `const { Readable, Writable, pipeline, finished } = require('node:stream');
  const failing = () => new Readable({ read() { this.destroy(new Error('boom')); } });
  const seen = [];
  pipeline(failing(), new Writable({ write(c, e, done) { done(); } }), error => seen.push(error.message));
  finished(failing().resume(), error => seen.push(error.message));
  (async () => { for await (const chunk of failing()); })().catch(error => seen.push(error.message));
  setTimeout(() => console.log(seen.length), 50);`;
assert.deepEqual(run(quiet), { status: 0, stdout: '3', stderr: '' });

const throwing = `const net = require('node:net');
  const server = net.createServer(socket => {
    socket.on('error', () => { throw new Error('from listener'); });
    try { socket.destroy(new Error('boom')); } catch (error) { console.log(error.message); }
    server.close();
  }).listen(0, '127.0.0.1', () => net.connect(server.address().port, '127.0.0.1').resume());`;
if (process.versions.ant) assert.deepEqual(run(throwing), { status: 0, stdout: 'from listener', stderr: '' });

const swallowed = `const net = require('node:net');
  const server = net.createServer(socket => {
    try { socket.destroy(new Error('boom')); } catch {}
    setTimeout(() => console.log('survived'), 100);
  }).listen(0, '127.0.0.1', () => net.connect(server.address().port, '127.0.0.1').on('error', () => {}).resume());`;
assert.equal(run(swallowed).status, 1);

console.log('unhandled native errors ok');
