const assert = require('node:assert');
const { AsyncLocalStorage } = require('node:async_hooks');
const childProcess = require('node:child_process');
const crypto = require('node:crypto');
const dns = require('node:dns');

const storage = new AsyncLocalStorage();
const seen = [];
let refreshed;
let firings = 0;
let timer;

function onUncaught(error) {
  seen.push(`uncaught ${error.message}:${storage.getStore()}`);
  if (error.message === 'refreshing') storage.run('refresh', () => timer.refresh());
}

function onUnhandled(error, promise) {
  seen.push(`unhandled ${error.message}:${storage.getStore()}`);
  if (error.message === 'inline') storage.run('inline-handler', () => promise.catch(() => {}));
}

function onHandled() {
  seen.push('handled');
}

process.on('uncaughtException', onUncaught);
process.on('unhandledRejection', onUnhandled);
process.on('rejectionHandled', onHandled);

storage.run('timer', () => setTimeout(() => { throw new Error('timeout'); }, 1));
storage.run('immediate', () => setImmediate(() => { throw new Error('immediate'); }));
storage.run('tick', () => process.nextTick(() => { throw new Error('tick'); }));
storage.run('microtask', () => queueMicrotask(() => { throw new Error('microtask'); }));
storage.run('rejected', () => { Promise.reject(new Error('reject')); });
storage.run('async', () => { (async () => { await 0; throw new Error('async'); })(); });
storage.run('inline', () => { Promise.reject(new Error('inline')); });

storage.run('dns', () => dns.lookup('localhost', () => { throw new Error('lookup'); }));
storage.run('random', () => crypto.randomBytes(4, () => { throw new Error('bytes'); }));
storage.run('exec', () => childProcess.exec('echo hi', () => { throw new Error('exec'); }));

let reject;
storage.run('creator', () => new Promise((_, fail) => { reject = fail; }));
storage.run('rejecter', () => reject(new Error('late')));

const handledLater = storage.run('later', () => Promise.reject(new Error('later')));
setTimeout(() => storage.run('later-handler', () => handledLater.catch(() => {})), 10);

timer = storage.run('initial', () => setTimeout(() => {
  if (++firings === 1) throw new Error('refreshing');
  refreshed = storage.getStore();
}, 1));

setTimeout(() => {
  process.off('uncaughtException', onUncaught);
  process.off('unhandledRejection', onUnhandled);
  process.off('rejectionHandled', onHandled);

  assert.deepStrictEqual(seen.sort(), [
    'handled',
    'handled',
    'uncaught bytes:random',
    'uncaught exec:exec',
    'uncaught immediate:immediate',
    'uncaught lookup:dns',
    'uncaught microtask:microtask',
    'uncaught refreshing:initial',
    'uncaught tick:tick',
    'uncaught timeout:timer',
    'unhandled async:async',
    'unhandled inline:inline',
    'unhandled late:rejecter',
    'unhandled later:later',
    'unhandled reject:rejected',
  ]);
  assert.strictEqual(refreshed, 'refresh');
  assert.strictEqual(storage.getStore(), undefined);
  console.log('ok');
}, 300);
