import { test, testThrows, summary } from './helpers.js';

console.log('Ant Global Tests\n');

test('Ant exists', typeof Ant, 'object');
test('version is string', typeof Ant.version, 'string');
test('version strict equality', Ant.version === process.versions.ant, true);
test('version format', /^\d+\.\d+\.\w+\.\d+$/.test(Ant.version), true);
test('channel is string', typeof Ant.channel, 'string');
test('channel is valid', ['stable', 'canary'].includes(Ant.channel), true);
test('version has no channel property', Ant.version.channel, undefined);
test('target is string', typeof Ant.target, 'string');
test('target not empty', Ant.target.length > 0, true);
test('revision is string', typeof Ant.revision, 'string');
test('buildDate is string', typeof Ant.buildDate, 'string');
test('host is string', typeof Ant.host, 'string');

const validHosts = [
  'cygwin',
  'darwin',
  'dragonfly',
  'emscripten',
  'freebsd',
  'gnu',
  'haiku',
  'linux',
  'netbsd',
  'openbsd',
  'windows',
  'sunos',
  'os/2'
];

test('host is valid', validHosts.includes(Ant.host), true);

test('typeof is function', typeof Ant.typeof, 'function');
test('typeof number', Ant.typeof(42), 'number');
test('typeof string', Ant.typeof('hello'), 'string');
test('typeof object', Ant.typeof({}), 'object');
test('typeof array', Ant.typeof([]), 'array');

test(
  'typeof function',
  Ant.typeof(() => {}),
  'function'
);

test('typeof null', Ant.typeof(null), 'null');
test('typeof undefined', Ant.typeof(undefined), 'undefined');
test('typeof boolean', Ant.typeof(true), 'boolean');
test('typeof missing argument', Ant.typeof(), 'undefined');
test('typeof bigint', Ant.typeof(1n), 'bigint');
test('typeof symbol', Ant.typeof(Symbol()), 'symbol');
test('typeof native function', Ant.typeof(Ant.stats), 'cfunc');
test('typeof promise', Ant.typeof(Promise.resolve()), 'promise');
test('typeof generator', Ant.typeof((function* () {})()), 'generator');
test('typeof arity', Ant.typeof.length, 1);
test('raw typeof requires an argument', typeof Ant.raw.typeof(0), 'number');
testThrows('raw typeof missing argument', () => Ant.raw.typeof());
test('Ant is frozen', Object.isFrozen(Ant), true);
test('Ant.cron rejects reassignment', Reflect.set(Ant, 'cron', null), false);
test('inspect arity', Ant.inspect.length, 0);

const originalInspect = console.inspect;
try {
  console.inspect = () => { throw new Error('unexpected console.inspect call'); };
  test('Ant.inspect uses the native inspector directly', Ant.inspect(), undefined);
} finally {
  console.inspect = originalInspect;
}

test('stats is function', typeof Ant.stats, 'function');
test('c is not top-level', typeof Ant.c, 'undefined');
test('raw is object', typeof Ant.raw, 'object');
test('raw.typeof is function', typeof Ant.raw.typeof, 'function');
test('sleep is function', typeof Ant.sleep, 'function');
test('msleep is function', typeof Ant.msleep, 'function');
test('usleep is function', typeof Ant.usleep, 'function');
test('signal is function', typeof Ant.signal, 'function');
test('serve is function', typeof Ant.serve, 'function');
test('queueNextTick is function', typeof Ant.queueNextTick, 'function');
test('queueNextTick length', Ant.queueNextTick.length, 1);

let nextTickThrew = false;
try {
  Ant.queueNextTick(1);
} catch (error) {
  nextTickThrew = error instanceof TypeError;
}
test('queueNextTick rejects non-functions', nextTickThrew, true);

const tickOrder = await new Promise((resolve) => setTimeout(() => {
  const order = [];
  Promise.resolve().then(() => order.push('promise'));
  queueMicrotask(() => order.push('microtask'));
  Ant.queueNextTick((a, b) => order.push(`tick:${a}${b}`), 1, 2);
  setTimeout(() => resolve(order), 0);
  order.push('sync');
}, 0));
test('queueNextTick runs before promise jobs and forwards arguments', tickOrder.join(), 'sync,tick:12,promise,microtask');

summary();
