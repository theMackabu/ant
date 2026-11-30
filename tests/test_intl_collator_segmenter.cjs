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

const lazyWords = new Intl.Segmenter('en', { granularity: 'word' });
const wordsOf = text => [...lazyWords.segment(text)].map(part => [part.segment, part.index, part.isWordLike]);
assert.deepStrictEqual(wordsOf('e\u0301 x'), [['e\u0301', 0, true], [' ', 2, false], ['x', 3, true]]);
assert.deepStrictEqual(wordsOf('a_b _ 3.5'), [['a_b', 0, true], [' ', 3, false], ['_', 4, false], [' ', 5, false], ['3.5', 6, true]]);
assert.deepStrictEqual(wordsOf('x\ud800y'), [['x', 0, true], ['\ud800', 1, false], ['y', 2, true]]);
assert.deepStrictEqual(wordsOf('\u{1f469}\u200d\u{1f469} hi'), [['\u{1f469}\u200d\u{1f469}', 0, false], [' ', 5, false], ['hi', 6, true]]);
assert.deepStrictEqual(wordsOf(''), []);

const revisited = lazyWords.segment('hello brave new world');
const at = index => { const found = revisited.containing(index); return found && [found.segment, found.index]; };
assert.deepStrictEqual([0, 5, 6, 20, 12, 3, 16].map(at), [['hello', 0], [' ', 5], ['brave', 6], ['world', 16], ['new', 12], ['hello', 0], ['world', 16]]);
assert.deepStrictEqual([21, -1, 100, Infinity].map(at), [undefined, undefined, undefined, undefined]);
assert.deepStrictEqual(at(NaN), ['hello', 0]);

const first = revisited[Symbol.iterator](), second = revisited[Symbol.iterator]();
assert.strictEqual(first.next().value.segment, 'hello');
assert.strictEqual(first.next().value.segment, ' ');
assert.strictEqual(second.next().value.segment, 'hello');
assert.strictEqual(at(16)[0], 'world');
assert.strictEqual(first.next().value.segment, 'brave');

const lazySentences = [...new Intl.Segmenter('en', { granularity: 'sentence' }).segment('Hi there. How are you? Fine!')];
assert.deepStrictEqual(lazySentences.map(part => [part.segment, part.index]), [['Hi there. ', 0], ['How are you? ', 10], ['Fine!', 23]]);
const lazyClusters = [...new Intl.Segmenter('en').segment('a\u{1f469}\u200d\u{1f469}e\u0301\ud800')];
assert.deepStrictEqual(lazyClusters.map(part => [part.segment.length, part.index]), [[1, 0], [5, 1], [2, 6], [1, 8]]);

console.log('PASS Intl.Collator and Intl.Segmenter');
