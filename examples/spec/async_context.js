import { test, testDeep, testThrows, summary } from './helpers.js';

console.log('AsyncContext Tests\n');

const descriptor = Object.getOwnPropertyDescriptor(globalThis, 'AsyncContext');
test('global is an object', typeof AsyncContext, 'object');
test('global is not enumerable', descriptor.enumerable, false);
test('namespace tag', Object.prototype.toString.call(AsyncContext), '[object AsyncContext]');
test('namespace has no enumerable keys', Object.keys(AsyncContext).length, 0);
test('Variable length', AsyncContext.Variable.length, 1);
test('Snapshot length', AsyncContext.Snapshot.length, 0);
test('Variable.prototype.run length', AsyncContext.Variable.prototype.run.length, 2);
test('Snapshot.prototype.run length', AsyncContext.Snapshot.prototype.run.length, 1);
test('Snapshot.wrap length', AsyncContext.Snapshot.wrap.length, 1);
testThrows('Variable requires new', () => AsyncContext.Variable());
testThrows('Snapshot requires new', () => AsyncContext.Snapshot());
testThrows('get checks receiver', () => AsyncContext.Variable.prototype.get.call({}));
testThrows('run checks receiver', () => AsyncContext.Variable.prototype.run.call({}, 1, () => {}));
testThrows('snapshot run checks receiver', () => AsyncContext.Snapshot.prototype.run.call({}, () => {}));
testThrows('wrap rejects non-callables', () => AsyncContext.Snapshot.wrap(1));
testThrows('symbol names do not convert', () => new AsyncContext.Variable({ name: Symbol('x') }));

const variable = new AsyncContext.Variable({ name: 'request', defaultValue: 'default' });
const other = new AsyncContext.Variable();

test('variable tag', Object.prototype.toString.call(variable), '[object AsyncContext.Variable]');
test('snapshot tag', Object.prototype.toString.call(new AsyncContext.Snapshot()), '[object AsyncContext.Snapshot]');
test('name', variable.name, 'request');
test('default name', other.name, '');
test('name is coerced', new AsyncContext.Variable({ name: 42 }).name, '42');
test('default value', variable.get(), 'default');
test('missing default value', other.get(), undefined);
test('run returns the callback result', variable.run('a', () => variable.get()), 'a');
test('run restores afterwards', variable.get(), 'default');
test('run forwards arguments', variable.run(1, (a, b) => a + b + variable.get(), 10, 20), 31);
test('run calls with undefined this', variable.run(1, function () { 'use strict'; return this; }), undefined);
test('undefined is a stored value', variable.run(undefined, () => variable.get()), undefined);

testDeep('nested runs', variable.run('outer', () => other.run('other', () => [
  variable.get(), other.get(), variable.run('inner', () => variable.get()), variable.get(),
])), ['outer', 'other', 'inner', 'outer']);

let restored;
try {
  variable.run('thrown', () => { throw new Error('boom'); });
} catch {
  restored = variable.get();
}
test('run restores after a throw', restored, 'default');
testThrows('run rejects non-callables', () => variable.run(1, 2));
test('run restores after a failed call', variable.get(), 'default');

class Derived extends AsyncContext.Variable {}
const derived = new Derived({ defaultValue: 'derived' });
test('subclass instance', derived instanceof AsyncContext.Variable, true);
test('subclass prototype', Object.getPrototypeOf(derived), Derived.prototype);
test('subclass get', derived.run('sub', () => derived.get()), 'sub');

const snapshot = variable.run('snap', () => new AsyncContext.Snapshot());
test('snapshot run', snapshot.run(() => variable.get()), 'snap');
test('snapshot run forwards arguments', snapshot.run((a) => a + variable.get(), 'x-'), 'x-snap');
test('snapshot run restores', variable.get(), 'default');
test('snapshot overrides the current run', variable.run('now', () => snapshot.run(() => variable.get())), 'snap');

function named(a, b, c) { return [this, variable.get(), a]; }
const wrapped = variable.run('wrap', () => AsyncContext.Snapshot.wrap(named));
test('wrap name', wrapped.name, 'wrapped named');
test('wrap length', wrapped.length, 3);
testDeep('wrap forwards this and arguments', wrapped.call('self', 1), ['self', 'wrap', 1]);
test('wrap restores', variable.get(), 'default');
test('wrap of a builtin', variable.run(1, () => AsyncContext.Snapshot.wrap(Math.max))(1, 5), 5);
test('wrap reads a builtin length', AsyncContext.Snapshot.wrap(Math.max).length, 2);
Object.defineProperty(Math.min, 'length', { value: 7, configurable: true });
test('wrap reads a redefined builtin length', AsyncContext.Snapshot.wrap(Math.min).length, 7);
Object.defineProperty(Math.min, 'length', { value: 2, configurable: true });

function* numbers() {
  yield variable.get();
  yield variable.get();
}
const generator = variable.run('gen', () => numbers());
testDeep('generators keep their creation context', [
  generator.next().value,
  variable.run('resumer', () => generator.next().value),
  variable.get(),
], ['gen', 'gen', 'default']);

