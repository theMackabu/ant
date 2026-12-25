// For builds with -Djit=disabled on Linux; run by `meson test`. Nothing that
// usually compiles or needs a trampoline may leave executable memory behind
// other than the program and its libraries.
const assert = require('node:assert');
const fs = require('node:fs');
const { alloc, callback, dlopen, FFIType } = require('ant:ffi');
const { Worker, isMainThread, parentPort } = require('node:worker_threads');

const own = () => fs.readFileSync('/proc/self/maps', 'utf8').split('\n')
  .filter(line => /^\S+ ..x/.test(line) && !/ \/|\[vdso\]|\[vsyscall\]/.test(line));

let sum = 0;
for (let i = 0; i < 2e6; i++) sum = (sum + i * 7) % 1000003;
assert.strictEqual(sum, 147);

let matches = 0;
for (let i = 0; i < 20000; i++) matches += `a${i}@b.com x@y.com`.match(/(\w+)@(\w+)\.com/g).length;
assert.strictEqual(matches, 40000);

if (typeof WebAssembly !== 'undefined') {
  // (module (func (export "add") (param i32 i32) (result i32) (i32.add (local.get 0) (local.get 1))))
  const { add } = new WebAssembly.Instance(new WebAssembly.Module(new Uint8Array([
    0, 97, 115, 109, 1, 0, 0, 0, 1, 7, 1, 96, 2, 127, 127, 1, 127, 3, 2, 1, 0, 7, 7, 1, 3, 97, 100, 100, 0, 0,
    10, 9, 1, 7, 0, 32, 0, 32, 1, 106, 11,
  ]))).exports;
  let total = 0;
  for (let i = 0; i < 1e5; i++) total = add(total, i);
  assert.strictEqual(total, 704982704);
}

const qsort = dlopen('libc.so.6').define('qsort', {
  args: [FFIType.pointer, FFIType.int, FFIType.int, FFIType.pointer],
  returns: FFIType.void,
});
let compared = 0;
const compare = callback({ args: [FFIType.pointer, FFIType.pointer], returns: FFIType.int }, () => {
  compared++;
  assert.deepStrictEqual(own(), []);
  return 0;
});
qsort(alloc(16), 4, 4, compare);
assert.ok(compared > 0);
assert.deepStrictEqual(own(), []);

if (isMainThread) new Worker(__filename).on('message', () => console.log('ok'));
else parentPort.postMessage('done');
