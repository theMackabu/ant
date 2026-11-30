const assert = require('node:assert');

const constructors = [
  Intl.Collator, Intl.DateTimeFormat, Intl.DisplayNames, Intl.DurationFormat, Intl.ListFormat, Intl.NumberFormat,
  Intl.PluralRules, Intl.RelativeTimeFormat, Intl.Segmenter,
];
for (const Constructor of constructors) {
  const options = Constructor === Intl.DisplayNames ? { type: 'region' } : undefined;
  const resolve = locales => new Constructor(locales, options).resolvedOptions().locale;
  assert.strictEqual(resolve('de-DE'), 'en-US', Constructor.name);
  assert.strictEqual(resolve(['ja', 'en-GB']), 'en-GB', Constructor.name);
  assert.strictEqual(resolve('en'), 'en', Constructor.name);
  assert.strictEqual(resolve(), 'en-US', Constructor.name);
  assert.deepStrictEqual(Constructor.supportedLocalesOf(['de', 'en-AU', 'fr-CA', 'en']), ['en-AU', 'en'], Constructor.name);
}

assert.strictEqual(new Intl.NumberFormat('de-DE').format(1234.5), '1,234.5');
assert.strictEqual(new Intl.DateTimeFormat('fr', { timeZone: 'UTC' }).format(0), '1/1/1970');
assert.strictEqual(new Intl.ListFormat('es').format(['a', 'b']), 'a and b');
assert.deepStrictEqual(Intl.getCanonicalLocales(['DE-de', 'ja-jp']), ['de-DE', 'ja-JP']);
assert.strictEqual(new Intl.Locale('de-DE').maximize().toString(), 'de-Latn-DE');
assert.deepStrictEqual(Intl.supportedValuesOf('calendar'), ['gregory', 'iso8601']);
assert.strictEqual(new Intl.DateTimeFormat('en-u-ca-hebrew').resolvedOptions().calendar, 'gregory');

console.log('PASS Intl English-only resolution');
