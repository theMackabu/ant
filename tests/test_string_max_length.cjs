const assert = require('node:assert');
const { constants } = require('node:buffer');

const MAX = constants.MAX_STRING_LENGTH;
const tooLong = { name: 'RangeError', message: 'Invalid string length' };
const add = (a, b) => a + b;
if (process.versions.ant) assert.strictEqual(MAX, 2 ** 31 - 1);

function joined(length) {
  let result = '', piece = 'x';
  for (let rest = length; rest; rest = Math.floor(rest / 2)) {
    if (rest % 2) result = add(result, piece);
    if (rest > 1) piece = add(piece, piece);
  }
  return result;
}

const full = joined(MAX);
assert.strictEqual(full.length, MAX);

const joins = [add, (a, b) => `${a}${b}`, (a, b) => { const o = { s: a }; o.s += b; return o.s; }];
const long = 'y'.repeat(100);
for (const join of joins) {
  for (let i = 0; i < 3000; i++) assert.strictEqual(join(i & 1 ? 'a' : long, i & 2 ? 'b' : long).length, (i & 1 ? 1 : 100) + (i & 2 ? 1 : 100));
  assert.strictEqual(join(full, '').length, MAX);
  for (const [a, b] of [[full, 'x'], ['x', full], [full, long], [full, full]]) assert.throws(() => join(a, b), tooLong);
}

const doubled = { s: 'ab' };
assert.throws(() => { for (;;) doubled.s += doubled.s; }, tooLong);
assert.strictEqual(doubled.s.length, 2 ** Math.floor(Math.log2(MAX)));

const piece = 'x'.repeat(2 ** 26), fits = Math.floor(MAX / piece.length);
const append = (text, count) => {
  let s = '', i = 0;
  try { for (; i < count; i++) s += text; } catch (error) { return [error.name, i, s.length]; }
  return [i, s.length];
};
for (let i = 0; i < 300; i++) append('abc', 200);
assert.deepStrictEqual(append(piece, fits), [fits, fits * piece.length]);
assert.deepStrictEqual(append(piece, fits + 5), ['RangeError', fits, fits * piece.length]);

assert.throws(() => ''.concat(...Array(fits + 1).fill(piece)), tooLong);
assert.throws(() => 'x'.repeat(MAX + 1), tooLong);
assert.throws(() => 'x'.padEnd(MAX + 1), tooLong);

console.log('ok');
