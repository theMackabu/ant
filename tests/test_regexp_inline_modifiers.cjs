const assert = require('node:assert');

assert.strictEqual(/a.a|(?s:b.b)|c.c/.test('b\nb'), true);
assert.strictEqual(/a.a|(?s:b.b)|c.c/.test('a\na'), false);
assert.strictEqual(/a.a|(?s:b.b)|c.c/.test('c\nc'), false);
assert.strictEqual(/(?s:.)/i.test('\n'), true);
assert.strictEqual(/(?s:(?-s:.).)/.test('a\n'), true);
assert.strictEqual(/(?s:(?-s:.).)/.test('\n\n'), false);
assert.strictEqual(/(?-s:.)/s.test(' '), false);
assert.strictEqual(/(?m:^a)/.test('x\na'), true);
assert.strictEqual(/((((.))))/.test('\n'), false);
assert.strictEqual(new RegExp('('.repeat(40) + '(?s:.)' + ')'.repeat(40)).test('\n'), true);
assert.strictEqual(new RegExp('(?s:' + '('.repeat(40) + '.' + ')'.repeat(40) + ').').test('\n\n'), false);
assert.deepStrictEqual([/(?i:\w)/u.test('\u017f'), /(?i:\b)/u.test('\u017f'), /(?i:\W)/u.test('\u017f'), /(?-i:\w)/iu.test('\u017f')], [true, true, false, false]);
assert.strictEqual(/a\(.\)b/.test('a(x)b'), true);
assert.strictEqual(/[(].[)]/.test('(\n)'), false);

assert.strictEqual((0, eval)('/x/g .source'), 'x');
assert.strictEqual((0, eval)('/x/ .flags'), '');
assert.strictEqual((0, eval)('/x/g﻿.global'), true);
assert.strictEqual((0, eval)('/x/i .ignoreCase'), true);
assert.throws(() => (0, eval)('/x/gé'), SyntaxError);

assert.deepStrictEqual([/(?i:s)/.test('\u017f'), /(?i:k)/.test('\u212a'), /(?i:s)/.test('S'), /s/i.test('\u017f'), /(?i:s)/u.test('\u017f')], [false, false, true, false, true]);
assert.strictEqual(/(?i:(a))\1/.test('aA'), false);
assert.strictEqual(/(?i:(a)\1)/.test('aA'), true);

const iterator = /./g[Symbol.matchAll]('ab');
const next = Object.getPrototypeOf(iterator).next;
assert.throws(() => next.call(Object.create(iterator)), TypeError);
assert.throws(() => next.call({}), TypeError);
assert.throws(() => next.call(1), TypeError);
assert.deepStrictEqual([...iterator].map(match => match[0]), ['a', 'b']);

console.log('PASS RegExp inline modifiers');
