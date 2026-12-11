const assert = require('node:assert');

for (const [fill, pairs] of [[1000, 200], [5004, 1000], [30004, 4000], [200004, 30000]]) {
  const filler = 'z'.repeat(fill);
  assert.strictEqual(filler.replace(/(z)$/, '[$1]').length, fill + 2);
  const dense = 'ab'.repeat(pairs);
  assert.strictEqual(dense.replace(/[a]/g, ''), 'b'.repeat(pairs));
  assert.strictEqual(filler.replace(/(z)$/, '[$1]').length, fill + 2);
  assert.strictEqual(dense.replace(/a/g, ''), 'b'.repeat(pairs));
  assert.strictEqual(dense.replace(/[ab]/g, 'c'), 'c'.repeat(pairs * 2));
  assert.strictEqual(dense.replace(/b/g, 'cd'), 'acd'.repeat(pairs));
}

function reference(subject, needle, replacement, global) {
  let out = '';
  let pos = 0;
  for (;;) {
    const at = subject.indexOf(needle, pos);
    if (at < 0) break;
    out += subject.slice(pos, at) + replacement;
    pos = at + needle.length;
    if (!global) break;
  }
  return out + subject.slice(pos);
}

function escape(source) {
  return source.replace(/[\\^$.*+?()[\]{}|\/]/g, '\\$&');
}

let seed = 0x2545f491;
function random(limit) {
  seed ^= seed << 13;
  seed >>>= 0;
  seed ^= seed >>> 17;
  seed ^= seed << 5;
  seed >>>= 0;
  return seed % limit;
}

function randomString(alphabet, length) {
  const chars = Array.from(alphabet);
  let out = '';
  for (let i = 0; i < length; i++) out += chars[random(chars.length)];
  return out;
}

const lengths = [0, 1, 2, 15, 16, 17, 31, 32, 33, 63, 64, 65, 79, 80, 81, 95, 96, 97, 127, 128, 129, 255, 256, 257, 1000, 4096];
const alphabets = ['ab', 'abc_', 'abé', 'xyzd12', 'a😀b', 'ab\ud800c'];
const replacements = ['', 'X', 'é', 'a longer replacement than any needle', '\ude00'];

for (const length of lengths) {
  for (const alphabet of alphabets) {
    for (const needleLength of [1, 2, 3, 5, 16, 31, 32, 33]) {
      let subject = randomString(alphabet, length);
      let needle = length ? subject.substr(random(length), needleLength) : '';
      if (!needle) needle = randomString(alphabet, needleLength);
      if (random(2)) subject += needle;
      if (random(2)) subject = needle + subject;
      const replacement = replacements[random(replacements.length)];
      for (const global of [true, false]) {
        const re = new RegExp(escape(needle), global ? 'g' : '');
        re.lastIndex = 2;
        assert.strictEqual(subject.replace(re, replacement), reference(subject, needle, replacement, global));
        assert.strictEqual(re.lastIndex, global ? 0 : 2);
      }
    }
  }
}

assert.strictEqual('aaaaaaa'.replace(/aa/g, 'b'), 'bbba');
assert.strictEqual('abababab'.replace(/abab/g, ''), '');
assert.strictEqual('x'.repeat(5000).replace(/x/g, ''), '');
assert.strictEqual('x'.repeat(5000).replace(/x/g, 'yy'), 'y'.repeat(10000));
assert.strictEqual('ab'.repeat(3000).replace(/ab/g, 'b'), 'b'.repeat(3000));
assert.strictEqual(('-' + 'x'.repeat(200)).repeat(40).replace(/-/g, ''), 'x'.repeat(8000));
assert.strictEqual(('needle' + '.'.repeat(300)).repeat(9).replace(/needle/g, '<>'), ('<>' + '.'.repeat(300)).repeat(9));
assert.strictEqual('a\ud83db\ude00'.replace(/b/g, ''), 'a😀');
assert.strictEqual('a\ud83db\ude00'.replace(/b/g, '').length, 3);
assert.strictEqual('héllo wörld'.replace(/l/g, ''), 'héo wörd');
assert.strictEqual('ab'.replace(/b/, 'XY'), 'aXY');
assert.strictEqual('abc'.replace(/[b]/, 'a much longer replacement string'), 'aa much longer replacement stringc');

const trimmed = 'already trimmed';
assert.strictEqual(trimmed.replace(/^\s*|\s*$/g, ''), trimmed);
assert.strictEqual('  padded\t'.replace(/^\s*|\s*$/g, ''), 'padded');
assert.strictEqual('abc'.replace(/x*/g, ''), 'abc');
assert.strictEqual('abc'.replace(/x*/g, '-'), '-a-b-c-');
assert.strictEqual('a1b22c333'.replace(/\d*/g, ''), 'abc');
assert.strictEqual('one two  three'.replace(/\b\w+\b/g, ''), '   ');

const words = [];
for (let i = 0; i < 400; i++) words.push('w'.repeat(1 + (i * 7) % 5) + ' '.repeat(1 + (i * 3) % 6));
const text = words.join('');
assert.strictEqual(text.replace(/\b\w+\b/g, '').length, text.length - text.replace(/ /g, '').length);
assert.strictEqual(text.replace(/\s+/g, '-').split('-').length, 401);
assert.strictEqual(text.match(/w+/g).length, 400);
assert.deepStrictEqual(text.match(/w+/g), text.split(/ +/).slice(0, 400));

for (let gap = 0; gap < 40; gap++) {
  const subject = '.'.repeat(gap) + 'k' + '.'.repeat(gap + 1) + 'kk';
  const match = /k+/.exec(subject);
  assert.strictEqual(match.index, gap);
  assert.deepStrictEqual(subject.match(/k+/g), ['k', 'kk']);
  assert.strictEqual(subject.replace(/k+/g, '').length, gap * 2 + 1);
  assert.strictEqual(/k+/.exec('.'.repeat(gap)), null);
  const sticky = /k+/y;
  sticky.lastIndex = gap;
  assert.strictEqual(sticky.exec(subject).index, gap);
  const later = /[k]+/g;
  later.lastIndex = gap + 1;
  assert.strictEqual(later.exec(subject).index, gap * 2 + 2);
}

function statics() {
  return [RegExp.lastMatch, RegExp.leftContext, RegExp.rightContext, RegExp.$1, RegExp.lastParen].join('|');
}

/(z)(y)/.exec('--zy--');
'aXbXc'.replace(/Q/g, '');
assert.strictEqual(statics(), 'zy|--|--|z|y');
'aXbXc'.replace(/X/g, '');
assert.strictEqual(statics(), 'X|aXb|c||');
'aXbXc'.replace(/X/, '-');
assert.strictEqual(statics(), 'X|a|bXc||');
'a1b22c'.replace(/\d+/g, '');
assert.strictEqual(statics(), '22|a1b|c||');
'a1b22c'.replace(/(\d)+/g, '');
assert.strictEqual(statics(), '22|a1b|c|2|2');
'abc'.replace(/^\s*|\s*$/g, '');
assert.strictEqual(statics(), '|abc|||');
const seen = [];
'a1b22c'.replace(/\d+/g, (match) => {
  seen.push(statics());
  return '';
});
assert.deepStrictEqual(seen, ['22|a1b|c||', '22|a1b|c||']);
'a1b22c'.match(/[a-z]/g);
assert.strictEqual(statics(), 'c|a1b22|||');

console.log('ok');
