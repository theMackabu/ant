const assert = require('node:assert');

const cases = {
  'conjunction long': ['', 'a', 'a and b', 'a, b, and c'],
  'conjunction short': ['', 'a', 'a & b', 'a, b, & c'],
  'conjunction narrow': ['', 'a', 'a, b', 'a, b, c'],
  'disjunction long': ['', 'a', 'a or b', 'a, b, or c'],
  'unit long': ['', 'a', 'a, b', 'a, b, c'],
  'unit narrow': ['', 'a', 'a b', 'a b c'],
};
for (const [key, expected] of Object.entries(cases)) {
  const [type, style] = key.split(' ');
  const format = new Intl.ListFormat('en', { type, style });
  expected.forEach((want, count) => assert.strictEqual(format.format(['a', 'b', 'c'].slice(0, count)), want, `${key} ${count}`));
}

const format = new Intl.ListFormat('en');
assert.deepStrictEqual(format.formatToParts(['x', 'y']), [
  { type: 'element', value: 'x' },
  { type: 'literal', value: ' and ' },
  { type: 'element', value: 'y' },
]);
assert.strictEqual(format.format(new Set(['a', 'b'])), 'a and b');
assert.strictEqual(format.format(), '');
assert.deepStrictEqual(format.resolvedOptions(), { locale: 'en', type: 'conjunction', style: 'long' });
assert.strictEqual(Object.prototype.toString.call(format), '[object Intl.ListFormat]');
assert.strictEqual(Intl.ListFormat.length, 0);

assert.throws(() => Intl.ListFormat('en'), TypeError);
assert.throws(() => format.format(['a', 1]), TypeError);
assert.throws(() => new Intl.ListFormat('en', { type: 'bogus' }), RangeError);
assert.throws(() => new Intl.ListFormat('en', null), TypeError);
assert.throws(() => Intl.ListFormat.prototype.format.call({}, []), TypeError);

const withEmpty = new Intl.ListFormat('en').formatToParts(['', 'B']);
assert.strictEqual(withEmpty.map(part => part.value).join(''), new Intl.ListFormat('en').format(['', 'B']));
assert.deepStrictEqual(withEmpty.filter(part => part.type === 'element').map(part => part.value), ['B']);
assert.strictEqual(new Intl.ListFormat('en-GB').format(['A', 'B', 'C']), 'A, B and C');
assert.strictEqual(new Intl.ListFormat('en-US').format(['A', 'B', 'C']), 'A, B, and C');

console.log('PASS Intl.ListFormat');
