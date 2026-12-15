const assert = require('node:assert');

const flat = s => (s + '_').slice(0, -1);
const rope = s => (s.length > 1 ? s.slice(0, 1) + s.slice(1) : '' + s);
const words = ['', 'a', 'ab', 'abc', 'abd', 'xbc', 'abcd', 'abcdefg', 'abcdefgh', 'abcdefgx', 'abcdefghi', 'abcdefghj', 'é', 'é', 'ab\0', 'ab\0c', '\0', '日本', '日本語', '😀', 'a'.repeat(40)];
const others = [0, -0, 1, 1.5, NaN, Infinity, null, undefined, true, false, {}, [], Symbol('abc'), 10n, 2n ** 70n, 'abc'.length];
const twins = [[0, -0, true], [1, 1.0, true], [NaN, NaN, false], [10n, 10n, true], [2n ** 70n, 2n ** 70n, true], [10n, 11n, false], [10n, 10, false], [1, true, false], [null, undefined, false], [0, '', false], [0, null, false]];

function eq(a, b) { return a === b; }
function ne(a, b) { return a !== b; }
function isAbc(a) { return a === 'abc'; }
function abcIs(a) { return 'abc' === a; }
function notAbc(a) { return a !== 'abc'; }
function isEmpty(a) { return a === ''; }
function isWord8(a) { return a === 'abcdefgh'; }
function isLong(a) { return a === 'abcdefghi'; }
function isNul(a) { return a === 'ab\0'; }
function isKanji(a) { return a === '日本'; }
function pick(a) {
  switch (a) {
    case 'a': return 1;
    case 'ab': return 2;
    case 'abc': return 3;
    case 'abcdefgh': return 4;
    case 'abcdefghi': return 5;
    case '': return 6;
    case '日本': return 7;
    case 'ab\0': return 8;
    default: return 0;
  }
}

const picked = { a: 1, ab: 2, abc: 3, abcdefgh: 4, abcdefghi: 5, '': 6, '日本': 7, 'ab\0': 8 };
const forms = [s => s, flat, rope, s => String(Buffer.from(s)), s => [...s].join('')];

function check() {
  for (const x of words) for (const fx of forms) {
    const a = fx(x);
    assert.strictEqual(isAbc(a), x === 'abc');
    assert.strictEqual(abcIs(a), x === 'abc');
    assert.strictEqual(notAbc(a), x !== 'abc');
    assert.strictEqual(isEmpty(a), x === '');
    assert.strictEqual(isWord8(a), x === 'abcdefgh');
    assert.strictEqual(isLong(a), x === 'abcdefghi');
    assert.strictEqual(isNul(a), x === 'ab\0');
    assert.strictEqual(isKanji(a), x === '日本');
    assert.strictEqual(pick(a), Object.hasOwn(picked, x) ? picked[x] : 0);
    for (const y of words) for (const fy of forms) {
      const b = fy(y);
      assert.strictEqual(eq(a, b), words.indexOf(x) === words.indexOf(y), `${JSON.stringify(x)} === ${JSON.stringify(y)}`);
      assert.strictEqual(ne(a, b), words.indexOf(x) !== words.indexOf(y));
    }
  }
  for (const o of others) {
    assert.strictEqual(isAbc(o), false);
    assert.strictEqual(abcIs(o), false);
    assert.strictEqual(notAbc(o), true);
    assert.strictEqual(isEmpty(o), false);
    assert.strictEqual(pick(o), 0);
    assert.strictEqual(eq(o, 'abc'), false);
    assert.strictEqual(eq('abc', o), false);
    assert.strictEqual(eq(o, o), !(typeof o === 'number' && o !== o));
  }
  for (const a of others) for (const b of others) {
    const same = others.indexOf(a) === others.indexOf(b) ? !(typeof a === 'number' && a !== a) : (a === 0 && b === 0) || (typeof a === 'number' && a === b);
    assert.strictEqual(eq(a, b), same);
    assert.strictEqual(ne(a, b), !same);
  }
  for (const [a, b, same] of twins) {
    assert.strictEqual(eq(a, b), same);
    assert.strictEqual(eq(b, a), same);
    assert.strictEqual(ne(a, b), !same);
  }
}

for (let round = 0; round < 40; round++) check();
console.log('opt string strict equals ok');
