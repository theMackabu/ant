const assert = require('node:assert');

const name = (type, code, options = {}) => new Intl.DisplayNames('en', { type, ...options }).of(code);
assert.strictEqual(name('region', 'US'), 'United States');
assert.strictEqual(name('region', '419'), 'Latin America');
assert.strictEqual(name('language', 'fr'), 'French');
assert.strictEqual(name('language', 'en-GB'), 'British English');
assert.strictEqual(name('language', 'en-GB', { languageDisplay: 'standard' }), 'English (United Kingdom)');
assert.strictEqual(name('script', 'Latn'), 'Latin');
assert.strictEqual(name('currency', 'usd'), 'US Dollar');
assert.strictEqual(name('currency', 'EUR', { style: 'short' }), '€');
assert.strictEqual(name('calendar', 'gregory'), 'Gregorian Calendar');
assert.strictEqual(name('dateTimeField', 'year'), 'year');
assert.strictEqual(name('dateTimeField', 'weekday', { style: 'short' }), 'day of wk.');
assert.strictEqual(name('region', 'ZZ'), 'Unknown Region');
assert.strictEqual(name('region', 'XX'), 'XX');
assert.strictEqual(name('region', 'XX', { fallback: 'none' }), undefined);
assert.deepStrictEqual(new Intl.DisplayNames('en', { type: 'language' }).resolvedOptions(), {
  locale: 'en',
  style: 'long',
  type: 'language',
  fallback: 'code',
  languageDisplay: 'dialect',
});
assert.throws(() => new Intl.DisplayNames('en'), TypeError);
assert.throws(() => new Intl.DisplayNames('en', {}), TypeError);
assert.throws(() => name('region', 'USA'), RangeError);
assert.throws(() => name('dateTimeField', 'decade'), RangeError);

const duration = { years: 1, months: 2, weeks: 3, days: 3, hours: 4, minutes: 5, seconds: 6, milliseconds: 7, microseconds: 8, nanoseconds: 9 };
const format = (style, value = duration, options = {}) => new Intl.DurationFormat('en', { style, ...options }).format(value);
assert.strictEqual(format('long'), '1 year, 2 months, 3 weeks, 3 days, 4 hours, 5 minutes, 6 seconds, 7 milliseconds, 8 microseconds, 9 nanoseconds');
assert.strictEqual(format('short'), '1 yr, 2 mths, 3 wks, 3 days, 4 hr, 5 min, 6 sec, 7 ms, 8 μs, 9 ns');
assert.strictEqual(format('narrow'), '1y 2m 3w 3d 4h 5m 6s 7ms 8μs 9ns');
assert.strictEqual(format('digital'), '1 yr, 2 mths, 3 wks, 3 days, 4:05:06.007008009');
assert.strictEqual(format('digital', { hours: 1, minutes: 2, seconds: 3 }), '1:02:03');
assert.strictEqual(format('digital', { minutes: 2, seconds: 3 }), '0:02:03');
assert.strictEqual(format('digital', { seconds: 1, milliseconds: 500 }, { fractionalDigits: 2 }), '0:00:01.50');
assert.strictEqual(format('short', { hours: -1, minutes: -30 }), '-1 hr, 30 min');
assert.strictEqual(format('long', { hours: 1, seconds: 0 }, { secondsDisplay: 'always' }), '1 hour, 0 seconds');
assert.strictEqual(format('long', { seconds: 1, milliseconds: 500 }, { milliseconds: 'numeric' }), '1.5 seconds');
assert.strictEqual(format('short', {}.constructor === Object ? { days: 0 } : {}), '');
assert.deepStrictEqual(new Intl.DurationFormat('en', { style: 'digital' }).formatToParts({ minutes: 2, seconds: 3 }), [
  { type: 'integer', value: '0', unit: 'hour' },
  { type: 'literal', value: ':' },
  { type: 'integer', value: '02', unit: 'minute' },
  { type: 'literal', value: ':' },
  { type: 'integer', value: '03', unit: 'second' },
]);
const resolved = new Intl.DurationFormat('en').resolvedOptions();
assert.strictEqual(resolved.style, 'short');
assert.strictEqual(resolved.hours, 'short');
assert.strictEqual(resolved.hoursDisplay, 'auto');
assert.throws(() => Intl.DurationFormat('en'), TypeError);
assert.throws(() => format('long', { hours: 1.5 }), RangeError);
assert.throws(() => format('long', { hours: 1, minutes: -1 }), RangeError);
assert.throws(() => format('long', {}), TypeError);
assert.throws(() => format('long', 5), TypeError);

console.log('PASS Intl.DisplayNames and Intl.DurationFormat');
