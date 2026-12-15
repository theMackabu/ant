const assert = require('node:assert/strict');

// The guest reenters JS through env.probe. multi reverses an i64/f64 pair.
const probe = new WebAssembly.Module(new Uint8Array([
  0, 97, 115, 109, 1, 0, 0, 0, 1, 16, 3, 96, 0, 1, 127, 96, 2, 126, 124, 2, 124, 126,
  96, 1, 127, 0, 2, 13, 1, 3, 101, 110, 118, 5, 112, 114, 111, 98, 101, 0, 0, 3, 6, 5,
  0, 0, 0, 1, 2, 5, 4, 1, 1, 1, 3, 7, 45, 6, 3, 109, 101, 109, 2, 0, 3, 114,
  117, 110, 0, 1, 6, 97, 110, 115, 119, 101, 114, 0, 2, 4, 116, 114, 97, 112, 0, 3, 5, 109,
  117, 108, 116, 105, 0, 4, 5, 119, 114, 105, 116, 101, 0, 5, 10, 38, 5, 4, 0, 16, 0, 11,
  4, 0, 65, 42, 11, 9, 0, 65, 128, 128, 32, 40, 2, 0, 11, 6, 0, 32, 1, 32, 0, 11,
  9, 0, 32, 0, 65, 42, 54, 2, 0, 11, 0, 15, 4, 110, 97, 109, 101, 1, 8, 1, 0, 5,
  112, 114, 111, 98, 101,
]));
const sentinel = new Error('callback');
let callback = () => { throw sentinel; };
const { run, answer, multi, trap, mem, write } = new WebAssembly.Instance(probe, {
  env: { probe: () => callback() },
}).exports;

for (const value of [33n, -33n, -9223372036854775808n, 9223372036854775807n, 18446744073709551615n]) {
  assert.deepEqual(multi(value, 42.5), [42.5, BigInt.asIntN(64, value)]);
}
assert.throws(run, error => error === sentinel);
callback = answer;
assert.equal(run(), 42);
const old = mem.buffer;
callback = () => mem.grow(1);
assert.equal(run(), 1);
assert.equal(old.byteLength, 0);
write(65536);
assert.equal(new Uint8Array(mem.buffer)[65536], 42);
assert.throws(trap, WebAssembly.RuntimeError);
assert.equal(answer(), 42);

// Exercise every numeric member of the generated value union in both
// directions, through a guest call to a JS import with multiple results.
const numbers = new WebAssembly.Module(new Uint8Array([
  0, 97, 115, 109, 1, 0, 0, 0, 1, 12, 1, 96, 4, 127, 126, 125, 124, 4, 127, 126, 125, 124,
  2, 12, 1, 3, 101, 110, 118, 4, 101, 99, 104, 111, 0, 0, 3, 2, 1, 0, 7, 13, 1, 9,
  114, 111, 117, 110, 100, 84, 114, 105, 112, 0, 1, 10, 14, 1, 12, 0, 32, 0, 32, 1, 32, 2,
  32, 3, 16, 0, 11,
]));
const { roundTrip } = new WebAssembly.Instance(numbers, {
  env: { echo: (...values) => values },
}).exports;
assert.deepEqual(roundTrip(-7, -9007199254740993n, 1.1, -0), [-7, -9007199254740993n, Math.fround(1.1), -0]);
assert.deepEqual(roundTrip(42, 0n, -0, Infinity), [42, 0n, -0, Infinity]);

