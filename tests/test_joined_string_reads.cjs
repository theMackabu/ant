const { spawnSync } = require('node:child_process');
const assert = require('node:assert');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');

const collect = typeof Ant !== 'undefined' && typeof Ant.gc === 'function' ? () => Ant.gc() : () => {};
const parts = {
  ascii: ['the first half of the text, ', 'and the second half of it'],
  latin: ['caf\u00e9 cr\u00e8me br\u00fbl\u00e9e, ', 'na\u00efve fa\u00e7ade text'],
  wide: ['\u4e2d\u6587\u5b57\u7b26 and more, ', '\u65e5\u672c\u8a9e text here too'],
  pairs: ['smile \ud83d\ude00 and ', '\ud83d\ude80 rocket \ud83c\udf0d end'],
  split: ['half of a pair \ud83d', '\ude00 joined in the middle'],
  mixed: ['plain ascii on the left, ', 'and \u20ac on the right'],
};
const padding = 'short strings are copied when they are joined, so this has to be long. '.repeat(3);
for (const pair of Object.values(parts)) {
  pair[0] = padding + pair[0];
  pair[1] += padding;
}
const units = (text) => Array.from({ length: text.length }, (_, i) => text.charCodeAt(i));
const expected = {};
for (const [name, [left, right]] of Object.entries(parts)) expected[name] = [...units(left), ...units(right)];

function sum(list, from, to) {
  let t = 0;
  for (let i = from; i < to; i++) t = (t * 31 + (i >= 0 && i < list.length ? list[i] : 7)) % 1000003;
  return t;
}

function readAll(s) {
  let t = 0;
  for (let i = 0; i < s.length; i++) t = (t * 31 + s.charCodeAt(i)) % 1000003;
  return t;
}

function readAround(s, from, to) {
  let t = 0;
  for (let i = from; i < to; i++) {
    const unit = s.charCodeAt(i);
    t = (t * 31 + (unit === unit ? unit : 7)) % 1000003;
  }
  return t;
}

function readPastTheEnd(s, before, after) {
  let t = 0;
  for (let i = -before; i < s.length + after; i++) {
    const unit = s.charCodeAt(i);
    t = (t * 31 + (unit === unit ? unit : 7)) % 1000003;
  }
  return t;
}

function readSeveralTimes(left, right) {
  const s = left + right;
  let t = 0;
  for (let r = 0; r < 4; r++) for (let i = 0; i < s.length; i++) t = (t * 31 + s.charCodeAt(i)) % 1000003;
  return t;
}

function readRejoined(left, right, n) {
  let s = left + right, t = 0;
  for (let i = 0; i < n; i++) {
    if (i % 7 === 3) s = i % 2 ? right + left : left + right;
    t = (t * 31 + s.charCodeAt(i % s.length)) % 1000003;
  }
  return t;
}

function expectRejoined(left, right, n) {
  const forward = [...units(left), ...units(right)], backward = [...units(right), ...units(left)];
  let list = forward, t = 0;
  for (let i = 0; i < n; i++) {
    if (i % 7 === 3) list = i % 2 ? backward : forward;
    t = (t * 31 + list[i % list.length]) % 1000003;
  }
  return t;
}

function readWhileCollecting(s) {
  let t = 0, junk = [];
  for (let i = 0; i < s.length; i++) {
    t = (t * 31 + s.charCodeAt(i)) % 1000003;
    if (i % 16 === 0) {
      for (let k = 0; k < 20; k++) junk.push('junk ' + k + i);
      junk = [];
      collect();
    }
  }
  return t;
}

function readAfterAppend(n) {
  let s = 'start', t = 0;
  for (let i = 0; i < n; i++) {
    s += i % 3 ? 'ab' : '\u00e9';
    t = (t * 31 + s.charCodeAt(s.length - 1)) % 1000003;
  }
  return t;
}

function readAny(value, i) {
  return value.charCodeAt(i);
}

