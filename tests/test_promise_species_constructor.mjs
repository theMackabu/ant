import assert from 'node:assert';

const order = [];
let made = 0;
class Tracked extends Promise {
  constructor(executor) { super(executor); made++; this.tag = 'tracked'; }
}
async function count(run) {
  const before = made, promise = run(), built = made - before;
  let result;
  try { result = await promise; } catch (error) { result = `threw ${error.message ?? error}`; }
  return [promise instanceof Tracked, promise.tag, built, result];
}

const base = Tracked.resolve(1), failing = Tracked.reject(new Error('no'));
assert.deepStrictEqual(await count(() => base.then((x) => x + 1)), [true, 'tracked', 1, 2]);
assert.deepStrictEqual(await count(() => base.then()), [true, 'tracked', 1, 1]);
assert.deepStrictEqual(await count(() => failing.catch((e) => e.message)), [true, 'tracked', 1, 'no']);
assert.deepStrictEqual(await count(() => failing.then(() => 'unused')), [true, 'tracked', 1, 'threw no']);
assert.deepStrictEqual(await count(() => base.then(() => { throw new Error('inside'); })), [true, 'tracked', 1, 'threw inside']);
assert.deepStrictEqual(await count(() => base.then(() => Promise.resolve('nested'))), [true, 'tracked', 1, 'nested']);
assert.deepStrictEqual(await count(() => base.finally(() => 'ignored')), [true, 'tracked', 1, 1]);
assert.deepStrictEqual(await count(() => failing.finally(() => {})), [true, 'tracked', 1, 'threw no']);

class Plain extends Promise { static get [Symbol.species]() { return Promise; } }
const plain = Plain.resolve(1).then((x) => x);
assert.strictEqual(Object.getPrototypeOf(plain), Promise.prototype);

let proxied = 0;
const Proxied = new Proxy(Promise, { construct(target, args, newTarget) { proxied++; return Reflect.construct(target, args, newTarget); } });
const viaProxy = Promise.resolve(3);
viaProxy.constructor = Proxied;
assert.strictEqual(await viaProxy.then((x) => x + 1), 4);
assert.strictEqual(proxied, 1);

function Custom(executor) { executor((value) => { this.value = value; }, (reason) => { this.reason = reason; }); }
const custom = Promise.resolve(5);
custom.constructor = { [Symbol.species]: Custom };
const kept = custom.then((x) => x * 2), thrown = custom.then(() => { throw 7; });
assert.ok(kept instanceof Custom && !(kept instanceof Promise));
await null;
await null;
assert.deepStrictEqual([kept.value, thrown.reason], [10, 7]);

for (const [value, fails] of [[undefined, false], [{}, false], [{ [Symbol.species]: null }, false], [5, true], [null, true], [{ [Symbol.species]: () => {} }, true], [{ [Symbol.species]: 1 }, true]]) {
  const promise = Promise.resolve(1);
  promise.constructor = value;
  let error;
  try { assert.strictEqual(Object.getPrototypeOf(promise.then()), Promise.prototype); } catch (caught) { error = caught; }
  assert.strictEqual(error instanceof TypeError, fails, String(value && value[Symbol.species]));
}

const throwing = Promise.resolve(1);
throwing.constructor = { [Symbol.species]: class { constructor() { throw new RangeError('refused'); } } };
assert.throws(() => throwing.then(), RangeError);

const pending = Tracked.withResolvers();
pending.promise.then(() => order.push('tracked 1')).then(() => order.push('tracked 2')).then(() => order.push('tracked 3'));
Promise.resolve().then(() => order.push('plain 1')).then(() => order.push('plain 2')).then(() => order.push('plain 3'));
pending.resolve();
await new Promise((resolve) => setTimeout(resolve, 1));
assert.deepStrictEqual(order, ['plain 1', 'tracked 1', 'plain 2', 'tracked 2', 'plain 3', 'tracked 3']);

const unhandled = [];
process.on('unhandledRejection', (reason) => unhandled.push(reason));
Tracked.reject('lost').then(() => {});
Tracked.reject('caught').then(() => {}).catch(() => {});
await new Promise((resolve) => setTimeout(resolve, 5));
assert.deepStrictEqual(unhandled, ['lost']);
console.log('ok');
