const assert = require('node:assert');

const high = '\ud83d';
const low = '\udcc1';
const pair = high + low;
const text = 'a' + pair + 'b';

assert.strictEqual('😀'.replace(/(?:)/g, '-'), '-\ud83d-\ude00-');
assert.deepStrictEqual('a😀b'.split(/(?:)/), ['a', '\ud83d', '\ude00', 'b']);
assert.deepStrictEqual([...'😀'.matchAll(/(?:)/g)].map((m) => m.index), [0, 1, 2]);
assert.strictEqual('😀'.replace(/(?:)/gu, '-'), '-😀-');
assert.deepStrictEqual('a😀b'.split(/(?:)/u), ['a', '😀', 'b']);
assert.strictEqual(('a' + pair).replace(/x*/g, '-'), '-a-' + high + '-' + low + '-');
assert.strictEqual(text.replace(/\B/g, '|'), 'a' + high + '|' + low + 'b');

assert.strictEqual(text.replace(/\S/g, ' ').length, 4);
assert.deepStrictEqual(text.match(/./g), ['a', high, low, 'b']);
assert.deepStrictEqual(text.match(/./gu), ['a', pair, 'b']);
assert.deepStrictEqual(text.match(/./gv), ['a', pair, 'b']);
assert.strictEqual(/^.$/.test(pair), false);
assert.strictEqual(/^..$/.test(pair), true);
assert.strictEqual(/^.$/u.test(pair), true);
assert.strictEqual(/^\D{2}$/.test(pair), true);
assert.deepStrictEqual(pair.match(/\W/g), [high, low]);
assert.deepStrictEqual(/[^a]/.exec(pair)[0], high);
assert.deepStrictEqual(/./s.exec(pair)[0], high);
assert.strictEqual(text.replace(/[\s\S]/g, '.'), '....');
assert.strictEqual(text.replace(/[\0-￿]/g, '.'), '....');

assert.strictEqual(/\ud83d/.test(pair), true);
assert.strictEqual(/\udcc1/.test(pair), true);
assert.strictEqual(/\ud83d/u.test(pair), false);
assert.strictEqual(/\ud83d/.test(high), true);
assert.strictEqual(/\ud83d/u.test(high), true);
assert.strictEqual(new RegExp(high).test(high), true);
assert.strictEqual(new RegExp('[' + high + ']').test(pair), true);
assert.strictEqual(/📁/.exec(text)[0], pair);
assert.strictEqual(/📁/u.exec(text)[0], pair);
assert.strictEqual(/[📁]/u.exec(text)[0], pair);
assert.strictEqual(/[📁]/.exec(pair)[0], high);
assert.strictEqual(/[📁]/u.exec(pair)[0], pair);
assert.strictEqual(/📁/.exec(text)[0], pair);
assert.strictEqual(/📁+/.exec(pair + low + low)[0], pair + low + low);
assert.strictEqual(/^📁{2}$/.test(pair + low), true);
assert.deepStrictEqual('a📁b😀'.match(/📁|😀/g), ['📁', '😀']);
assert.strictEqual(/𐐀/i.test('𐐨'), false);
assert.strictEqual(/𐐀/iu.test('𐐨'), true);
assert.strictEqual(/(.)\1/.test(pair + pair), false);
assert.strictEqual(/(..)\1/.test(pair + pair), true);
assert.strictEqual(/(?<=\ud83d)./.exec(pair).index, 1);
assert.throws(() => new RegExp('[😀-😎]'), SyntaxError);
assert.strictEqual(/[😀-😎]/u.test('😃'), true);

assert.strictEqual(/\u{1F4C1}/.test('u{1F4C1}'), true);
assert.strictEqual(/\u{1F4C1}/u.test(pair), true);
assert.strictEqual(/^\u{2}$/.test('uu'), true);
assert.strictEqual(/\p{L}/.test('p{L}'), true);
assert.strictEqual(/\P{L}/.test('a'), false);
assert.strictEqual(/\p{L}/u.test('a'), true);

const global = /./g;
global.exec(pair);
assert.strictEqual(global.lastIndex, 1);
global.lastIndex = 1;
const fromLow = global.exec(pair);
assert.deepStrictEqual([fromLow[0], fromLow.index, global.lastIndex], [low, 1, 2]);

const sticky = /./y;
sticky.lastIndex = 1;
assert.strictEqual(sticky.exec(pair)[0], low);
assert.strictEqual(sticky.lastIndex, 2);
const stickyUnicode = /./yu;
stickyUnicode.lastIndex = 1;
const whole = stickyUnicode.exec(pair);
assert.deepStrictEqual([whole[0], whole.index, stickyUnicode.lastIndex], [pair, 0, 2]);
const stickyAfter = /b/y;
stickyAfter.lastIndex = 2;
assert.strictEqual(stickyAfter.test(text), false);
const counter = /\udcc1/g;
let hits = 0;
while (counter.test(pair + pair + pair)) hits++;
assert.strictEqual(hits, 3);

