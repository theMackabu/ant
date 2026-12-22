const assert = require('node:assert/strict');

let seed = 12345;
const random = limit => {
  seed = (Math.imul(seed, 1103515245) + 12345) & 0x7fffffff;
  return (seed >>> 8) % limit;
};

function reference(haystack, needle, from) {
  outer: for (let i = Math.min(from, haystack.length); i + needle.length <= haystack.length; i++) {
    for (let k = 0; k < needle.length; k++) if (haystack[i + k] !== needle[k]) continue outer;
    return i;
  }
  return -1;
}

for (let round = 0; round < 6000; round++) {
  const letters = 1 + random(3);
  const make = length => Array.from({ length }, () => String.fromCharCode(97 + random(letters))).join('');
  const text = make(random(round % 10 ? 90 : 700));
  const at = random(text.length + 1);
  const needle = round % 2 && text.length ? text.slice(at, at + 1 + random(40)) || 'a' : make(1 + random(round % 7 ? 6 : 50));
  const from = random(text.length + 2);
  const expected = reference(text, needle, from);

  const bytes = Buffer.from(`__${text}__`).subarray(2, 2 + text.length);
  const label = JSON.stringify({ text, needle, from });
  assert.equal(bytes.indexOf(needle, from), expected, label);
  assert.equal(bytes.indexOf(Buffer.from(needle), from), expected, label);
  assert.equal(bytes.includes(needle, from), expected !== -1, label);
  assert.equal(text.indexOf(needle, from), expected, label);
  assert.equal(`é${text}`.indexOf(needle, from + 1), expected === -1 ? -1 : expected + 1, label);
  assert.equal(text.includes(needle, from), expected !== -1, label);
  assert.equal(`${'é'.repeat(80)}${text}`.indexOf(needle, from + 80), expected === -1 ? -1 : expected + 80, label);
  if (needle.length === 1) assert.equal(bytes.indexOf(needle.charCodeAt(0), from), expected, label);
}

for (const size of [31, 32, 33, 34, 63, 64, 65, 200]) {
  for (const unit of ['a', 'ab', 'abcdefghijklmnopqrstuvwxyz']) {
    const run = unit.repeat(3000 / unit.length);
    const start = unit.repeat(size).slice(0, size - 2);
    for (const needle of [`${start}!${start[0]}`, `!${start}!`, `${start}ZZ`]) {
      for (const text of [run, run + needle, needle + run, `${run}${needle}${run}`, run + needle.slice(0, -1)]) {
        const expected = reference(text, needle, 0);
        const label = JSON.stringify({ size, unit, needle, length: text.length });
        assert.equal(text.indexOf(needle), expected, label);
        assert.equal(Buffer.from(text).indexOf(needle), expected, label);
        assert.equal(text.replace(needle, '#'), expected < 0 ? text : `${text.slice(0, expected)}#${text.slice(expected + size)}`, label);
      }
    }
  }
}

for (const pad of [0, 100]) {
  const text = 'ab,ab,' + 'x'.repeat(pad);
  const positions = [undefined, null, NaN, -5, -Infinity, 0, 0.9, 1, 3, '3', true, text.length, text.length + 9, Infinity, { valueOf: () => 2 }];
  const expected = [0, 0, 0, 0, 0, 0, 0, 3, 3, 3, 3, -1, -1, -1, 3];
  positions.forEach((position, i) => {
    assert.equal(text.indexOf('ab', position), expected[i], `${pad} ${String(position)}`);
    assert.equal(text.includes('ab', position), expected[i] !== -1, `${pad} ${String(position)}`);
  });
  assert.equal(text.indexOf(''), 0);
  assert.equal(text.indexOf('', 4), 4);
  assert.equal(text.indexOf('', 999), text.length);
  assert.equal(text.includes('', 999), true);
  assert.equal(''.indexOf(''), 0);
  assert.equal(''.indexOf('a'), -1);
  assert.equal('undefined'.indexOf(), 0);
  assert.equal(text.indexOf('é'), -1);
  assert.equal(`${text}😀é`.indexOf('é'), text.length + 2);
  assert.equal(`${text}😀`.indexOf('\ude00'), text.length + 1);
  assert.throws(() => text.includes(/a/), TypeError);
  assert.throws(() => String.prototype.indexOf.call(null, 'a'), TypeError);
  assert.throws(() => String.prototype.includes.call(undefined, 'a'), TypeError);
  assert.equal(String.prototype.indexOf.call(12345, 34), 2);
}

const high = Buffer.from([0, 255, 128, 0, 255, 0]);
assert.equal(high.indexOf(Buffer.from([255, 0])), 4);
assert.equal(high.indexOf(-1), 1);
assert.equal(high.indexOf(256 + 128), 2);
assert.equal(high.indexOf(''), 0);
assert.equal(high.indexOf('', 99), 6);
assert.equal(Buffer.alloc(0).indexOf(0), -1);
assert.equal(Buffer.from('abcabc').indexOf('abc', -3), 3);

console.log('byte search ok');
