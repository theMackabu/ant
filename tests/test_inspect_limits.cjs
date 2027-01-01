const assert = require('node:assert');
const { inspect, format, formatWithOptions } = require('node:util');
const { spawnSync } = require('node:child_process');

const flat = (text) => text.replace(/\s+/g, ' ');
const strings = (value, maxStringLength) => flat(inspect(value, { maxStringLength }));
const entries = (value, maxArrayLength) => flat(inspect(value, { maxArrayLength }));

assert.strictEqual(strings('abcde', 0), "''... 5 more characters");
assert.strictEqual(strings('abcde', 3), "'abc'... 2 more characters");
assert.strictEqual(strings('abcde', 4), "'abcd'... 1 more character");
assert.strictEqual(strings('abcde', 5), "'abcde'");
assert.strictEqual(strings('äöüß', 2), "'äö'... 2 more characters");
assert.strictEqual(strings('äöüß', 4), "'äöüß'");
assert.strictEqual(strings('a😀b', 2), "'a\\ud83d'... 2 more characters");
assert.strictEqual(strings('a😀b', 3), "'a😀'... 1 more character");
assert.strictEqual(strings("a'b'c", 2), `"a'"... 3 more characters`);
assert.strictEqual(strings({ abcdef: ['abcdef'] }, 2), "{ abcdef: [ 'ab'... 4 more characters ] }");
assert.strictEqual(strings(new Map([['abcdef', 1]]), 2), "Map(1) { 'ab'... 4 more characters => 1 }");
assert.strictEqual(inspect('\ud83d 힣\udc00'), "'\\ud83d 힣\\udc00'");

const long = 'x'.repeat(10001);
assert.ok(inspect(long).endsWith("x'... 1 more character"));
assert.strictEqual(inspect(long.slice(1)), `'${long.slice(1)}'`);
for (const unlimited of [null, Infinity]) assert.strictEqual(inspect(long, { maxStringLength: unlimited }), `'${long}'`);
assert.strictEqual(format('%s', long), long);
assert.strictEqual(format(long), long);
assert.ok(format({ long }).includes('... 1 more character'));
assert.throws(() => { throw new Error(long); }, { message: long });
assert.throws(() => assert.strictEqual(long + 'a', long + 'b'), (error) => error.message.includes('a'));

const six = [1, 2, 3, 4, 5, 6], many = Array.from({ length: 150 }, (_, i) => i);
assert.strictEqual(entries(six, 0), '[ ... 6 more items ]');
assert.strictEqual(entries(six, 2), '[ 1, 2, ... 4 more items ]');
assert.strictEqual(entries(six, 5), '[ 1, 2, 3, 4, 5, ... 1 more item ]');
assert.strictEqual(entries(six, 6), '[ 1, 2, 3, 4, 5, 6 ]');
assert.strictEqual(entries([1, , , 4, , 6], 2), '[ 1, <2 empty items>, ... 3 more items ]');
assert.strictEqual(entries([1, , , 4, , 6], 1), '[ 1, ... 5 more items ]');
assert.strictEqual(entries(Object.assign([1, 2, 3], { x: 1 }), 1), '[ 1, ... 2 more items, x: 1 ]');
assert.strictEqual(entries([[1, 2, 3], [1, 2, 3]], 2), '[ [ 1, 2, ... 1 more item ], [ 1, 2, ... 1 more item ] ]');
assert.strictEqual(entries(new Set(six), 2), 'Set(6) { 1, 2, ... 4 more items }');
assert.strictEqual(entries(new Map([[1, 2], [3, 4]]), 1), 'Map(2) { 1 => 2, ... 1 more item }');
assert.strictEqual(entries(new Map([[1, 2]]), 0), 'Map(1) { ... 1 more item }');
assert.strictEqual(entries(new Uint8Array(6), 2), 'Uint8Array(6) [ 0, 0, ... 4 more items ]');
assert.strictEqual(entries(new Uint8Array(6), 0), 'Uint8Array(6) [ ... 6 more items ]');
assert.ok(entries(new ArrayBuffer(6), 2).includes('<00 00 ... 4 more bytes>'));
for (const value of [many, new Set(many), new Map(many.entries()), new Uint8Array(150)]) {
  assert.ok(inspect(value).includes('... 50 more items'));
  assert.ok(format(value).includes('... 50 more items'));
  for (const unlimited of [null, Infinity]) assert.ok(!inspect(value, { maxArrayLength: unlimited }).includes('more item'));
}
assert.strictEqual(entries({ a: 1, b: 2, c: 3 }, 1), '{ a: 1, b: 2, c: 3 }');

assert.strictEqual(flat(formatWithOptions({ maxArrayLength: 1, maxStringLength: 2 }, 'x', ['abc', 1])), "x [ 'ab'... 1 more character, ... 1 more item ]");
assert.strictEqual(formatWithOptions({ maxStringLength: 2 }, '%O %s', 'abc', 'abc'), "'ab'... 1 more character abc");
assert.strictEqual(flat(formatWithOptions({ depth: 0 }, '%O', { a: { b: 1 } })), '{ a: [Object] }');

const { stdout } = spawnSync(process.execPath, ['-e', `
  console.dir([1, 2, 3], { maxArrayLength: 1 });
  console.dir({ a: { b: { c: { d: { e: 1 } } } } }, { depth: null });
  console.dir('abc', { maxStringLength: 1 });
  console.dir('%s');
  console.group();
  console.dir([1]);
`], { encoding: 'utf8' });
assert.strictEqual(flat(stdout), "[ 1, ... 2 more items ] { a: { b: { c: { d: { e: 1 } } } } } 'a'... 2 more characters '%s' [ 1 ] ");
assert.ok(stdout.endsWith('\n  [ 1 ]\n'));
console.log('ok');