// A second guest grows an imported memory and table, stores the result
// of a direct import and calls the same function through the shared table.
const producer = new WebAssembly.Module(new Uint8Array([
  0, 97, 115, 109, 1, 0, 0, 0, 1, 9, 2, 96, 1, 127, 0, 96, 0, 1, 127, 3, 2, 1,
  1, 4, 5, 1, 112, 1, 1, 3, 5, 4, 1, 1, 1, 3, 13, 3, 1, 0, 0, 7, 28, 4,
  3, 109, 101, 109, 2, 0, 3, 116, 97, 98, 1, 0, 3, 116, 97, 103, 4, 0, 6, 97, 110, 115,
  119, 101, 114, 0, 0, 9, 7, 1, 0, 65, 0, 11, 1, 0, 10, 6, 1, 4, 0, 65, 42, 11,
]));
const consumer = new WebAssembly.Module(new Uint8Array([
  0, 97, 115, 109, 1, 0, 0, 0, 1, 9, 2, 96, 0, 1, 127, 96, 1, 127, 0, 2, 50, 4,
  3, 101, 110, 118, 3, 116, 97, 98, 1, 112, 1, 1, 3, 3, 101, 110, 118, 6, 97, 110, 115, 119,
  101, 114, 0, 0, 3, 101, 110, 118, 3, 109, 101, 109, 2, 1, 1, 3, 3, 101, 110, 118, 3, 116,
  97, 103, 4, 0, 1, 3, 2, 1, 0, 7, 25, 4, 3, 109, 101, 109, 2, 0, 3, 116, 97, 103,
  4, 0, 3, 116, 97, 98, 1, 0, 3, 114, 117, 110, 0, 1, 10, 29, 1, 27, 0, 65, 1, 64,
  0, 26, 208, 112, 65, 1, 252, 15, 0, 26, 65, 0, 16, 0, 54, 2, 0, 65, 0, 17, 0, 0,
  11,
]));
const env = new WebAssembly.Instance(producer).exports;
const linked = new WebAssembly.Instance(consumer, { env }).exports;
assert.deepEqual(WebAssembly.Module.imports(consumer).map(entry => entry.kind),
  ['table', 'function', 'memory', 'tag']);
assert.equal(linked.tag, env.tag);
assert.ok(env.tag instanceof WebAssembly.Tag);
assert.equal(linked.mem, env.mem);
assert.equal(linked.tab, env.tab);
assert.equal(env.tab.get(0), env.answer);
const original = env.mem.buffer;
assert.equal(linked.run(), 42);
assert.equal(original.byteLength, 0);
assert.equal(env.tab.length, 2);
assert.equal(new DataView(env.mem.buffer).getInt32(0, true), 42);

// WASI Preview 1 reactor exposing args_sizes_get and random_get.
const reactor = new WebAssembly.Module(new Uint8Array([
  0, 97, 115, 109, 1, 0, 0, 0, 1, 14, 3, 96, 2, 127, 127, 1, 127, 96, 0, 0, 96, 0,
  1, 127, 2, 77, 2, 22, 119, 97, 115, 105, 95, 115, 110, 97, 112, 115, 104, 111, 116, 95, 112, 114,
  101, 118, 105, 101, 119, 49, 14, 97, 114, 103, 115, 95, 115, 105, 122, 101, 115, 95, 103, 101, 116, 0,
  0, 22, 119, 97, 115, 105, 95, 115, 110, 97, 112, 115, 104, 111, 116, 95, 112, 114, 101, 118, 105, 101,
  119, 49, 10, 114, 97, 110, 100, 111, 109, 95, 103, 101, 116, 0, 0, 3, 4, 3, 1, 2, 2, 5,
  3, 1, 0, 1, 7, 40, 4, 6, 109, 101, 109, 111, 114, 121, 2, 0, 11, 95, 105, 110, 105, 116,
  105, 97, 108, 105, 122, 101, 0, 2, 4, 97, 114, 103, 99, 0, 3, 6, 114, 97, 110, 100, 111, 109,
  0, 4, 10, 28, 3, 2, 0, 11, 14, 0, 65, 0, 65, 4, 16, 0, 26, 65, 0, 40, 2, 0,
  11, 8, 0, 65, 8, 65, 16, 16, 1, 11,
]));
for (const args of [['app'], ['app', 'first', 'second']]) {
  const wasi = new WebAssembly.Instance(reactor, { wasi: { args } }).exports;
  wasi._initialize();
  assert.equal(wasi.argc(), args.length);
  assert.equal(wasi.random(), 0);
  assert.ok(new Uint8Array(wasi.memory.buffer, 8, 16).some(byte => byte !== 0));
}
