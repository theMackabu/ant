const assert = require('node:assert/strict');

let seed = 99;
const random = limit => {
  seed = (Math.imul(seed, 1103515245) + 12345) & 0x7fffffff;
  return (seed >>> 8) % limit;
};
const pick = list => list[random(list.length)];

function reference(text, separator, limit = 2 ** 32 - 1) {
  const parts = [];
  if (limit === 0) return parts;
  if (separator === '') return Array.from({ length: Math.min(text.length, limit) }, (_, i) => text[i]);
  let start = 0;
  for (let i = 0; i + separator.length <= text.length;) {
    if (text.substr(i, separator.length) !== separator) i++;
    else {
      parts.push(text.slice(start, i));
      if (parts.length === limit) return parts;
      start = i += separator.length;
    }
  }
  parts.push(text.slice(start));
  return parts;
}

const alphabets = [['a', 'b', ','], ['a', ',', ' '], ['é', 'a', ','], ['😀', 'é', 'a'], ['\ud83d', '\ude00', 'a'], ['x']];
for (let round = 0; round < 8000; round++) {
  const alphabet = alphabets[round % alphabets.length];
  const make = length => Array.from({ length }, () => pick(alphabet)).join('');
  const text = make(random(round % 9 ? 40 : 400));
  const separator = make(random(4));
  const label = JSON.stringify({ text, separator });
  assert.deepEqual(text.split(separator), reference(text, separator), label);
  const limit = random(6);
  assert.deepEqual(text.split(separator, limit), reference(text, separator, limit), label);
  assert.equal(text.split(separator).join(separator), text, label);
}

for (const separator of [',', ', ', '\r\n', 'é', '—ab', '\ud83d', '-'.repeat(32), '-'.repeat(33), `Q${'xyz'.repeat(30)}`]) {
  for (const count of [31, 32, 33, 34, 63, 64, 65, 500]) {
    for (const make of [i => '', i => 'a', i => `piece ${i}`, i => (i < 40 ? '' : 'long piece '.repeat(i % 60)), i => `ö${i}`]) {
      const pieces = Array.from({ length: count }, (_, i) => make(i));
      const text = pieces.join(separator);
      const label = JSON.stringify({ separator, count, make: String(make) });
      assert.deepEqual(text.split(separator), pieces, label);
      for (const limit of [1, 31, 32, 33, 64, count - 1, count, count + 1])
        assert.deepEqual(text.split(separator, limit), pieces.slice(0, limit), `${label} ${limit}`);
    }
  }
}

const order = [];
const tracked = (name, value) => ({ toString() { order.push(name); return value; }, valueOf() { order.push(name); return value; } });
assert.deepEqual(String.prototype.split.call(tracked('string', 'a-b-c'), tracked('separator', '-'), tracked('limit', 2)), ['a', 'b']);
assert.deepEqual(order, ['string', 'limit', 'separator']);
assert.deepEqual('a-b'.split(tracked('separator', '-'), 0), []);
assert.deepEqual(order.length, 4);
for (let round = 0; round < 20; round++) {
  const pieces = Array.from({ length: 20000 }, (_, i) => `piece ${round} ${i}`);
  const parts = String.prototype.split.call({ toString: () => pieces.join('<=>') }, { toString: () => ['<', '=>'].join('') });
  assert.deepEqual(parts, pieces);
}

const many = Array.from({ length: 100000 }, (_, i) => `item ${i}`);
assert.deepEqual(many.join(', ').split(', '), many);
assert.deepEqual(many.join('\n').split('\n'), many);
assert.equal('z'.repeat(200000).split('').length, 200000);

for (const parts of ['a, b, c'.split(', '), 'abc'.split('')]) {
  assert.equal(Array.isArray(parts), true);
  assert.deepEqual(Object.getOwnPropertyDescriptor(parts, 0), { value: 'a', writable: true, enumerable: true, configurable: true });
  parts.push('d');
  parts[6] = 'g';
  assert.deepEqual([parts.length, 4 in parts, parts[3], parts.indexOf('c')], [7, false, 'd', 2]);
}
assert.deepEqual([''.split(''), ''.split(','), 'a'.split('a'), 'a'.split(), 'a,b'.split(undefined)], [[], [''], ['', ''], ['a'], ['a,b']]);

console.log('string split paths ok');
