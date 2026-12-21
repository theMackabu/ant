import { test, testDeep, testThrows, summary } from './helpers.js';
import { AsyncLocalStorage, AsyncResource } from 'node:async_hooks';

console.log('AsyncLocalStorage Tests\n');

const requests = new AsyncLocalStorage();
const named = new AsyncLocalStorage({ defaultValue: 'fallback', name: 'named' });
const delay = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

test('store is undefined outside a run', requests.getStore(), undefined);
test('defaultValue outside a run', named.getStore(), 'fallback');
test('name option', named.name, 'named');
test('default name', requests.name, '');
testThrows('constructor requires new', () => AsyncLocalStorage());
testThrows('getStore checks receiver', () => requests.getStore.call({}));
testThrows('run requires a function', () => requests.run(1));
testThrows('options must be an object', () => new AsyncLocalStorage(1));

test('run returns the callback result', requests.run('a', () => requests.getStore()), 'a');
test('run restores afterwards', requests.getStore(), undefined);
test('run forwards arguments', requests.run(5, (a, b) => a + b + requests.getStore(), 1, 2), 8);
testDeep('instances are independent', requests.run({ id: 1 }, () => named.run('inner', () => [requests.getStore().id, named.getStore()])), [1, 'inner']);
testDeep('nested runs', requests.run('outer', () => [requests.run('inner', () => requests.getStore()), requests.getStore()]), ['inner', 'outer']);
test('exit clears the store', requests.run(1, () => requests.exit(() => requests.getStore())), undefined);
test('exit forwards arguments', requests.run(1, () => requests.exit((a, b) => a + b, 2, 3)), 5);
test('exit restores afterwards', requests.run(1, () => { requests.exit(() => {}); return requests.getStore(); }), 1);

const other = new AsyncLocalStorage();
requests.run('scoped', () => other.enterWith('entered'));
testDeep('enterWith on another instance survives run', [requests.getStore(), other.getStore()], [undefined, 'entered']);
other.disable();

test('enterWith on the same instance is undone by run', (requests.run('scoped', () => requests.enterWith('inner')), requests.getStore()), undefined);
test('an inner run of another instance keeps an outer enterWith', requests.run('outer', () => {
  other.run('inner', () => requests.enterWith('changed'));
  return requests.getStore();
}), 'changed');
test('exit keeps changes to other instances', (requests.exit(() => other.enterWith('via-exit')), other.getStore()), 'via-exit');
other.disable();

let restored = 'unset';
try {
  requests.run('thrown', () => { throw new Error('boom'); });
} catch {
  restored = requests.getStore();
}
test('run restores after a throw', restored, undefined);

class Derived extends AsyncLocalStorage {}
const derived = new Derived();
test('subclass instance', derived instanceof AsyncLocalStorage, true);
test('subclass run', derived.run('sub', () => derived.getStore()), 'sub');

const bound = requests.run('bound', () => AsyncLocalStorage.bind((value) => [requests.getStore(), value]));
testDeep('bind captures the current stores', bound(7), ['bound', 7]);
test('bind keeps the function length', AsyncLocalStorage.bind((a, b) => a + b).length, 2);
testThrows('bind requires a function', () => AsyncLocalStorage.bind(1));

const snapshot = requests.run('snapshot', () => AsyncLocalStorage.snapshot());
test('snapshot runs in the captured stores', snapshot((suffix) => requests.getStore() + suffix, '!'), 'snapshot!');
test('snapshot restores afterwards', requests.getStore(), undefined);

const resource = requests.run('resource', () => new AsyncResource('Test'));
test('runInAsyncScope', resource.runInAsyncScope(function (value) { return requests.getStore() + value + this.tag; }, { tag: '#' }, 1), 'resource1#');
testDeep('resource bind uses the call receiver', resource.bind(function () { return [requests.getStore(), this.key]; }).call({ key: 'k' }), ['resource', 'k']);
testDeep('resource bind with thisArg', resource.bind(function () { return [requests.getStore(), this.key]; }, { key: 'fixed' }).call({ key: 'other' }), ['resource', 'fixed']);
testDeep('static bind', requests.run('static', () => AsyncResource.bind(function () { return [requests.getStore(), this.key]; }, 'Test', { key: 'fixed' })).call({ key: 'other' }), ['static', 'fixed']);
test('emitDestroy returns the resource', resource.emitDestroy(), resource);
testThrows('AsyncResource requires new', () => AsyncResource('Test'));
test('nothing leaked from the sync section', requests.getStore(), undefined);

const results = {};

results.concurrent = await Promise.all([1, 2, 3].map((id) => requests.run({ id }, async () => {
  await delay(4 - id);
  await null;
  await new Promise((resolve) => process.nextTick(resolve));
  await new Promise((resolve) => setImmediate(resolve));
  await new Promise((resolve) => queueMicrotask(resolve));
  return requests.getStore().id;
})));

results.callbacks = await new Promise((resolve) => requests.run('callbacks', () => {
  setTimeout(() => queueMicrotask(() => process.nextTick(() => resolve(requests.getStore()))), 1);
}));

