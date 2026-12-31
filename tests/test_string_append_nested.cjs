const assert = require('node:assert');

const L = 'x'.repeat(300);
const cases = {
  'yb': () => { let s = L; s += 'y'; s += (s += 'a', 'b'); return s; },
  'y b': () => { let s = L; s += 'y'; s = s + (s += 'a', ' b'); return s; },
  'yc': () => { let s = L; s += 'y'; s += (s += 'a', s += 'b', 'c'); return s; },
  'y?': () => { let s = L; s += 'y'; s += s ? (s += 'a', '?') : ''; return s; },
  'ypq': () => { let s = L; s += 'y'; for (const part of ['p', 'q']) s += (s += part, part); return s; },
  'yundefined': () => { let s = L; s += 'y'; s += void (s += 'a'); return s; },
  'ystring': () => { let s = L; s += 'y'; s += typeof (s += 'a'); return s; },
  'y2': () => { let s = L; s += 'y'; s += [s += 'a', 'b'].length; return s; },
  'yd': () => { let s = L; s += 'y'; const take = () => 'd'; s += take(s += 'a'); return s; },
  'ye': () => { let s = L; s += 'y'; const change = () => { s += 'a'; return 'e'; }; s += change(); return s; },
  'yf': () => { let s = L; s += 'y'; s += { toString() { s += 'a'; return 'f'; } }; return s; },
  'yg': () => { let s = L; s += 'y'; const part = { toString() { s += 'a'; return 'g'; } }; s += part; return s; },
  'yhi': () => { let s = L; s += 'y'; const part = { toString() { s += 'a'; return 'h'; } }; s += part + 'i'; return s; },
  'y-1': () => { let s = L; s += 'y'; const part = { valueOf() { s += 'a'; return 1; } }; s += -part; return s; },
  'yj': () => ((s) => { s += 'y'; s += (s += 'a', 'j'); return s; })(L),
  'yk': () => { let s = L; s += 'y'; s += (s = 'a', 'k'); return s; },
};
for (const [end, run] of Object.entries(cases)) for (let i = 0; i < 400; i++) assert.strictEqual(run(), L + end);

const both = () => { let s = L; s += 'y'; s += 'q' + (s += 'a'); return s; };
const template = () => { let s = L; s += 'y'; s += `${s += 'a'}b`; return s; };
const alias = () => { let s = L; s += 'y'; const before = s; s += (s += 'a', before); return [s, before]; };
for (let i = 0; i < 400; i++) {
  assert.strictEqual(both(), `${L}yq${L}ya`);
  assert.strictEqual(template(), `${L}y${L}yab`);
  assert.deepStrictEqual(alias(), [`${L}y${L}y`, `${L}y`]);
}

console.log('ok');
