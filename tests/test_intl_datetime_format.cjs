const assert = require('node:assert');

const date = new Date(Date.UTC(2019, 0, 3, 15, 4, 5, 123));
const format = (options, locale = 'en-US') => new Intl.DateTimeFormat(locale, { timeZone: 'UTC', ...options }).format(date);

assert.strictEqual(format({}), '1/3/2019');
assert.strictEqual(format({}, 'en-GB'), '03/01/2019');
assert.strictEqual(format({ weekday: 'long', year: 'numeric', month: 'long', day: 'numeric' }), 'Thursday, January 3, 2019');
assert.strictEqual(format({ year: 'numeric', month: 'short', day: 'numeric' }), 'Jan 3, 2019');
assert.strictEqual(format({ year: '2-digit', month: '2-digit', day: '2-digit' }), '01/03/19');
assert.strictEqual(format({ month: 'long' }), 'January');
assert.strictEqual(format({ year: 'numeric', month: 'long' }), 'January 2019');
assert.strictEqual(format({ weekday: 'short' }), 'Thu');
assert.strictEqual(format({ hour: 'numeric', minute: '2-digit' }), '3:04 PM');
assert.strictEqual(format({ hour: 'numeric', minute: '2-digit', second: '2-digit', hour12: false }), '15:04:05');
assert.strictEqual(format({ hour: '2-digit', minute: '2-digit' }, 'en-GB'), '15:04');
assert.strictEqual(format({ minute: '2-digit', second: '2-digit', fractionalSecondDigits: 3 }), '04:05.123');
assert.strictEqual(format({ hour: 'numeric', dayPeriod: 'long' }), '3 in the afternoon');
assert.strictEqual(format({ year: 'numeric', era: 'short' }), '2019 AD');
assert.strictEqual(format({ dateStyle: 'full' }), 'Thursday, January 3, 2019');
assert.strictEqual(format({ dateStyle: 'short', timeStyle: 'short' }), '1/3/19, 3:04 PM');
assert.strictEqual(format({ dateStyle: 'long', timeStyle: 'long' }), 'January 3, 2019 at 3:04:05 PM UTC');
assert.strictEqual(format({ dateStyle: 'medium', timeStyle: 'medium' }, 'en-GB'), '3 Jan 2019, 15:04:05');

const zoned = (timeZone, timeZoneName) => new Intl.DateTimeFormat('en-US', { timeZone, timeZoneName, hour: 'numeric', minute: '2-digit' }).format(date);
assert.strictEqual(zoned('America/Los_Angeles', 'short'), '7:04 AM PST');
assert.strictEqual(zoned('America/Los_Angeles', 'long'), '7:04 AM Pacific Standard Time');
assert.strictEqual(zoned('America/Los_Angeles', 'shortOffset'), '7:04 AM GMT-8');
assert.strictEqual(zoned('America/Los_Angeles', 'longOffset'), '7:04 AM GMT-08:00');
assert.strictEqual(zoned('America/Los_Angeles', 'shortGeneric'), '7:04 AM PT');
assert.strictEqual(zoned('America/Los_Angeles', 'longGeneric'), '7:04 AM Pacific Time');
assert.strictEqual(zoned('Asia/Tokyo', 'short'), '12:04 AM GMT+9');
assert.strictEqual(zoned('+05:30', 'short'), '8:34 PM GMT+5:30');
assert.strictEqual(new Intl.DateTimeFormat('en-US', { timeZone: 'Europe/Paris', dateStyle: 'short' }).format(new Date(Date.UTC(2024, 5, 30, 23, 0))), '7/1/24');

const parts = new Intl.DateTimeFormat('en-US', { timeZone: 'UTC', hour: 'numeric', minute: '2-digit' }).formatToParts(date);
assert.deepStrictEqual(parts.map(part => part.type), ['hour', 'literal', 'minute', 'literal', 'dayPeriod']);
assert.strictEqual(parts.map(part => part.value).join(''), '3:04 PM');

const range = new Intl.DateTimeFormat('en-US', { timeZone: 'UTC', year: 'numeric', month: 'short', day: 'numeric' });
const later = offset => new Date(date.getTime() + offset * 864e5);
assert.strictEqual(range.formatRange(date, date), 'Jan 3, 2019');
assert.strictEqual(range.formatRange(date, later(2)), 'Jan 3\u2009–\u20095, 2019');
assert.strictEqual(range.formatRange(date, later(60)), 'Jan 3\u2009–\u2009Mar 4, 2019');
assert.strictEqual(range.formatRange(date, later(400)), 'Jan 3, 2019\u2009–\u2009Feb 7, 2020');
assert.deepStrictEqual(
  range.formatRangeToParts(date, later(2)).map(part => `${part.type}:${part.source}`),
  ['month:shared', 'literal:shared', 'day:startRange', 'literal:shared', 'day:endRange', 'literal:shared', 'year:shared'],
);

assert.deepStrictEqual(new Intl.DateTimeFormat('en-US', { timeZone: 'UTC', hour: 'numeric' }).resolvedOptions(), {
  locale: 'en-US',
  calendar: 'gregory',
  numberingSystem: 'latn',
  timeZone: 'UTC',
  hourCycle: 'h12',
  hour12: true,
  hour: 'numeric',
});
assert.strictEqual(new Intl.DateTimeFormat('en-u-hc-h23', { hour: 'numeric' }).resolvedOptions().hourCycle, 'h23');
assert.strictEqual(new Intl.DateTimeFormat('en', { timeZone: 'america/new_york' }).resolvedOptions().timeZone, 'America/New_York');

