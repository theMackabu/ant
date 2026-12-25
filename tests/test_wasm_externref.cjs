const assert = require('node:assert/strict');

// Guest round trips values, calls a JS import, copies table entries and
// keeps two references in a private global and a private table.
const mod = new WebAssembly.Module(new Uint8Array([
  0, 97, 115, 109, 1, 0, 0, 0, 1, 34, 7, 96, 1, 111, 1, 111, 96, 1, 127, 1, 111, 96,
  2, 127, 127, 0, 96, 0, 1, 111, 96, 1, 111, 0, 96, 2, 111, 111, 0, 96, 0, 2, 111, 111,
  2, 36, 3, 3, 101, 110, 118, 3, 116, 97, 98, 1, 111, 1, 3, 8, 3, 101, 110, 118, 1, 103,
  3, 111, 1, 3, 101, 110, 118, 6, 98, 111, 117, 110, 99, 101, 0, 0, 3, 9, 8, 0, 0, 1,
  2, 3, 4, 5, 6, 4, 4, 1, 111, 0, 1, 6, 6, 1, 111, 1, 208, 111, 11, 7, 62, 8,
  4, 101, 99, 104, 111, 0, 1, 6, 98, 111, 117, 110, 99, 101, 0, 2, 3, 103, 101, 116, 0, 3,
  4, 99, 111, 112, 121, 0, 4, 4, 114, 101, 97, 100, 0, 5, 5, 119, 114, 105, 116, 101, 0, 6,
  4, 115, 97, 118, 101, 0, 7, 7, 114, 101, 115, 116, 111, 114, 101, 0, 8, 10, 65, 8, 4, 0,
  32, 0, 11, 6, 0, 32, 0, 16, 0, 11, 6, 0, 32, 0, 37, 0, 11, 10, 0, 32, 0, 32,
  1, 37, 0, 38, 0, 11, 4, 0, 35, 0, 11, 6, 0, 32, 0, 36, 0, 11, 12, 0, 32, 0,
  36, 1, 65, 0, 32, 1, 38, 1, 11, 8, 0, 35, 1, 65, 0, 37, 1, 11, 0, 46, 4, 110,
  97, 109, 101, 1, 9, 1, 0, 6, 98, 111, 117, 110, 99, 101, 5, 13, 1, 1, 10, 112, 114, 105,
  118, 97, 116, 101, 84, 97, 98, 7, 13, 2, 0, 1, 103, 1, 7, 112, 114, 105, 118, 97, 116, 101,
]));
const tab = new WebAssembly.Table({ element: 'externref', initial: 3, maximum: 8 });
const g = new WebAssembly.Global({ value: 'externref', mutable: true }, { initial: true });
let bounced;
const guest = new WebAssembly.Instance(mod, { env: { tab, g, bounce(value) { bounced = value; return { value }; } } }).exports;
const token = { id: 42 };
assert.equal(guest.read(), g.value);
for (const value of [token, undefined, null, true, -0, -33n, 'string', NaN, Symbol('key'), () => 1]) {
  assert.equal(guest.echo(value), value);
  assert.equal(guest.bounce(value).value, value);
  assert.equal(bounced, value);
  tab.set(0, value);
  assert.equal(guest.get(0), value);
  guest.copy(1, 0);
  assert.equal(tab.get(1), value);
  guest.write(value);
  assert.equal(g.value, value);
  g.value = token;
  assert.equal(guest.read(), token);
}
assert.equal(tab.grow(1, token), 3);
assert.equal(guest.get(3), token);
guest.save({ a: 1 }, { b: 2 });
for (let i = 0; i < 10000; i++) guest.echo({ i });
assert.deepEqual(guest.restore(), [{ a: 1 }, { b: 2 }]);


// The outer module runs its start function before the constructor returns.
// The callback must be able to create and call a second instance.
const start = new WebAssembly.Module(new Uint8Array([
  0, 97, 115, 109, 1, 0, 0, 0, 1, 4, 1, 96, 0, 0, 2, 12, 1, 3, 101, 110, 118, 4,
  105, 110, 105, 116, 0, 0, 3, 2, 1, 0, 8, 1, 1, 10, 6, 1, 4, 0, 16, 0, 11,
]));
let nested;
new WebAssembly.Instance(start, { env: { init() {
  nested = new WebAssembly.Instance(mod, { env: { tab, g, bounce: value => value } }).exports;
  nested.write(token);
} } });
assert.equal(nested.echo(token), token);
assert.equal(guest.read(), token);


// (func (export "unwritten") (result externref) (local externref) (local.get 0))
// (func (export "written_if") (param i32 externref) (result externref) (local externref)
//   (if (local.get 0) (then (local.set 2 (local.get 1)))) (local.get 2))
const locals = new WebAssembly.Instance(new WebAssembly.Module(new Uint8Array([
  0, 97, 115, 109, 1, 0, 0, 0, 1, 11, 2, 96, 0, 1, 111, 96, 2, 127, 111, 1, 111, 3, 3, 2, 0, 1,
  7, 26, 2, 9, 117, 110, 119, 114, 105, 116, 116, 101, 110, 0, 0, 10, 119, 114, 105, 116, 116, 101, 110, 95, 105, 102, 0, 1,
  10, 24, 2, 6, 1, 1, 111, 32, 0, 11, 15, 1, 1, 111, 32, 0, 4, 64, 32, 1, 33, 2, 11, 32, 2, 11,
]))).exports;
assert.equal(locals.unwritten(), null);
assert.equal(locals.written_if(1, token), token);
assert.equal(locals.written_if(0, token), null);
