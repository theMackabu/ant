const assert = require('node:assert');
const { Worker, isMainThread, parentPort } = require('node:worker_threads');

// (module (import "h" "h" (func $h)) (func (export "f") (call $h)))
const bytes = new Uint8Array([
  0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x04, 0x01, 0x60, 0x00, 0x00, 0x02, 0x07,
  0x01, 0x01, 0x68, 0x01, 0x68, 0x00, 0x00, 0x03, 0x02, 0x01, 0x00, 0x07, 0x05, 0x01, 0x01, 0x66,
  0x00, 0x01, 0x0a, 0x06, 0x01, 0x04, 0x00, 0x10, 0x00, 0x0b,
]);

// JavaScript and wasm call each other until something stops them. That must be
// an exception, whether one instance recurses or two do in turn.
function recurse(where) {
  const module = new WebAssembly.Module(bytes);
  for (const count of [1, 2]) {
    let depth = 0;
    const instances = [];
    for (let i = 0; i < count; i++) {
      const h = () => {
        depth++;
        instances[(i + 1) % count].exports.f();
      };
      instances.push(new WebAssembly.Instance(module, { h: { h } }));
    }
    for (let again = 0; again < 2; again++) {
      depth = 0;
      assert.throws(() => instances[0].exports.f(), /stack/i, where);
      assert.ok(depth > 100, `${where}: ${depth}`);
    }
  }
}

if (isMainThread) {
  recurse('main');
  setTimeout(() => {
    recurse('timer');
    new Worker(__filename).on('message', () => console.log('ok')).on('error', error => { throw error; });
  }, 1);
} else {
  recurse('worker');
  parentPort.postMessage('done');
}
