const assert = require('node:assert');

const warm = (run, rounds = 6000) => { let last; for (let i = 0; i < rounds; i++) last = run(i); return last; };

const plain = { id: 1, score: 2, tags: ['a'] };
const replaced = warm((i) => ({ ...plain, score: i }));
assert.deepStrictEqual(replaced, { id: 1, score: 5999, tags: ['a'] });
assert.deepStrictEqual(Object.keys(replaced), ['id', 'score', 'tags']);
assert.strictEqual(plain.score, 2);

const added = warm((i) => ({ ...plain, extra: i, id: 'own' }));
assert.deepStrictEqual(Object.entries(added), [['id', 'own'], ['score', 2], ['tags', ['a']], ['extra', 5999]]);

let reads = 0;
const accessor = { get score() { reads++; return 7; }, set score(value) { throw new Error('setter ran'); }, other: 1 };
const copied = warm((i) => ({ ...accessor, score: i, other: -i }));
assert.strictEqual(reads, 6000);
assert.deepStrictEqual(Object.getOwnPropertyDescriptor(copied, 'score'), { value: 5999, writable: true, enumerable: true, configurable: true });
assert.strictEqual(copied.other, -5999);

const locked = Object.freeze({ a: 1, b: 2 });
const unlocked = warm((i) => ({ ...locked, b: i }));
assert(!Object.isFrozen(unlocked));
unlocked.a = 5;
assert.deepStrictEqual(unlocked, { a: 5, b: 5999 });

Object.defineProperty(Object.prototype, 'inherited', { set() { throw new Error('inherited setter ran'); }, configurable: true });
assert.strictEqual(Object.getOwnPropertyDescriptor(warm((i) => ({ ...plain, inherited: i })), 'inherited').value, 5999);
delete Object.prototype.inherited;

function passed() { return { ...plain, args: arguments, score: arguments.length }; }
const args = warm((i) => passed(i, 'b')).args;
assert.strictEqual(args.length, 2);
assert.strictEqual(args[0], 5999);

const list = (from, limit) => { let at = from; return { ...plain, next: () => ({ ...plain, done: at >= limit, value: at++ }), [Symbol.iterator]() { return this; } }; };
assert.strictEqual(warm((i) => { let sum = 0; for (const value of list(i, i + 3)) sum += value; return sum; }), 5999 * 3 + 3);

const nested = warm((i) => ({ ...plain, inner: { ...plain, score: { ...plain, id: i } } }));
assert.strictEqual(nested.inner.score.id, 5999);

const order = [];
const step = (name, value) => { order.push(name); return value; };
assert.throws(() => warm((i) => { order.length = 0; return { ...step('source', plain), id: step('id', i), score: i === 5000 ? step('fail', null).missing : i, tags: step('tags', i) }; }), TypeError);
assert.deepStrictEqual(order, ['source', 'id', 'fail']);

const kept = [];
for (let i = 0; i < 40000; i++) {
  const made = { ...plain, score: { at: i }, tags: `t${i}` };
  if (i % 100 === 0) kept.push(made);
}
assert(kept.every((made, k) => made.score.at === k * 100 && made.tags === `t${k * 100}`));

async function later(i) { const made = { ...plain, score: await i }; return made.score; }
(async () => {
  let sum = 0;
  for (let i = 0; i < 3000; i++) sum += await later(i);
  assert.strictEqual(sum, 4498500);
  console.log('ok');
})();