function* resumed() {
  const seen = [];
  seen.push(variable.get());
  yield;
  seen.push(variable.get());
  return seen;
}
const resumedGenerator = resumed();
resumedGenerator.next();
testDeep('generator created outside a run stays outside', variable.run('caller', () => resumedGenerator.next().value), ['default', 'default']);

const results = {};
const delay = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

await variable.run('async', async () => {
  results.beforeAwait = variable.get();
  await 0;
  results.afterPrimitive = variable.get();
  await Promise.resolve();
  results.afterPromise = variable.get();
  await delay(1);
  results.afterTimer = variable.get();
  await { then(resolve) { resolve(); } };
  results.afterThenable = variable.get();
});
results.afterAsync = variable.get();

const settled = Promise.resolve();
results.thenSettled = await Promise.all([
  variable.run('first', () => settled.then(() => variable.get())),
  variable.run('second', () => settled.then(() => variable.get())),
]);

let release;
const pending = new Promise((resolve) => { release = resolve; });
const pendingA = variable.run('pending-a', () => pending.then(() => variable.get()));
const pendingB = variable.run('pending-b', () => pending.finally(() => { results.finally = variable.get(); }));
variable.run('resolver', () => release());
results.thenPending = await pendingA;
await pendingB;

results.catch = await variable.run('catch', () => Promise.reject(new Error('x')).catch(() => variable.get()));
results.thenable = await variable.run('thenable', () => Promise.resolve({ then(resolve) { resolve(variable.get()); } }));
results.microtask = await new Promise((resolve) => variable.run('micro', () => queueMicrotask(() => resolve(variable.get()))));
results.nextTick = await new Promise((resolve) => variable.run('tick', () => process.nextTick(() => resolve(variable.get()))));
results.timeout = await new Promise((resolve) => variable.run('timeout', () => setTimeout(() => resolve(variable.get()), 1)));
results.immediate = await new Promise((resolve) => variable.run('immediate', () => setImmediate(() => resolve(variable.get()))));

results.interval = await new Promise((resolve) => variable.run('interval', () => {
  const seen = [];
  const timer = setInterval(() => {
    seen.push(variable.get());
    if (seen.length < 2) return;
    clearInterval(timer);
    resolve(seen);
  }, 1);
}));

results.concurrent = await Promise.all([1, 2, 3].map((id) => variable.run(id, async () => {
  await delay(4 - id);
  await null;
  return variable.get();
})));

results.all = await variable.run('all', () => Promise.all([delay(1), delay(2)]).then(() => variable.get()));
results.race = await variable.run('race', () => Promise.race([delay(1), delay(5)]).then(() => variable.get()));

async function* stream() {
  yield variable.get();
  await 0;
  yield variable.get();
}
const asyncGenerator = variable.run('agen', () => stream());
results.asyncGenerator = [
  (await asyncGenerator.next()).value,
  (await variable.run('agen-resumer', () => asyncGenerator.next())).value,
];

async function inner() {
  await 0;
  return variable.get();
}
results.nestedAsync = await variable.run('nested', async () => {
  const first = await inner();
  const second = await variable.run('deeper', () => inner());
  return [first, second, variable.get()];
});

async function* slow() {
  await delay(2);
  yield 1;
  yield 2;
}
const queued = variable.run('queued-gen', () => slow());
const queuedFirst = variable.run('queued-first', () => queued.next());
const queuedSecond = variable.run('queued-second', () => queued.return({
  then(resolve) {
    results.queuedReturn = variable.get();
    resolve('done');
  },
}));
await queuedFirst;
await queuedSecond;

const lateSnapshot = variable.run('late', () => new AsyncContext.Snapshot());
results.snapshotAsync = await lateSnapshot.run(async () => {
  await delay(1);
  return variable.get();
});

results.isolated = variable.get();

test('context before await', results.beforeAwait, 'async');
test('context after awaiting a primitive', results.afterPrimitive, 'async');
test('context after awaiting a promise', results.afterPromise, 'async');
test('context after a timer', results.afterTimer, 'async');
test('context after awaiting a thenable', results.afterThenable, 'async');
test('context outside the async run', results.afterAsync, 'default');
testDeep('then on a settled promise', results.thenSettled, ['first', 'second']);
test('then on a pending promise uses the registration context', results.thenPending, 'pending-a');
test('finally uses the registration context', results.finally, 'pending-b');
test('catch', results.catch, 'catch');
test('thenable resolution', results.thenable, 'thenable');
test('queueMicrotask', results.microtask, 'micro');
test('process.nextTick', results.nextTick, 'tick');
test('setTimeout', results.timeout, 'timeout');
test('setImmediate', results.immediate, 'immediate');
testDeep('setInterval', results.interval, ['interval', 'interval']);
testDeep('concurrent runs stay isolated', results.concurrent, [1, 2, 3]);
test('Promise.all', results.all, 'all');
test('Promise.race', results.race, 'race');
testDeep('async generators keep their creation context', results.asyncGenerator, ['agen', 'agen']);
testDeep('nested async functions', results.nestedAsync, ['nested', 'deeper', 'nested']);
test('queued async generator requests keep their own context', results.queuedReturn, 'queued-second');
test('snapshot across await', results.snapshotAsync, 'late');
test('nothing leaks to the top level', results.isolated, 'default');

summary();
