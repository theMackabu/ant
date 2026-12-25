const assert = require('node:assert');
const vm = require('node:vm');
const { Worker } = require('node:worker_threads');

// Holds for every build: with -Dwasm=disabled there is no trace of WebAssembly.
const wasm = 'silverfir' in process.versions;
assert.strictEqual('WebAssembly' in globalThis, wasm);
assert.strictEqual(typeof WebAssembly, wasm ? 'object' : 'undefined');
assert.strictEqual(vm.runInNewContext('typeof WebAssembly'), typeof WebAssembly);

if (wasm) {
  // (module (func (drop (i8x16.splat (i32.const 0))))): what a build cannot run
  // it must not call valid, or feature detection picks the wrong module.
  const simd = new Uint8Array([0, 97, 115, 109, 1, 0, 0, 0, 1, 4, 1, 96, 0, 0, 3, 2, 1, 0, 10, 9, 1, 7, 0, 65, 0, 253, 15, 26, 11]);
  if (WebAssembly.validate(simd)) new WebAssembly.Instance(new WebAssembly.Module(simd));
  else assert.throws(() => new WebAssembly.Module(simd), WebAssembly.CompileError);
}

const source = "require('node:worker_threads').parentPort.postMessage(typeof WebAssembly)";
new Worker(source, { eval: true }).on('message', type => {
  assert.strictEqual(type, typeof WebAssembly);
  console.log('ok');
});
