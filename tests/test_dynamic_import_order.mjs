import assert from 'node:assert';
import * as self from './test_dynamic_import_order.mjs';

export const ownExport = 1;

const log = globalThis.dynamicImportOrderLog = [];

let thrownSynchronously = false;
let failed;
try {
  failed = import('./fixtures/dynamic_import_order/throws.mjs');
} catch {
  thrownSynchronously = true;
}
const loaded = import('./fixtures/dynamic_import_order/dep.mjs');
const missing = import('./fixtures/dynamic_import_order/missing.mjs');
log.push('after import calls');

assert.strictEqual(thrownSynchronously, false);
assert.deepStrictEqual(log, ['after import calls']);

await assert.rejects(failed, /boom/);
await assert.rejects(missing);
const ns = await loaded;
assert.strictEqual(ns.value, 1);
assert.strictEqual(await import('./fixtures/dynamic_import_order/dep.mjs'), ns);
assert.deepStrictEqual(log, ['after import calls', 'throws body', 'dep body']);

const loadedAgain = import('./fixtures/dynamic_import_order/dep.mjs');
const loadedTwice = import('./fixtures/dynamic_import_order/dep.mjs');
assert.ok(loadedAgain instanceof Promise);
assert.notStrictEqual(loadedAgain, loadedTwice);
assert.strictEqual(await loadedAgain, ns);
assert.strictEqual(await loadedTwice, ns);
await assert.rejects(import('./fixtures/dynamic_import_order/throws.mjs'), /boom/);
assert.strictEqual(log.filter((entry) => entry === 'dep body').length, 1);
assert.strictEqual(log.filter((entry) => entry === 'throws body').length, 1);

function importInside() {
  const before = log.length;
  const pending = import('./fixtures/dynamic_import_order/nested.mjs');
  return { pending, ranInline: log.length !== before };
}
const nested = importInside();
assert.strictEqual(nested.ranInline, false);
assert.strictEqual((await nested.pending).value, 2);
assert.strictEqual(log.at(-1), 'nested body');

const coerced = import({ toString() { log.push('specifier coerced'); return './fixtures/dynamic_import_order/dep.mjs'; } });
assert.strictEqual(log.at(-1), 'specifier coerced');
assert.strictEqual(await coerced, ns);
await assert.rejects(import({ toString() { throw new RangeError('bad specifier'); } }), RangeError);
await assert.rejects(import(Symbol('specifier')), TypeError);

async function settleOrder(specifier) {
  const order = [];
  const imported = import(specifier).then(() => order.push('import'));
  Promise.resolve().then(() => order.push('first')).then(() => order.push('second'));
  await imported;
  return order.join(' ');
}
assert.strictEqual(await settleOrder('./fixtures/dynamic_import_order/dep.mjs'), 'first second import');
assert.strictEqual(await settleOrder('node:path'), 'first second import');
assert.strictEqual(await settleOrder('node:string_decoder'), 'first second import');
assert.strictEqual(await settleOrder('data:text/javascript,export const fresh = 1;'), 'first second import');
assert.strictEqual(await settleOrder('data:text/javascript,export const fresh = 1;'), 'first second import');

async function settleSlot(specifier) {
  const order = [];
  const imported = import(specifier).then(() => order.push('import'));
  let chain = Promise.resolve();
  for (const label of ['first', 'second', 'third', 'fourth']) chain = chain.then(() => order.push(label));
  await Promise.all([imported, chain]);
  return order.join(' ');
}
const awaits = './fixtures/dynamic_import_order/awaits.mjs';
assert.strictEqual((await import(awaits)).value, 3);
assert.strictEqual(await settleSlot('./fixtures/dynamic_import_order/dep.mjs'), 'first second import third fourth');
assert.strictEqual(await settleSlot(awaits), 'first second import third fourth');

await import('data:text/javascript,export const leaked = 1; export default 2; export function alsoLeaked() {}');
await import('./fixtures/dynamic_import_order/nested.mjs');
assert.deepStrictEqual(Object.keys(self), ['ownExport']);
assert.strictEqual('leaked' in self, false);

console.log('ok');
