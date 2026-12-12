import assert from 'node:assert';

const tick = () => new Promise(resolve => setTimeout(resolve, 5));
const settled = promise => promise.then(value => ['fulfilled', value], error => ['rejected', error]);

const chained = Promise.resolve().then(() => chained);
let resolveSelf;
const direct = new Promise(resolve => { resolveSelf = resolve; });
resolveSelf(direct);

for (const promise of [chained, direct]) {
  const [state, error] = await settled(promise);
  assert.strictEqual(state, 'rejected');
  assert.ok(error instanceof TypeError);
  assert.strictEqual(error.name, 'TypeError');
  assert.match(error.message, /^Chaining cycle detected for promise/);
}

const seen = [];
process.on('unhandledRejection', reason => seen.push(`unhandled ${reason.message}`));
process.on('rejectionHandled', () => seen.push('handled'));

const first = Promise.reject(new Error('first'));
const second = Promise.reject(new Error('second'));
await tick();
assert.deepStrictEqual(seen, ['unhandled first', 'unhandled second']);

setTimeout(() => {
  first.catch(() => seen.push('catch first'));
  seen.push('sync');
  queueMicrotask(() => seen.push('microtask'));
  second.catch(() => seen.push('catch second'));
  Promise.resolve().then(() => seen.push('then'));
}, 0);
await tick();

assert.deepStrictEqual(seen, [
  'unhandled first', 'unhandled second',
  'sync', 'catch first', 'microtask', 'catch second', 'then',
  'handled', 'handled',
]);

console.log('promise cycle and rejectionHandled timing ok');
