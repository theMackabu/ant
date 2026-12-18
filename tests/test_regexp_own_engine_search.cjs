const assert = require('node:assert');

const filler = 'привет мир как дела '.repeat(2000);
const text = filler + 'ЖжЖ конец σςΣ KkK 中文字 ǅ';

function all(re, subject = text) {
  const found = [];
  for (const match of subject.matchAll(re)) found.push([match.index, match[0]]);
  return found;
}

const at = filler.length;

assert.deepStrictEqual(all(/(?<w>жЖ)|(?<w>жЖz)/g), [[at + 1, 'жЖ']]);
assert.deepStrictEqual(all(/(?<w>жжж)(?<x>q)?|(?<w>жжжz)/g), []);
assert.deepStrictEqual(all(/(?<w>жжж)(?<x>q)?|(?<w>жжжz)/gi), [[at, 'ЖжЖ']]);
assert.deepStrictEqual(all(/(?<w>конец)|(?<w>конца)/g), [[at + 4, 'конец']]);
assert.deepStrictEqual(all(/(?<w>КОНЕЦ)|(?<w>КОНЦА)/gi), [[at + 4, 'конец']]);
assert.deepStrictEqual(all(/(?<=(Ж)ж)Ж/g), [[at + 2, 'Ж']]);

assert.deepStrictEqual(all(/(?<w>σσσ)|(?<w>zq)/gi), [[at + 10, 'σςΣ']]);
assert.deepStrictEqual(all(/(?<w>σσσ)|(?<w>zq)/giu), [[at + 10, 'σςΣ']]);
assert.deepStrictEqual(all(/(?<w>kkk)|(?<w>zq)/gi), [[at + 14, 'KkK']]);
assert.deepStrictEqual(all(/(?<w>k\u212Ak)|(?<w>zq)/giu), [[at + 14, 'KkK']]);
assert.deepStrictEqual(all(/(?<w>ǆ)|(?<w>zq)/gi), [[at + 22, 'ǅ']]);

assert.strictEqual(/(?<w>[а-я ]+)(?<x>q)?|(?<w>zq)/.exec(text)[0], filler);
assert.strictEqual(/(?<w>[а-я ]+)(?<x>q)?|(?<w>zq)/i.exec(text)[0], filler + 'ЖжЖ конец ');
assert.strictEqual(/(?<w>[^а-я ]+)|(?<w>zq)/.exec(text)[0], 'Ж');
assert.strictEqual(/(?<w>[^а-я ]+)|(?<w>zq)/i.exec(text)[0], 'σςΣ');
assert.strictEqual(/(?<w>[一-龥]+)|(?<w>zq)/.exec(text)[0], '中文字');
assert.strictEqual(/(?<w>[\u0100-\uffff]{3,})(?<x>q)?|(?<w>zq)/.exec('ab éé привет')[0], 'привет');
assert.strictEqual(/(?<w>[a-\u00ff]+)|(?<w>zq)/.exec('AB déjà Ж')[0], 'déjà');
assert.strictEqual(/(?<w>[\u07f0-\u0810]+)|(?<w>zq)/.exec('a\u07ef\u07f0\u07ff\u0800\u0810\u0811')[0], '\u07f0\u07ff\u0800\u0810');

const repeated = new RegExp('(?<w>' + '[\\p{L}--[a-c]]'.repeat(400) + ')|(?<w>zq)', 'iv');
assert.strictEqual(repeated.exec('abc' + 'Dж'.repeat(200) + 'x')[0].length, 400);
assert.strictEqual(repeated.test('abc'.repeat(200)), false);

console.log('regexp own engine search test passed');
