const assert = require('node:assert');

const collator = new Intl.Collator('en');
assert.deepStrictEqual(['z', 'ä', 'a', 'Z', 'é', 'e'].sort(collator.compare), ['a', 'ä', 'e', 'é', 'z', 'Z']);
assert.deepStrictEqual(['a10', 'a2', 'a1'].sort(new Intl.Collator('en', { numeric: true }).compare), ['a1', 'a2', 'a10']);
assert.strictEqual(new Intl.Collator('en', { sensitivity: 'base' }).compare('a', 'Á'), 0);
assert.strictEqual(new Intl.Collator('en', { sensitivity: 'accent' }).compare('a', 'A'), 0);
assert.notStrictEqual(new Intl.Collator('en', { sensitivity: 'accent' }).compare('a', 'á'), 0);
assert.strictEqual(new Intl.Collator('en', { ignorePunctuation: true }).compare('a-b', 'ab'), 0);
assert.strictEqual(new Intl.Collator('en', { caseFirst: 'upper' }).compare('A', 'a'), -1);
assert.strictEqual(collator.compare('Å', 'Å'), 0);
assert.deepStrictEqual(collator.resolvedOptions(), {
  locale: 'en',
  usage: 'sort',
  sensitivity: 'variant',
  ignorePunctuation: false,
  collation: 'default',
  numeric: false,
  caseFirst: 'false',
});
assert.strictEqual(new Intl.Collator('en-u-kn').resolvedOptions().numeric, true);
assert.ok(Intl.Collator('en') instanceof Intl.Collator);

assert.strictEqual('a'.localeCompare('B'), -1);
assert.strictEqual('a'.localeCompare('a'), 0);
assert.strictEqual('ä'.localeCompare('z'), -1);
assert.strictEqual('a2'.localeCompare('a10', 'en', { numeric: true }), -1);
assert.strictEqual('résumé'.localeCompare('resume', 'en', { sensitivity: 'base' }), 0);

const words = [...new Intl.Segmenter('en', { granularity: 'word' }).segment('Hello, world! 👨‍👩‍👧')];
assert.deepStrictEqual(words.map(part => [part.segment, part.index, part.isWordLike]), [
  ['Hello', 0, true],
  [',', 5, false],
  [' ', 6, false],
  ['world', 7, true],
  ['!', 12, false],
  [' ', 13, false],
  ['👨‍👩‍👧', 14, false],
]);
const graphemes = [...new Intl.Segmenter().segment('éa👨‍👩‍👧')];
assert.deepStrictEqual(graphemes.map(part => part.segment.length), [2, 1, 8]);
assert.strictEqual('isWordLike' in graphemes[0], false);

const sentences = new Intl.Segmenter('en', { granularity: 'sentence' }).segment('Hi there. How are you?');
assert.deepStrictEqual([...sentences].map(part => part.segment), ['Hi there. ', 'How are you?']);
assert.strictEqual(sentences.containing(12).segment, 'How are you?');
assert.strictEqual(sentences.containing(12).index, 10);
assert.strictEqual(sentences.containing(100), undefined);
assert.strictEqual(sentences.containing(-1), undefined);
assert.strictEqual(new Intl.Segmenter().segment('\ud800').containing(0).segment, '\ud800');

const iterator = sentences[Symbol.iterator]();
assert.strictEqual(Object.prototype.toString.call(iterator), '[object Segmenter String Iterator]');
assert.strictEqual(iterator[Symbol.iterator](), iterator);
assert.deepStrictEqual(new Intl.Segmenter('en', { granularity: 'word' }).resolvedOptions(), { locale: 'en', granularity: 'word' });
assert.throws(() => Intl.Segmenter('en'), TypeError);
assert.throws(() => new Intl.Segmenter('en', { granularity: 'line' }), RangeError);

console.log('PASS Intl.Collator and Intl.Segmenter');
