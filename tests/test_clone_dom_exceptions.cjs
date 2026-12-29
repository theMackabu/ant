const assert = require('node:assert');
const { MessageChannel, Worker, receiveMessageOnPort } = require('node:worker_threads');

const { port1, port2 } = new MessageChannel();
const send = (value) => (port1.postMessage(value), receiveMessageOnPort(port2).message);

const same = (copy, source, label) => {
  assert.ok(copy instanceof DOMException && copy instanceof Error, label);
  assert.strictEqual(Object.prototype.toString.call(copy), '[object DOMException]', label);
  for (const key of ['name', 'message', 'code', 'stack']) assert.strictEqual(copy[key], source[key], `${label} ${key}`);
};

class Derived extends DOMException {}
const exceptions = [
  new DOMException('stopped', 'AbortError'), new DOMException('late', 'TimeoutError'), new DOMException('中\0文', 'Own\0Name'), new DOMException(), new Derived('derived', 'DataError'),
  AbortSignal.abort().reason,
];
try { structuredClone(() => {}); } catch (error) { exceptions.push(error); }

for (const [label, clone] of Object.entries({ structuredClone, send })) {
  for (const source of exceptions) {
    const copy = clone(source);
    assert.notStrictEqual(copy, source);
    same(copy, source, label);
    same(clone(copy), source, label);
    const holder = clone({ first: source, second: source, list: [source], error: new Error('outer', { cause: source }) });
    assert.strictEqual(holder.first, holder.second);
    assert.strictEqual(holder.first, holder.list[0]);
    assert.strictEqual(holder.first, holder.error.cause);
    same(holder.first, source, label);
  }
  const failing = Object.defineProperty(new DOMException('a'), 'stack', { get() { return 5; } });
  assert.strictEqual(clone(failing).message, 'a');

  class Message extends MessageEvent {}
  for (const event of [new MessageEvent('message', { data: 1 }), new CloseEvent('close'), new ErrorEvent('error'), new Message('message')])
    assert.throws(() => clone({ event }), { name: 'DataCloneError', message: 'Cannot clone object of unsupported type.' }, label);
  for (const event of [new Event('any'), new CustomEvent('any', { detail: 1 })]) assert.strictEqual(Object.getPrototypeOf(clone(event)), Object.prototype);
}
port1.close();

const worker = new Worker(`
  const { parentPort } = require('node:worker_threads');
  parentPort.once('message', (error) => parentPort.postMessage([error instanceof DOMException, error.name, error]));
`, { eval: true });
worker.postMessage(exceptions[0]);
worker.once('message', ([known, name, error]) => {
  assert.deepStrictEqual([known, name], [true, 'AbortError']);
  same(error, exceptions[0], 'worker');
  console.log('ok');
});
