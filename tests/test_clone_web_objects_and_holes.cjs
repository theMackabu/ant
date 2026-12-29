const assert = require('node:assert');
const v8 = require('node:v8');
const { MessageChannel, Worker, receiveMessageOnPort } = require('node:worker_threads');

const { port1, port2 } = new MessageChannel();
const send = (value) => (port1.postMessage(value), receiveMessageOnPort(port2).message);
const serialize = (value) => v8.deserialize(v8.serialize(value));

const unsupported = [
  new URL('http://localhost/'), new URLSearchParams('a=1'), new Headers({ a: '1' }), new FormData(),
  new Request('http://localhost/'), new Response('text'), new (class extends URL {})('http://localhost/'),
];
const { port1: loose } = new MessageChannel();
const transferred = [new ReadableStream(), new WritableStream(), new TransformStream(), loose];

for (const clone of [structuredClone, send]) {
  for (const value of unsupported) for (const holder of [value, { value }, [value], new Map([[1, value]])])
    assert.throws(() => clone(holder), { name: 'DataCloneError', message: 'Cannot clone object of unsupported type.' }, value.constructor.name);
  for (const value of transferred) assert.throws(() => clone({ value }), { name: 'DataCloneError', message: /needs transfer/ }, value.constructor.name);
}
for (const value of unsupported) assert.deepStrictEqual(Object.keys(serialize(value)), []);
loose.close();

const far = [1, 2], object = {};
far[70000] = 'far';
const objects = [object, , object];
const looped = [1, , 2];
looped.push(looped);
const long = [1];
long[200] = 2;
long.length = 900;

for (const clone of [structuredClone, send, serialize]) {
  for (const array of [[1, , 3], [, 1], [1, ,], new Array(5), [undefined, , undefined], Object.assign([1, , 2], { name: 'x' }), [[, 1], , [2, ,]], far, long]) {
    const copy = clone(array);
    assert.strictEqual(copy.length, array.length);
    assert.deepStrictEqual(Object.entries(copy), Object.entries(array));
  }
  for (const index of [1, 70000]) {
    const failing = Object.defineProperty([1, 2, 3], index, { enumerable: true, get() { throw new EvalError('mine'); } });
    assert.throws(() => clone(failing), { name: 'EvalError', message: 'mine' });
  }
  const copy = clone(objects);
  assert.strictEqual(copy[0], copy[2]);
  assert.ok(!(1 in copy));
  const loop = clone(looped);
  assert.strictEqual(loop[3], loop);
}

const bytes = new Uint8Array([0, 97, 115, 109, 1, 0, 0, 0, 1, 5, 1, 96, 0, 1, 127, 3, 2, 1, 0, 7, 5, 1, 1, 102, 0, 0, 10, 6, 1, 4, 0, 65, 42, 11]);
const run = (module) => new WebAssembly.Instance(module).exports.f();
const module_ = new WebAssembly.Module(bytes);
for (const clone of [structuredClone, send]) {
  const copy = clone({ first: module_, second: module_ });
  assert.ok(copy.first instanceof WebAssembly.Module);
  assert.notStrictEqual(copy.first, module_);
  assert.strictEqual(copy.first, copy.second);
  assert.deepStrictEqual([run(copy.first), run(copy.first), run(module_)], [42, 42, 42]);
  assert.deepStrictEqual(WebAssembly.Module.exports(copy.first), [{ name: 'f', kind: 'function' }]);
}
assert.throws(() => v8.deserialize(v8.serialize(module_)));
let survivor = structuredClone(new WebAssembly.Module(bytes));
for (let i = 0; i < 2000; i++) survivor = structuredClone(survivor);
assert.strictEqual(run(survivor), 42);
port1.close();

const worker = new Worker(`
  const { parentPort, workerData } = require('node:worker_threads');
  const run = (module) => new WebAssembly.Instance(module).exports.f();
  parentPort.once('message', ({ module, list }) => parentPort.postMessage([run(module), run(workerData.module), 1 in list, list.length, module]));
`, { eval: true, workerData: { module: module_ } });
worker.postMessage({ module: module_, list: [1, , 3] });
worker.once('message', ([sent, given, filled, length, returned]) => {
  assert.deepStrictEqual([sent, given, filled, length, run(returned)], [42, 42, false, 3, 42]);
  console.log('ok');
});
