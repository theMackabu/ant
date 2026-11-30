const assert = require('node:assert');

const format = (options, value, locale = 'en-US') => new Intl.NumberFormat(locale, options).format(value);

assert.strictEqual(format({}, 1234567.891), '1,234,567.891');
assert.strictEqual(format({}, -0), '-0');
assert.strictEqual(format({}, NaN), 'NaN');
assert.strictEqual(format({}, -Infinity), '-∞');
assert.strictEqual(format({}, 12345678901234567890n), '12,345,678,901,234,567,890');
assert.strictEqual(format({}, '1234567890123456789.5'), '1,234,567,890,123,456,789.5');
assert.strictEqual(format({ minimumFractionDigits: 2 }, 1), '1.00');
assert.strictEqual(format({ maximumSignificantDigits: 3 }, 123456), '123,000');
assert.strictEqual(format({ minimumIntegerDigits: 3 }, 5), '005');
assert.strictEqual(format({ useGrouping: false }, 12345), '12345');
assert.strictEqual(format({ useGrouping: 'min2' }, 1234), '1234');
assert.strictEqual(format({ roundingMode: 'floor', maximumFractionDigits: 0 }, 1.9), '1');
assert.strictEqual(format({ roundingIncrement: 5, minimumFractionDigits: 2, maximumFractionDigits: 2 }, 1.13), '1.15');
assert.strictEqual(format({ trailingZeroDisplay: 'stripIfInteger', minimumFractionDigits: 2 }, 3), '3');
assert.strictEqual(format({ signDisplay: 'always' }, 0), '+0');
assert.strictEqual(format({ signDisplay: 'exceptZero' }, -0.0001), '0');

assert.strictEqual(format({ style: 'percent' }, 0.256), '26%');
assert.strictEqual(format({ style: 'currency', currency: 'USD' }, -1234.5), '-$1,234.50');
assert.strictEqual(format({ style: 'currency', currency: 'EUR' }, 5), '€5.00');
assert.strictEqual(format({ style: 'currency', currency: 'JPY' }, 5), '¥5');
assert.strictEqual(format({ style: 'currency', currency: 'USD', currencySign: 'accounting' }, -5), '($5.00)');
assert.strictEqual(format({ style: 'currency', currency: 'USD', currencyDisplay: 'code' }, 5), 'USD 5.00');
assert.strictEqual(format({ style: 'currency', currency: 'USD', currencyDisplay: 'name' }, 1), '1.00 US dollars');
assert.strictEqual(format({ style: 'unit', unit: 'kilometer-per-hour' }, 50), '50 km/h');
assert.strictEqual(format({ style: 'unit', unit: 'liter', unitDisplay: 'long' }, 1), '1 liter');
assert.strictEqual(format({ style: 'unit', unit: 'liter', unitDisplay: 'long' }, 2), '2 liters');

assert.strictEqual(format({ notation: 'compact' }, 1234), '1.2K');
assert.strictEqual(format({ notation: 'compact' }, 999999), '1M');
assert.strictEqual(format({ notation: 'compact', compactDisplay: 'long' }, 1234567), '1.2 million');
assert.strictEqual(format({ notation: 'scientific' }, 123456), '1.235E5');
assert.strictEqual(format({ notation: 'engineering' }, 123456), '123.456E3');

assert.strictEqual(format({}, 1234567, 'en-IN'), '12,34,567');
assert.strictEqual(format({}, 123, 'en-u-nu-deva'), '१२३');
assert.strictEqual(format({ numberingSystem: 'fullwide' }, 12), '１２');

const currency = new Intl.NumberFormat('en-US', { style: 'currency', currency: 'USD' });
assert.deepStrictEqual(currency.formatToParts(-1234.5), [
  { type: 'minusSign', value: '-' },
  { type: 'currency', value: '$' },
  { type: 'integer', value: '1' },
  { type: 'group', value: ',' },
  { type: 'integer', value: '234' },
  { type: 'decimal', value: '.' },
  { type: 'fraction', value: '50' },
]);
assert.strictEqual(new Intl.NumberFormat('en-US').formatRange(3, 5), '3–5');
assert.strictEqual(currency.formatRange(3, 5), '$3.00 – $5.00');
assert.strictEqual(new Intl.NumberFormat('en-US', { maximumFractionDigits: 0 }).formatRange(2.9, 3.1), '~3');
assert.strictEqual(currency.formatRangeToParts(3, 5)[0].source, 'startRange');

assert.deepStrictEqual(new Intl.NumberFormat('en-US').resolvedOptions(), {
  locale: 'en-US',
  numberingSystem: 'latn',
  style: 'decimal',
  minimumIntegerDigits: 1,
  minimumFractionDigits: 0,
  maximumFractionDigits: 3,
  useGrouping: 'auto',
  notation: 'standard',
  signDisplay: 'auto',
  roundingIncrement: 1,
  roundingMode: 'halfExpand',
  roundingPriority: 'auto',
  trailingZeroDisplay: 'auto',
});

const { format: bound } = new Intl.NumberFormat('en-US');
assert.strictEqual(bound(1000), '1,000');
assert.strictEqual(bound.name, '');
assert.ok(Intl.NumberFormat('en-US') instanceof Intl.NumberFormat);

assert.strictEqual((1234.5).toLocaleString(), '1,234.5');
assert.strictEqual((1234.5).toLocaleString('en-US', { style: 'currency', currency: 'USD' }), '$1,234.50');
assert.strictEqual((0.5).toLocaleString(undefined, { style: 'percent' }), '50%');
assert.strictEqual(1234567n.toLocaleString('en-US', { maximumSignificantDigits: 2 }), '1,200,000');

assert.throws(() => new Intl.NumberFormat('en', { style: 'currency' }), TypeError);
assert.throws(() => new Intl.NumberFormat('en', { style: 'unit', unit: 'bogus' }), RangeError);
assert.throws(() => new Intl.NumberFormat('en', { maximumFractionDigits: 101 }), RangeError);
assert.throws(() => new Intl.NumberFormat('en').formatRange(1, NaN), RangeError);
assert.throws(() => new Intl.NumberFormat('en').formatRange(1), TypeError);

const ungrouped = new Intl.NumberFormat('en', { useGrouping: false });
assert.strictEqual(ungrouped.format('0x20000000000001'), '9007199254740993');
assert.strictEqual(ungrouped.format('\u00a09007199254740993\u00a0'), '9007199254740993');
assert.strictEqual(ungrouped.format('0b11'), '3');
assert.strictEqual(ungrouped.format('0o17'), '15');
assert.strictEqual(ungrouped.format('-0x10'), 'NaN');
assert.strictEqual(ungrouped.format(''), '0');

console.log('PASS Intl.NumberFormat');
