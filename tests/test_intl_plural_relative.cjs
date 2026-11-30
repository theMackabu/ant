const assert = require('node:assert');

const cardinal = new Intl.PluralRules('en');
assert.deepStrictEqual([0, 1, 2, 1.5].map(n => cardinal.select(n)), ['other', 'one', 'other', 'other']);
const ordinal = new Intl.PluralRules('en', { type: 'ordinal' });
assert.deepStrictEqual([1, 2, 3, 4, 11, 21, 22, 23].map(n => ordinal.select(n)), ['one', 'two', 'few', 'other', 'other', 'one', 'two', 'few']);
assert.strictEqual(new Intl.PluralRules('en', { minimumFractionDigits: 1 }).select(1), 'other');
assert.strictEqual(cardinal.selectRange(1, 2), 'other');
assert.deepStrictEqual(cardinal.resolvedOptions().pluralCategories, ['one', 'other']);
assert.deepStrictEqual(ordinal.resolvedOptions().pluralCategories, ['one', 'two', 'few', 'other']);
assert.throws(() => Intl.PluralRules('en'), TypeError);
assert.throws(() => cardinal.selectRange(1, NaN), RangeError);

const long = new Intl.RelativeTimeFormat('en');
assert.strictEqual(long.format(3, 'month'), 'in 3 months');
assert.strictEqual(long.format(-1, 'day'), '1 day ago');
assert.strictEqual(long.format(-0, 'second'), '0 seconds ago');
assert.strictEqual(long.format(1000, 'seconds'), 'in 1,000 seconds');
assert.strictEqual(long.format(1.5, 'hour'), 'in 1.5 hours');

const auto = new Intl.RelativeTimeFormat(undefined, { numeric: 'auto', style: 'narrow' });
assert.strictEqual(auto.format(-1, 'day'), 'yesterday');
assert.strictEqual(auto.format(0, 'day'), 'today');
assert.strictEqual(auto.format(1, 'day'), 'tomorrow');
assert.strictEqual(auto.format(0, 'second'), 'now');
assert.strictEqual(auto.format(-2, 'week'), '2w ago');
assert.strictEqual(new Intl.RelativeTimeFormat('en', { style: 'short' }).format(2, 'quarter'), 'in 2 qtrs.');

assert.deepStrictEqual(long.formatToParts(-2, 'day'), [
  { type: 'integer', value: '2', unit: 'day' },
  { type: 'literal', value: ' days ago' },
]);
assert.deepStrictEqual(long.resolvedOptions(), { locale: 'en', style: 'long', numeric: 'always', numberingSystem: 'latn' });

assert.throws(() => long.format(1, 'fortnight'), RangeError);
assert.throws(() => long.format(Infinity, 'day'), RangeError);
assert.throws(() => Intl.RelativeTimeFormat('en'), TypeError);

console.log('PASS Intl.PluralRules and Intl.RelativeTimeFormat');
