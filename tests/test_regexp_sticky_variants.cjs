const assert = require('node:assert');

const text = '  foo bar_baz 12345 qux\n'.repeat(200);

function tokens(re) {
  const found = [];
  re.lastIndex = 0;
  for (let match; (match = re.exec(text)); ) found.push(match[1]);
  return found;
}

const sticky = tokens(/\s*(\w+)/y);
assert.deepStrictEqual(sticky, tokens(/\s*(\w+)/g));
assert.strictEqual(sticky.length, 800);

const word = /b+/y;
for (let round = 0; round < 5; round++) {
  word.lastIndex = 1;
  assert.strictEqual(word.exec('abbbc')[0], 'bbb');
  assert.strictEqual(word.lastIndex, 4);
  word.lastIndex = 0;
  assert.strictEqual(word.exec('abbbc'), null);
  assert.strictEqual(word.lastIndex, 0);
}

assert.deepStrictEqual('a1b22c333d'.split(/\d+/y), ['a', 'b', 'c', 'd']);
assert.strictEqual('xbbxbb'.replace(word, '-'), 'xbbxbb');
assert.strictEqual('bbxbb'.replace(/b+/gy, '-'), '-xbb');

const named = /(?<key>\w+)=(?<value>\d+);/y;
const pairs = [];
for (let match; (match = named.exec('a=1;bb=22;ccc=333;')); ) pairs.push([match.groups.key, match.groups.value, match.index]);
assert.deepStrictEqual(pairs, [['a', '1', 0], ['bb', '22', 4], ['ccc', '333', 10]]);

const folded = /é+/iy;
for (let round = 0; round < 3; round++) {
  folded.lastIndex = 1;
  assert.strictEqual(folded.exec('xÉéÉy')[0], 'ÉéÉ');
}

console.log('regexp sticky variants test passed');