assert.strictEqual(date.toLocaleDateString('en-US', { timeZone: 'UTC' }), '1/3/2019');
assert.strictEqual(date.toLocaleTimeString('en-US', { timeZone: 'UTC' }), '3:04:05 PM');
assert.strictEqual(date.toLocaleString('en-US', { timeZone: 'UTC' }), '1/3/2019, 3:04:05 PM');
assert.strictEqual(new Date(NaN).toLocaleString(), 'Invalid Date');

assert.throws(() => new Intl.DateTimeFormat('en', { timeZone: 'Mars/Olympus' }), RangeError);
assert.throws(() => new Intl.DateTimeFormat('en', { dateStyle: 'short', year: 'numeric' }), TypeError);
assert.throws(() => new Intl.DateTimeFormat('en').format(NaN), RangeError);
assert.throws(() => new Intl.DateTimeFormat('en').formatRange(date), TypeError);

process.env.TZ = 'America/New_York';
const local = (...parts) => new Date(Date.UTC(...parts)).toLocaleString();
assert.strictEqual(local(2026, 2, 8, 6, 59, 59), '3/8/2026, 1:59:59 AM');
assert.strictEqual(local(2026, 2, 8, 7, 0, 0), '3/8/2026, 3:00:00 AM');
assert.strictEqual(local(2026, 2, 20, 7, 0, 0), '3/20/2026, 3:00:00 AM');
assert.strictEqual(local(2026, 10, 1, 5, 59, 59), '11/1/2026, 1:59:59 AM');
assert.strictEqual(local(2026, 10, 1, 6, 0, 0), '11/1/2026, 1:00:00 AM');
assert.strictEqual(local(2026, 10, 20, 6, 0, 0), '11/20/2026, 1:00:00 AM');
assert.strictEqual(local(2026, 2, 8, 6, 59, 59), '3/8/2026, 1:59:59 AM');
assert.strictEqual(new Date(Date.UTC(2026, 6, 4, 16)).toLocaleDateString(), '7/4/2026');
assert.strictEqual(new Date(Date.UTC(2026, 6, 4, 16)).toLocaleTimeString(), '12:00:00 PM');
process.env.TZ = 'Asia/Tokyo';
assert.strictEqual(local(2026, 2, 8, 7, 0, 0), '3/8/2026, 4:00:00 PM');
assert.strictEqual(new Date(Date.UTC(2026, 6, 4, 16)).toLocaleDateString(), '7/5/2026');
assert.strictEqual(new Intl.DateTimeFormat().resolvedOptions().timeZone, 'Asia/Tokyo');

process.env.TZ = 'America/New_York';
const pinned = new Intl.DateTimeFormat('en-US', { hour: 'numeric', timeZoneName: 'short' });
const winterNoon = Date.UTC(2026, 0, 15, 12);
assert.strictEqual(pinned.format(winterNoon), '7 AM EST');
process.env.TZ = 'Asia/Tokyo';
assert.strictEqual(pinned.format(winterNoon), '7 AM EST');
assert.strictEqual(pinned.resolvedOptions().timeZone, 'America/New_York');

process.env.TZ = 'America/Boa_Vista';
const octoberNoon = day => new Date(Date.UTC(2000, 9, day, 12)).toLocaleTimeString('en-US');
assert.deepStrictEqual([octoberNoon(4), octoberNoon(16), octoberNoon(10)], ['8:00:00 AM', '8:00:00 AM', '9:00:00 AM']);

const DAY = 86400000, HOUR = 3600000;
const widened = (options, start, end, locale = 'en-US') => new Intl.DateTimeFormat(locale, { timeZone: 'UTC', ...options }).formatRange(start, end);
assert.strictEqual(widened({ hour: 'numeric', minute: 'numeric' }, 0, DAY), '1/1/1970, 12:00 AM\u2009–\u20091/2/1970, 12:00 AM');
assert.strictEqual(widened({ hour: 'numeric', minute: 'numeric' }, 0, DAY + HOUR), '1/1/1970, 12:00 AM\u2009–\u20091/2/1970, 1:00 AM');
assert.strictEqual(widened({ hour: 'numeric', minute: 'numeric' }, 0, DAY, 'en-GB'), '01/01/1970, 00:00\u2009–\u200902/01/1970, 00:00');
assert.strictEqual(widened({ hour: 'numeric', minute: 'numeric' }, 0, HOUR), '12:00\u2009–\u20091:00 AM');
assert.strictEqual(widened({ hour: 'numeric', minute: 'numeric' }, 0, 1000), '12:00 AM');
assert.strictEqual(widened({ day: 'numeric' }, 0, 40 * DAY), '1/1\u2009–\u20092/10');
assert.strictEqual(widened({ day: 'numeric' }, 0, 400 * DAY), '1/1/1970\u2009–\u20092/5/1971');
assert.strictEqual(widened({ month: 'numeric', day: 'numeric' }, 0, 400 * DAY), '1/1/1970\u2009–\u20092/5/1971');
assert.strictEqual(widened({ weekday: 'long' }, 0, 7 * DAY), 'Thursday\u2009–\u2009Thursday');
assert.strictEqual(widened({ month: 'long' }, 0, 400 * DAY), 'January\u2009–\u2009February');
delete process.env.TZ;

console.log('PASS Intl.DateTimeFormat');
