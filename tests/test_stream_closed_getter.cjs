const assert = require('node:assert/strict');
const fs = require('node:fs');
const { Stream, Readable, Writable, Duplex, Transform, PassThrough } = require('node:stream');

for (const C of [Readable, Writable]) {
  const desc = Object.getOwnPropertyDescriptor(C.prototype, 'closed');
  assert.equal(typeof desc.get, 'function', C.name);
  assert.equal(desc.set, undefined, C.name);
  assert.equal(desc.enumerable, false, C.name);
  assert.equal(desc.configurable, false, C.name);
}

for (const C of [Stream, Duplex, Transform, PassThrough]) {
  assert.equal(Object.getOwnPropertyDescriptor(C.prototype, 'closed'), undefined, C.name);
}

assert.equal(new Stream().closed, undefined);

const pending = [];
const streams = [
  new Readable({ read() {} }),
  new Writable({ write(chunk, enc, cb) { cb(); } }),
  new Duplex({ read() {}, write(chunk, enc, cb) { cb(); } }),
  new PassThrough(),
  fs.createReadStream(__filename),
];

for (const s of streams) {
  assert.equal(s.closed, false, s.constructor.name);
  assert.equal(Object.getOwnPropertyDescriptor(s, 'closed'), undefined, s.constructor.name);
  s.closed = true;
  assert.equal(s.closed, false, s.constructor.name);
  pending.push(new Promise(resolve => s.on('close', () => {
    assert.equal(s.closed, true, s.constructor.name);
    resolve();
  })));
  s.destroy();
}

let done = false;
Promise.all(pending).then(() => { done = true; });
process.on('exit', () => assert.equal(done, true));
