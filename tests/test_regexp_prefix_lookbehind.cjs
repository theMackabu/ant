const assert = require('node:assert/strict');

// Vite uses this assertion to distinguish a Wasm import from a nested URL.
const init = /(?<![?#].*)\.wasm\?init/;
for (let i = 0; i < 4; i++) {
  assert.equal(init.exec('/dir/file.wasm?init').index, 9);
  assert.equal(init.test('/a?file=b.wasm?init'), false);
  assert.equal(init.test('/a#file.wasm?init'), false);
  assert.equal(init.test('a'.repeat(1024) + '.wasm?init'), true);
  assert.equal(init.test('?' + 'a'.repeat(1024) + '.wasm?init'), false);
}
for (const line of ['\r', '\n', '\u2028', '\u2029']) {
  assert.equal(/(?<!x.*)y/.test('x' + line + 'y'), true);
  assert.equal(/(?<!x.*)y/s.test('x' + line + 'y'), false);
}
assert.equal(/(?<=[?#].*)b/.exec('a?é-b').index, 4);
assert.equal(/(?<=[?#].*)b/.test('ab'), false);
const sticky = /(?<![?#].*)b/y;
sticky.lastIndex = 2;
assert.equal(sticky.test('?ab'), false);
