const assert = require('node:assert');

const warm = (run, rounds = 4000) => { let last; for (let i = 0; i < rounds; i++) last = run(i); return last; };
const symbol = Symbol('s');
const source = { b: 1, a: 2, 3: 'three', 1: 'one', [symbol]: 'sym' };

const copied = warm((i) => ({ first: i, ...source, a: i }));
assert.deepStrictEqual(Reflect.ownKeys(copied), ['1', '3', 'first', 'b', 'a', symbol]);
assert.deepStrictEqual([copied.first, copied.a, copied.b, copied[symbol]], [3999, 3999, 1, 'sym']);

for (const empty of [null, undefined, 5, true, 1n, Symbol('x'), () => {}, {}]) assert.deepStrictEqual(warm(() => ({ ...empty, z: 1 }), 600), { z: 1 });
assert.deepStrictEqual(warm(() => ({ ...'hey' })), { 0: 'h', 1: 'e', 2: 'y' });
assert.deepStrictEqual(warm(() => ({ ...[7, , 9] })), { 0: 7, 2: 9 });
assert.deepStrictEqual(warm(() => ({ ...new Uint8Array([4, 5]) })), { 0: 4, 1: 5 });
assert.deepStrictEqual((function () { return warm(() => ({ ...arguments, n: arguments.length })); })('p', 'q'), { 0: 'p', 1: 'q', n: 2 });
function direct() { return { ...arguments, n: arguments.length }; }
assert.deepStrictEqual(warm((i) => direct(i, 'q')), { 0: 3999, 1: 'q', n: 2 });

let reads = 0;
const counted = { get live() { return ++reads; }, plain: 1 };
Object.defineProperty(counted, 'hidden', { value: 1, enumerable: false });
const snapshot = warm(() => ({ ...counted }));
assert.strictEqual(reads, 4000);
assert.deepStrictEqual(Object.getOwnPropertyDescriptors(snapshot), {
  live: { value: 4000, writable: true, enumerable: true, configurable: true },
  plain: { value: 1, writable: true, enumerable: true, configurable: true },
});

const log = [];
const proxy = new Proxy({ x: 1, y: 2 }, {
  ownKeys(target) { log.push('keys'); return Reflect.ownKeys(target); },
  getOwnPropertyDescriptor(target, key) { log.push(`desc ${key}`); return Reflect.getOwnPropertyDescriptor(target, key); },
  get(target, key) { log.push(`get ${key}`); return target[key]; },
});
assert.deepStrictEqual(warm(() => { log.length = 0; return { ...proxy }; }), { x: 1, y: 2 });
assert.deepStrictEqual(log, ['keys', 'desc x', 'get x', 'desc y', 'get y']);
assert.deepStrictEqual(warm(() => { log.length = 0; const { x, ...rest } = proxy; return rest; }), { y: 2 });
assert.deepStrictEqual(log, ['get x', 'keys', 'desc y', 'get y']);

const rest = warm((i) => { const key = i & 1 ? 'b' : 'a'; const { [key]: taken, 1: one, [symbol]: sym, ...others } = source; return [taken, one, sym, others]; });
assert.deepStrictEqual(rest, [1, 'one', 'sym', { 3: 'three', a: 2 }]);
const pick = ({ b, ...others }, ...more) => [b, others, more.length];
assert.deepStrictEqual(warm(() => pick({ b: 1, c: 2, d: 3 }, 4, 5)), [1, { c: 2, d: 3 }, 2]);
const wide = Object.fromEntries(Array.from({ length: 60 }, (_, i) => [`k${i}`, i]));
const many = new Function('o', `const { ${Array.from({ length: 58 }, (_, i) => `k${i}: v${i}`).join(', ')}, ...others } = o; return others;`);
assert.deepStrictEqual(warm(() => many(wide), 1500), { k58: 58, k59: 59 });
for (const empty of [null, undefined]) assert.throws(() => { const { ...others } = empty; return others; }, TypeError);

const failing = { ok: 1, get bad() { throw new RangeError('bad'); } };
const guarded = (value, i) => { let made = 'none', step = i; try { step = i + 1; made = { ...value, i }; step = i + 2; } catch (error) { return [error.name, made, step - i]; } finally { step = -1; } return [made.i - i, step]; };
for (let i = 0; i < 6000; i++) {
  if (i % 1000 === 999) assert.deepStrictEqual(guarded(failing, i), ['RangeError', 'none', 1]);
  else assert.deepStrictEqual(guarded(source, i), [0, -1]);
}

const reduce = (state, action) => action.type === 'add' ? { ...state, count: state.count + action.by, last: action } : { ...state, items: [...state.items, action.type].slice(-3) };
let state = { count: 0, items: [], user: { name: 'n' } };
for (let i = 0; i < 9000; i++) state = reduce(state, i % 3 ? { type: 'add', by: i } : { type: `t${i}` });
assert.deepStrictEqual([state.count, state.items, state.user.name, Object.keys(state)], [26995500 + 4500, ['t8991', 't8994', 't8997'], 'n', ['count', 'items', 'user', 'last']]);

const grow = { a: 1 };
const seen = warm((i) => { if (i === 3000) grow.late = 'yes'; if (i === 3500) Object.defineProperty(grow, 'a', { get: () => 'got', enumerable: true }); return { ...grow, i }; });
assert.deepStrictEqual(seen, { a: 'got', late: 'yes', i: 3999 });

const kept = [];
for (let i = 0; i < 30000; i++) { const made = { ...source, a: { at: i }, b: `b${i}` }; if (i % 100 === 0) kept.push(made); }
assert(kept.every((made, k) => made.a.at === k * 100 && made.b === `b${k * 100}`));
console.log('ok');
