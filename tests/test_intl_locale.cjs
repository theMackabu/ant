const assert = require('node:assert');

const locale = new Intl.Locale('EN-latn-us', { calendar: 'gregory', hourCycle: 'h23', numeric: true });
assert.strictEqual(locale.toString(), 'en-Latn-US-u-ca-gregory-hc-h23-kn');
assert.strictEqual(String(locale), locale.toString());
assert.strictEqual(locale.baseName, 'en-Latn-US');
assert.strictEqual(locale.language, 'en');
assert.strictEqual(locale.script, 'Latn');
assert.strictEqual(locale.region, 'US');
assert.strictEqual(locale.calendar, 'gregory');
assert.strictEqual(locale.hourCycle, 'h23');
assert.strictEqual(locale.numeric, true);
assert.strictEqual(locale.collation, undefined);
assert.strictEqual(new Intl.Locale('en').numeric, false);

assert.strictEqual(new Intl.Locale('zh').maximize().toString(), 'zh-Hans-CN');
assert.strictEqual(new Intl.Locale('en-Latn-US').minimize().toString(), 'en');
assert.strictEqual(new Intl.Locale('sr-Cyrl-RS').minimize().toString(), 'sr');
assert.strictEqual(new Intl.Locale('und').maximize().toString(), 'en-Latn-US');
assert.strictEqual(new Intl.Locale('iw').toString(), 'he');
assert.strictEqual(new Intl.Locale('en', { language: 'fr', region: 'CA' }).toString(), 'fr-CA');
assert.strictEqual(new Intl.Locale('en-u-ca-islamicc').calendar, 'islamic-civil');
assert.strictEqual(new Intl.Locale(new Intl.Locale('de-AT')).toString(), 'de-AT');
assert.deepStrictEqual(Intl.getCanonicalLocales(new Intl.Locale('en-us')), ['en-US']);

assert.deepStrictEqual(new Intl.Locale('en-US').getWeekInfo().weekend, [6, 7]);
assert.strictEqual(new Intl.Locale('en-US').getWeekInfo().firstDay, 7);
assert.strictEqual(new Intl.Locale('en-GB').getWeekInfo().firstDay, 1);
assert.strictEqual(new Intl.Locale('he').getTextInfo().direction, 'rtl');
assert.strictEqual(new Intl.Locale('en').getTextInfo().direction, 'ltr');
assert.deepStrictEqual(new Intl.Locale('en-US').getHourCycles(), ['h12']);
assert.deepStrictEqual(new Intl.Locale('en-GB').getHourCycles(), ['h23']);
assert.deepStrictEqual(new Intl.Locale('en').getNumberingSystems(), ['latn']);
assert.deepStrictEqual(new Intl.Locale('en-u-nu-arab').getNumberingSystems(), ['arab']);
assert.strictEqual(Object.prototype.toString.call(locale), '[object Intl.Locale]');

assert.throws(() => Intl.Locale('en'), TypeError);
assert.throws(() => new Intl.Locale(), TypeError);
assert.throws(() => new Intl.Locale('en_US'), RangeError);
assert.throws(() => new Intl.Locale('en', { hourCycle: 'h25' }), RangeError);
assert.throws(() => new Intl.Locale('en', { region: 'USA' }), RangeError);

assert.ok(Intl.supportedValuesOf('currency').includes('USD'));
assert.ok(Intl.supportedValuesOf('timeZone').includes('America/New_York'));
assert.ok(Intl.supportedValuesOf('unit').includes('kilometer'));
assert.ok(Intl.supportedValuesOf('numberingSystem').includes('latn'));
assert.ok(Intl.supportedValuesOf('calendar').includes('gregory'));
assert.throws(() => Intl.supportedValuesOf('planet'), RangeError);

assert.strictEqual('I'.toLocaleLowerCase('tr'), 'ı');
assert.strictEqual('i'.toLocaleUpperCase('tr'), 'İ');
assert.strictEqual('I'.toLocaleLowerCase('en'), 'i');
assert.throws(() => 'a'.toLocaleUpperCase('en_US'), RangeError);

assert.deepStrictEqual(new Intl.Locale('en-GB').getTimeZones(), ['Europe/London']);
assert.deepStrictEqual(new Intl.Locale('en-NZ').getTimeZones(), ['Pacific/Auckland', 'Pacific/Chatham']);
assert.strictEqual(new Intl.Locale('en').getTimeZones(), undefined);

console.log('PASS Intl.Locale');
