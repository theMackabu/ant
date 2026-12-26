const assert = require('node:assert');
const { AsyncLocalStorage } = require('node:async_hooks');

const variable = new AsyncContext.Variable();
const storage = new AsyncLocalStorage();
const TASKS = 400;

function churn(seed) {
  const garbage = [];
  for (let i = 0; i < 200; i++) garbage.push({ seed, i, text: 'x'.repeat(16) + i });
  return garbage.length;
}

function* steps(id) {
  for (let i = 0; i < 3; i++) {
    churn(id);
    yield variable.get().id + storage.getStore().id;
  }
}

async function task(id) {
  const generator = steps(id);
  let total = 0;

  await null;
  churn(id);
  total += generator.next().value;

  await new Promise((resolve) => setTimeout(resolve, id % 5));
  churn(id);
  total += generator.next().value;

  await new Promise((resolve) => queueMicrotask(resolve));
  await new Promise((resolve) => process.nextTick(resolve));
  await new Promise((resolve) => setImmediate(resolve));
  churn(id);
  total += generator.next().value;

  const settled = await Promise.resolve(id).then((value) => {
    churn(value);
    return variable.get().id;
  });

  return [variable.get().id, storage.getStore().id, total, settled];
}

function* agedSteps() {
  for (;;) {
    churn(0);
    for (let i = 0; i < 300; i++) churn(i);
    yield storage.getStore();
  }
}

function agedGeneratorKeepsResumerStore() {
  const generator = agedSteps();
  generator.next();
  for (let i = 0; i < 1500; i++) churn(i);
  generator.next();
  for (let i = 0; i < 1500; i++) churn(i);

  for (let round = 0; round < 20; round++) {
    storage.enterWith({ id: round });
    generator.next();
    assert.strictEqual(storage.getStore().id, round);
  }

  storage.disable();
}

function refreshedTimerKeepsItsStore() {
  return new Promise((resolve) => {
    let fired = 0;
    const timer = storage.run({ id: 'initial' }, () => setTimeout(() => {
      if (++fired === 2) return resolve(storage.getStore().id);
      setTimeout(() => {
        for (let i = 0; i < 2000; i++) churn(i);
        storage.run({ id: 'refresh' }, () => timer.refresh());
        for (let i = 0; i < 2000; i++) churn(i);
      }, 1);
    }, 1));
  });
}

function selfRefreshedTimerKeepsItsStore() {
  return new Promise((resolve) => {
    let fired = 0;
    const timer = storage.run({ id: 'initial' }, () => setTimeout(() => {
      if (++fired === 2) return resolve(storage.getStore().id);
      storage.enterWith({ id: 'replaced' });
      for (let i = 0; i < 2000; i++) churn(i);
      timer.refresh();
      for (let i = 0; i < 2000; i++) churn(i);
    }, 1));
  });
}

async function caughtHostExceptionReleasesStore() {
  const net = require('node:net');
  const server = net.createServer((socket) => {
    socket.on('error', () => {});
    socket.end('x');
  });
  await new Promise((resolve) => server.listen(0, '127.0.0.1', resolve));

  let ref;
  await new Promise((resolve) => {
    const store = { payload: new Array(1000).fill(0) };
    ref = new WeakRef(store);

    const client = storage.run(store, () => net.connect(server.address().port, '127.0.0.1'));
    client.on('error', () => { throw new Error('listener'); });
    client.on('data', () => {
      try {
        client.destroy(new Error('destroyed'));
      } catch {}
    });
    client.on('close', resolve);
  });

  await new Promise((resolve) => server.close(resolve));
  for (let round = 0; round < 8 && ref.deref(); round++) {
    for (let i = 0; i < 400; i++) churn(i);
    await new Promise((resolve) => setTimeout(resolve, 2));
  }

  assert.strictEqual(ref.deref(), undefined);
}

async function closedDuplexReleasesStore() {
  const { Duplex } = require('node:stream');
  const server = require('node:http').createServer();
  const socket = new Duplex({ read() {}, write(c, e, done) { done(); } });
  let ref;
  await new Promise(resolve => {
    const store = { payload: new Array(1000).fill(0) };
    ref = new WeakRef(store);
    storage.run(store, () => server.emit('connection', socket));
    socket.once('close', resolve);
    socket.destroy();
  });

  for (let round = 0; round < 8 && ref.deref(); round++) {
    for (let i = 0; i < 400; i++) churn(i);
    await new Promise(resolve => setTimeout(resolve, 2));
  }
  assert.strictEqual(socket.destroyed, true);
  assert.strictEqual(ref.deref(), undefined);
}

async function closedChannelsReleaseStores() {
  const { BroadcastChannel, MessageChannel, receiveMessageOnPort } = require('node:worker_threads');
  const refs = [];
  function create(factory) {
    const store = { payload: new Array(1000).fill(0) };
    refs.push(new WeakRef(store));
    return storage.run(store, factory);
  }
  const broadcast = create(() => new BroadcastChannel('async-context-gc'));
  broadcast.close();
  const sent = create(() => new MessageChannel());
  const receiver = new MessageChannel();
  receiver.port2.postMessage(sent.port1, [sent.port1]);
  receiveMessageOnPort(receiver.port1).message.close();
  receiver.port1.close();
  sent.port2.close();

  for (let round = 0; round < 8 && refs.some(ref => ref.deref()); round++) {
    for (let i = 0; i < 400; i++) churn(i);
    await new Promise(resolve => setTimeout(resolve, 2));
  }
  assert.strictEqual(broadcast.name, 'async-context-gc');
  assert.ok(sent.port1);
  for (const ref of refs) assert.strictEqual(ref.deref(), undefined);
}

async function main() {
  await closedChannelsReleaseStores();
  await caughtHostExceptionReleasesStore();
  await closedDuplexReleasesStore();
  agedGeneratorKeepsResumerStore();
  assert.strictEqual(await refreshedTimerKeepsItsStore(), 'refresh');
  assert.strictEqual(await selfRefreshedTimerKeepsItsStore(), 'initial');

  const pending = [];
  for (let id = 0; id < TASKS; id++) {
    pending.push(variable.run({ id }, () => storage.run({ id: id * 2 }, () => task(id))));
  }

  const results = await Promise.all(pending);
  for (let id = 0; id < TASKS; id++) {
    assert.deepStrictEqual(results[id], [id, id * 2, id * 9, id]);
  }

  assert.strictEqual(variable.get(), undefined);
  assert.strictEqual(storage.getStore(), undefined);
  console.log('ok');
}

main().catch((error) => {
  console.error(error);
  process.exit(1);
});