const found = text.match(/\udcc1b/);
assert.deepStrictEqual([found[0], found.index, found.input], [low + 'b', 2, text]);
assert.deepStrictEqual([...text.matchAll(/./g)].map((m) => [m[0], m.index]), [['a', 0], [high, 1], [low, 2], ['b', 3]]);
assert.strictEqual(text.search(/\udcc1/), 2);
assert.strictEqual(text.search(/b/), 3);
assert.strictEqual(('x'.repeat(200) + pair).search(/\udcc1/), 201);
assert.strictEqual(('x'.repeat(200) + pair).search(/📁/), 200);
assert.deepStrictEqual(/(\udcc1)(b)/d.exec(text).indices.map((range) => [...range]), [[2, 4], [2, 3], [3, 4]]);
assert.deepStrictEqual({ .../(?<h>\ud83d)(?<l>.)/.exec(pair).groups }, { h: high, l: low });

assert.strictEqual(text.replace(/\udcc1/, "[$`|$&|$']"), 'a' + high + '[a' + high + '|' + low + '|b]b');
assert.strictEqual(text.replace(/(\ud83d)(.)/, '$2$1'), 'a' + low + high + 'b');
assert.strictEqual(text.replace(/(?<h>\ud83d)/, '[$<h>]'), 'a[' + high + ']' + low + 'b');
assert.strictEqual(text.replace(/./g, (m, i, s) => `${m.length}@${i}:${s === text};`), '1@0:true;1@1:true;1@2:true;1@3:true;');
assert.strictEqual(text.replaceAll(/[^]/g, (m) => m.charCodeAt(0).toString(16) + ','), '61,d83d,dcc1,62,');
assert.strictEqual(high.replace(/$/, low), pair);
assert.strictEqual(('x' + pair).replace(/\udcc1/, '\udcc2'), 'x\u{1F4C2}');
assert.strictEqual(text.replace(/b/g, 'X'), 'a' + pair + 'X');

assert.deepStrictEqual(text.split(/\udcc1/), ['a' + high, 'b']);
assert.deepStrictEqual(text.split(/(\ud83d)/), ['a', high, low + 'b']);
assert.deepStrictEqual((text + pair).split(/\ud83d/, 2), ['a', low + 'b']);
assert.deepStrictEqual(pair.split(/📁/), ['', '']);

/\udcc1/.exec(text);
assert.deepStrictEqual(
  [RegExp.input, RegExp.lastMatch, RegExp.leftContext, RegExp.rightContext],
  [text, low, 'a' + high, 'b']);
/(\ud83d)(.)/.exec(text);
assert.deepStrictEqual([RegExp.$1, RegExp.$2, RegExp.lastParen], [high, low, low]);

class Sub extends RegExp {
  exec(subject) { return super.exec(subject); }
}
assert.strictEqual(text.replace(new Sub('.', 'g'), '-'), '----');
assert.strictEqual(text.replace(new Sub('\\udcc1'), "[$`|$&|$']"), 'a' + high + '[a' + high + '|' + low + '|b]b');
assert.strictEqual(text.replace(new Sub('📁', 'u'), "[$`|$']"), 'a[a|b]b');
assert.strictEqual(text.replace(new Sub('.', 'gu'), '-'), '---');
assert.deepStrictEqual(text.split(new Sub('')), ['a', high, low, 'b']);
assert.deepStrictEqual(text.split(new Sub('', 'u')), ['a', pair, 'b']);
assert.deepStrictEqual(text.split(new Sub('\\udcc1')), ['a' + high, 'b']);
assert.deepStrictEqual(text.match(new Sub('.', 'g')), ['a', high, low, 'b']);
assert.deepStrictEqual([...text.matchAll(new Sub('', 'g'))].map((m) => m.index), [0, 1, 2, 3, 4]);

const custom = /x/;
custom.exec = () => Object.assign([low], { index: 2 });
assert.strictEqual(text.replace(custom, 'X'), 'a' + high + 'Xb');

const other = 'c😀d';
const seen = [];
const outer = /./g;
for (let m; (m = outer.exec(text));) seen.push(m[0] + other.replace(/\ude00/, '!'));
assert.deepStrictEqual(seen, ['ac\ud83d!d', high + 'c\ud83d!d', low + 'c\ud83d!d', 'bc\ud83d!d']);
assert.strictEqual(text.replace(/[^]/g, (m) => 'z😀'.search(/\ude00/) + m), '2a2' + high + '2' + low + '2b');

let rope = '';
for (let i = 0; i < 40; i++) rope += 'x' + pair;
assert.strictEqual(rope.match(/\udcc1/g).length, 40);
assert.strictEqual(rope.replace(/\ud83d/g, '').length, 80);

const big = ('ab' + pair).repeat(20000);
assert.strictEqual(big.match(/./g).length, 80000);
assert.strictEqual(big.replace(/\S/g, ' ').length, 80000);
assert.strictEqual(big.split(/\udcc1/).length, 20001);

assert.deepStrictEqual('日本語'.match(/./g), ['日', '本', '語']);
assert.deepStrictEqual(('a' + high + 'b').match(/./g), ['a', high, 'b']);
assert.deepStrictEqual(('a' + high + 'b').match(/./gu), ['a', high, 'b']);
assert.strictEqual(('a' + low + pair).replace(/\udcc1/g, 'x'), 'ax' + high + 'x');

console.log('PASS regexp code units');
