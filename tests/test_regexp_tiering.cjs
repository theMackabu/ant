const assert = require('node:assert');

const out = [];
const text = ('héllo wörld ' + 'αβγ δ 123 ').repeat(400);
const re = /\p{L}+/gu; let n = 0, last;
for (let round = 0; round < 6; round++) { re.lastIndex = 0; let m; while ((m = re.exec(text))) { n++; last = m[0] + m.index; } }
out.push(n, last);
out.push(text.replace(/(\p{Lu}|\p{Ll})(\p{L}*)/gu, (a, b, c) => b.toUpperCase() + c).slice(0, 40));
const outer = /\p{L}+/gu;
out.push(text.slice(0, 3000).replace(outer, w => w.replace(/\p{L}/gu, c => (outer.test('zz' + c) ? c : '?')).length).slice(0, 30));
const it = text.matchAll(/(?<w>\p{L}+)\s/gu); let k = 0; for (const m of it) { if (k++ % 7 === 0) /\p{L}+\s/u.exec(text); if (k > 3000) break; } out.push(k);
out.push(text.split(/\p{N}+/u).length, text.search(/\p{Nd}{3}/u), /^\p{L}+$/u.test('x'.repeat(50000)), /\p{L}+(?=\d)/u.exec('abc ' + 'é'.repeat(40000) + '1').index);
const y = /\p{L}/uy; y.lastIndex = 1; out.push(y.test('1a'), y.lastIndex, /[\p{L}--[a-z]]+/v.exec('abcÉÈx')[0], /\P{L}+/iu.exec('ab 12 cd')[0]);
assert.deepStrictEqual(out, [9600,"δ8794","Héllo Wörld Αβγ Δ 123 Héllo Wörld Αβγ Δ ","5 5 3 1 123 5 5 3 1 123 5 5 3 ",1600,401,18,true,4,true,2,"ÉÈ"," 12 "]);
console.log('regexp engine tiering ok');
