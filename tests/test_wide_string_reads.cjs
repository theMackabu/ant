const assert = require('node:assert');

const units = (text) => {
  const out = [];
  for (const part of text) {
    const cp = part.codePointAt(0);
    if (cp > 0xffff) out.push(0xd800 + ((cp - 0x10000) >> 10), 0xdc00 + ((cp - 0x10000) & 0x3ff));
    else out.push(cp);
  }
  return out;
};

const forward = (text) => {
  const out = [];
  for (let i = 0; i < text.length; i++) out.push(text.charCodeAt(i));
  return out;
};

const backward = (text) => {
  const out = [];
  for (let i = text.length - 1; i >= 0; i--) out.push(text.charCodeAt(i));
  return out.reverse();
};

const strided = (text, step) => {
  const out = [];
  for (let i = 0; i < text.length; i += step) out.push(text.charCodeAt(i));
  return out;
};

const commonPrefix = (a, b) => {
  let i = 0;
  while (i < a.length && a.charCodeAt(i) === b.charCodeAt(i)) i++;
  return i;
};

const lengths = (texts) => {
  let sum = 0;
  for (let round = 0; round < 3; round++)
    for (let i = 0; i < texts.length; i++) sum += texts[i].length;
  return sum;
};

const outside = (text) => {
  let missing = 0;
  for (let i = -2; i < text.length + 3; i++) if (Number.isNaN(text.charCodeAt(i))) missing++;
  return missing;
};

const grow = (piece, count) => {
  let text = '', seen = 0;
  for (let i = 0; i < count; i++) {
    text += piece;
    seen += text.length + text.charCodeAt(text.length - 1);
  }
  return seen;
};

const texts = [
  'über', '漢字', '😀', 'a😀b', 'größer als über '.repeat(6), '漢字かな交じり文'.repeat(40),
  '😀'.repeat(700), 'x'.repeat(1023) + 'ü' + '😀'.repeat(3), 'ß'.repeat(1024) + 'end', 'abc'.repeat(900) + '漢',
];

for (let round = 0; round < 400; round++) {
  const text = texts[round % texts.length] + (round % 3 ? round : '');
  const expected = units(text);
  assert.strictEqual(text.length, expected.length);
  assert.deepStrictEqual(forward(text), expected);
  assert.deepStrictEqual(backward(text), expected);
  for (const step of [2, 3, 7]) assert.deepStrictEqual(strided(text, step), expected.filter((_, i) => i % step === 0));
  assert.strictEqual(outside(text), 5);
}

for (let round = 0; round < 2000; round++) {
  const head = 'ä'.repeat(round % 50) + '漢😀';
  assert.strictEqual(commonPrefix(head + 'x' + round, head + 'y' + round), (round % 50) + 3);
  assert.strictEqual(commonPrefix(head + round, head + round), (head + round).length);
}

const mixed = ['ä', 'bc', '漢' + 'def', '😀', 'plain ' + texts.length];
for (let round = 0; round < 2000; round++) assert.strictEqual(lengths(mixed), 3 * (1 + 2 + 4 + 2 + 8));

for (let round = 0; round < 50; round++) {
  let ascii = 0, wide = 0;
  for (let i = 1; i <= 300; i++) ascii += 2 * i + 98, wide += 2 * i + 0xfc;
  assert.strictEqual(grow('ab', 300), ascii);
  assert.strictEqual(grow('aü', 300), wide);
}

for (let round = 0; round < 30; round++) {
  const kept = [];
  for (let i = 0; i < 400; i++) kept.push(String.fromCharCode(0x100 + i) + 'ü'.repeat(20) + i);
  for (let i = 0; i < kept.length; i++) assert.strictEqual(forward(kept[i])[0], 0x100 + i);
}

const lone = 'a\ud83dü' + '\ude00z';
for (let round = 0; round < 2000; round++) assert.deepStrictEqual(forward(lone), [97, 0xd83d, 0xfc, 0xde00, 122]);

console.log('ok');
