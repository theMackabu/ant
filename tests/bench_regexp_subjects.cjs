const subjects = {
  ascii: 'the quick brown fox, jumps over 42 lazy dogs; user@example.com and 2026-12-01 again '.repeat(4),
  bmp: 'café naïve 日本語, résumé 42 über straße; да 2026-12-01 '.repeat(4),
  astral: 'files \u{1F4C1} and \u{1F600} faces, 42 \u{1F4C1}\u{1F4C1} items; ok 2026-12-01 '.repeat(4),
};

const cases = {
  'exec loop': (text) => {
    const words = /\S+/g;
    let count = 0;
    words.lastIndex = 0;
    while (words.exec(text)) count++;
    return count;
  },
  'match all': (text) => text.match(/[^\s,;]+/g).length,
  'replace template': (text) => text.replace(/a(.)/g, '$1a').length,
  'replace function': (text) => text.replace(/\d+/g, (digits) => digits.length).length,
  'split': (text) => text.split(/[^a-z]+/).length,
  'search': (text) => text.search(/2.26/),
  'test': (text) => (/q.i[^x]k|42 ./.test(text) ? 1 : 0),
  'fresh match': (text, round) => (text.slice(0, 24) + round + ' of list').match(/.(\d+)/).index,
};

let checksum = 0;
for (const [name, run] of Object.entries(cases)) {
  for (const [kind, text] of Object.entries(subjects)) {
    const start = performance.now();
    for (let round = 0; round < 1500; round++) checksum += run(text, round);
    console.log(`${name}, ${kind}: ${(performance.now() - start).toFixed(2)} ms`);
  }
}

const alternation = /(?:a|b)+c/;
const long = 'ab'.repeat(20000) + 'c';
let start = performance.now();
for (let round = 0; round < 20; round++) checksum += alternation.test(long) ? 1 : 0;
console.log(`long backtracking scan: ${(performance.now() - start).toFixed(2)} ms`);

start = performance.now();
for (let round = 0; round < 200000; round++) checksum += alternation.test('abc') ? 1 : 0;
console.log(`short scan after a long one: ${(performance.now() - start).toFixed(2)} ms`);
console.log(`checksum ${checksum}`);
