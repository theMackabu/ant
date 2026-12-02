const assert = require('node:assert');

const three = /(a)(b)(c)/;
const expected = {
  '$0': '$0', '$00': '$00', '$000': '$000', '$001': '$001',
  '$01': 'a', '$010': 'a0', '$03x': 'cx', '$003': '$003',
  '$1': 'a', '$10': 'a0', '$100': 'a00', '$4': '$4', '$40': '$40', '$04': '$04',
  '$3$': 'c$', '$33': 'c3', '$': '$', '$$': '$', 'x$': 'x$', '$x$y$': '$x$y$',
};
for (const [template, result] of Object.entries(expected))
  assert.strictEqual('abc'.replace(three, template), result, template);

assert.strictEqual('abc'.replace(/b/, '$1$01$00'), 'a$1$01$00c');
assert.strictEqual('abc'.replace('b', "$1$00$&$`$'"), 'a$1$00bacc');
assert.strictEqual('abcdefghijkl'.replace(/(a)(b)(c)(d)(e)(f)(g)(h)(i)(j)(k)(l)/, '$12$10$13$00'), 'lja3$00');
assert.strictEqual('abc'.replace(/b/, 'long literal text, no dollars, long literal text'), 'along literal text, no dollars, long literal textc');
assert.strictEqual('abc'.replace(/b/, "pre $& mid $` post $' end $$ tail"), 'apre b mid a post c end $ tailc');
assert.strictEqual('abc'.replace(/(?<n>b)/, '$<n>$<m>$<'), 'ab$<c');
assert.strictEqual('abc'.replace(/b/, '$<n>'), 'a$<n>c');

class Sub extends RegExp {
  exec(subject) { return super.exec(subject); }
}
for (const [template, result] of Object.entries(expected))
  assert.strictEqual('abc'.replace(new Sub(three.source), template), result, template);

console.log('PASS string replace template digits');