for (let round = 0; round < 60; round++) {
  for (const [name, [left, right]] of Object.entries(parts)) {
    const list = expected[name], whole = sum(list, 0, list.length);
    assert.strictEqual(readAll(left + right), whole, name);
    assert.strictEqual(readAround(left + right, -3, list.length + 5), sum(list, -3, list.length + 5), `${name}, outside`);
    assert.strictEqual(readPastTheEnd(left + right, 3, 40), sum(list, -3, list.length + 40), `${name}, past the end`);
    assert.strictEqual(readRejoined(left, right, 300), expectRejoined(left, right, 300), `${name}, joined again`);
    let repeated = 0;
    for (let r = 0; r < 4; r++) for (const unit of list) repeated = (repeated * 31 + unit) % 1000003;
    assert.strictEqual(readSeveralTimes(left, right), repeated, `${name}, several times`);
    if (round % 10 === 0) assert.strictEqual(readWhileCollecting(left + right), whole, `${name}, collecting`);
  }
  let last = 0;
  for (let i = 0; i < 60; i++) last = (last * 31 + (i % 3 ? 98 : 233)) % 1000003;
  assert.strictEqual(readAfterAppend(60), last);
  assert.strictEqual(readAny(parts.ascii[0] + round, 0), 115);
  assert.ok(Number.isNaN(readAny(parts.ascii[0] + round, 1000)));
  assert.strictEqual(readAny({ charCodeAt: (i) => i + 1 }, 4), 5);
}
assert.throws(() => readAny(undefined, 0), TypeError);
assert.strictEqual(readAll('a'.repeat(50000) + 'b'.repeat(50000)), readAll(('a'.repeat(50000) + 'b'.repeat(50000)).split('').join('')));

const speed = (make) => `function make(n) { return ${make}; }
function sum(s) { let t = 0; for (let i = 0; i < s.length; i++) t += s.charCodeAt(i); return t; }
function run(n) { let t = 0; const s = make(n); for (let r = 0; r < 100; r++) t = (t + sum(s)) & 1048575; return t; }
let total = 0; for (let n = 0; n < 150; n++) total = (total + run(n)) & 1048575; console.log(total);`;

const ticks = (next) => `const s = 'abcdef0123456789'.repeat(128); let total = 0, n = 0;
function tick() { let t = 0; for (let i = 0; i < s.length; i++) t += s.charCodeAt(i); total = (total + t) & 1048575; if (++n === 3000) console.log(total); ${next} }
`;

function instructions(dir, name, source) {
  const file = path.join(dir, `${name}.mjs`);
  fs.writeFileSync(file, source);
  const { status, stderr } = spawnSync('/usr/bin/time', ['-l', process.execPath, file], { encoding: 'utf8' });
  const found = status === 0 && /(\d+)\s+instructions retired/.exec(stderr);
  return found ? Number(found[1]) : 0;
}

if (process.platform === 'darwin') {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'ant-joined-strings-'));
  try {
    const start = instructions(dir, 'start', 'console.log(1);');
    const flat = instructions(dir, 'flat', speed(`'abcdef0123456789'.repeat(16) + ''`)) - start;
    const joined = instructions(dir, 'joined', speed(`'abcdef0123456789'.repeat(8) + String(n).padStart(128, '7')`)) - start;
    const called = instructions(dir, 'called', `${ticks('')}for (let i = 0; i < 3000; i++) tick();`) - start;
    const timed = instructions(dir, 'timed', `${ticks('else setTimeout(tick);')}tick();`) - start;
    if (start && flat > 0) {
      assert.ok(joined < flat * 3, `reading joined strings takes ${(joined / flat).toFixed(1)} times as many instructions as reading ordinary ones`);
      assert.ok(timed < called * 2.5, `reading strings from a timer takes ${(timed / called).toFixed(1)} times as many instructions as reading them from the main program`);
    }
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
}
console.log('ok');