results.then = await requests.run('then', () => Promise.resolve().then(() => requests.getStore()));

let release;
const pending = new Promise((resolve) => { release = resolve; });
const reaction = requests.run('registered', () => pending.then(() => requests.getStore()));
requests.run('resolver', () => release());
results.pending = await reaction;

results.exitAsync = await requests.run('kept', () => requests.exit(async () => {
  await 0;
  return requests.getStore();
}));

results.resourceLater = await new Promise((resolve) => {
  const later = requests.run('later', () => new AsyncResource('Later'));
  setTimeout(() => resolve(later.runInAsyncScope(() => requests.getStore())), 1);
});

results.refreshActive = await new Promise((resolve) => {
  const timer = requests.run('initial', () => setTimeout(() => resolve(requests.getStore()), 3));
  requests.run('refresh', () => timer.refresh());
});

results.refreshExpired = await new Promise((resolve) => {
  let fired = 0;
  const timer = requests.run('initial', () => setTimeout(() => {
    if (++fired === 2) return resolve(requests.getStore());
    setTimeout(() => requests.run('refresh', () => timer.refresh()), 1);
  }, 1));
});

results.refreshInCallback = await new Promise((resolve) => {
  let fired = 0;
  const timer = requests.run('initial', () => setTimeout(() => {
    if (++fired === 2) return resolve(requests.getStore());
    requests.run('refresh', () => timer.refresh());
  }, 1));
});

const refreshLater = (defer) => new Promise((resolve) => {
  let fired = 0;
  const timer = requests.run('initial', () => setTimeout(() => {
    if (++fired === 2) return resolve(requests.getStore());
    requests.run('refresh', () => defer(() => timer.refresh()));
  }, 1));
});

results.refreshMicrotask = await refreshLater((refresh) => queueMicrotask(refresh));
results.refreshThen = await refreshLater((refresh) => Promise.resolve().then(refresh));
results.refreshNextTick = await refreshLater((refresh) => process.nextTick(refresh));
results.refreshAwait = await refreshLater(async (refresh) => {
  await null;
  refresh();
});

function* entering() {
  requests.enterWith('generator');
  yield requests.getStore();
  yield requests.getStore();
}
results.generatorEnter = requests.run('caller', () => {
  const generator = entering();
  return [generator.next().value, generator.next().value];
});

async function* enteringAsync() {
  requests.enterWith('async-generator');
  yield requests.getStore();
  yield requests.getStore();
}
results.asyncGeneratorEnter = await requests.run('caller', async () => {
  const generator = enteringAsync();
  return [(await generator.next()).value, (await generator.next()).value];
});

results.beforeEnter = requests.getStore();

await (async () => {
  requests.enterWith('entered');
  results.enterSync = requests.getStore();
  await 0;
  results.enterAfterAwait = requests.getStore();
  await delay(1);
  results.enterAfterTimer = requests.getStore();
})();

results.enterCaller = requests.getStore();

results.enterIsolated = await named.run('scoped', async () => {
  await 0;
  return [named.getStore(), requests.getStore()];
});

results.runOverEnter = await requests.run('override', async () => {
  await 0;
  return requests.getStore();
});
results.afterOverride = requests.getStore();

requests.disable();
results.disabled = requests.getStore();
results.reenabled = requests.run('again', () => requests.getStore());

testDeep('concurrent runs stay isolated', results.concurrent, [1, 2, 3]);
test('timer, microtask and nextTick callbacks', results.callbacks, 'callbacks');
test('then on a settled promise', results.then, 'then');
test('then on a pending promise uses the registration store', results.pending, 'registered');
test('exit across await', results.exitAsync, undefined);
test('resource used from a later tick', results.resourceLater, 'later');
test('refresh of an active timer keeps its store', results.refreshActive, 'initial');
test('refresh of an expired timer captures the current store', results.refreshExpired, 'refresh');
test('refresh inside the callback keeps the original store', results.refreshInCallback, 'initial');
test('refresh from a microtask captures the current store', results.refreshMicrotask, 'refresh');
test('refresh from a promise reaction captures the current store', results.refreshThen, 'refresh');
test('refresh from nextTick captures the current store', results.refreshNextTick, 'refresh');
test('refresh after await captures the current store', results.refreshAwait, 'refresh');
testDeep('enterWith in a generator persists across yields', results.generatorEnter, ['generator', 'generator']);
testDeep('enterWith in an async generator persists across yields', results.asyncGeneratorEnter, ['async-generator', 'async-generator']);
test('store before enterWith', results.beforeEnter, undefined);
test('enterWith applies synchronously', results.enterSync, 'entered');
test('enterWith persists across await', results.enterAfterAwait, 'entered');
test('enterWith persists across a timer', results.enterAfterTimer, 'entered');
test('enterWith stays for the calling execution', results.enterCaller, 'entered');
testDeep('enterWith leaves other instances alone', results.enterIsolated, ['scoped', 'entered']);
test('run overrides an entered store', results.runOverEnter, 'override');
test('entered store returns after the run', results.afterOverride, 'entered');
test('disable clears the store', results.disabled, undefined);
test('run works after disable', results.reenabled, 'again');

summary();
