import assert from 'node:assert';
import path, { join } from 'node:path';
import { EventEmitter } from 'node:events';
import main, { count, later, lateObject, fixed, call, swap, Box, many, zebra, apple, set, evaluate } from './fixtures/esm-import-hot/source.mjs';
import * as source from './fixtures/esm-import-hot/source.mjs';
import * as again from './fixtures/esm-import-hot/again.mjs';
import { total, star, setStar, nested, Case } from './fixtures/esm-import-hot/again.mjs';
import { early, seen, rename } from './fixtures/esm-import-hot/ring-a.mjs';
import { readA } from './fixtures/esm-import-hot/ring-b.mjs';
import { walk, keys } from './fixtures/esm-import-hot/self.mjs';
import { ready, done } from './fixtures/esm-import-hot/tla.mjs';
import data from './fixtures/esm-import-hot/data.json' with { type: 'json' };
import common from './fixtures/esm-import-hot/common.cjs';

const HOT = 6000;
const hot = (read, n = HOT) => { let last; for (let i = 0; i < n; i++) last = read(i); return last; };
const readers = {
  count: () => count, later: () => later, late: () => lateObject?.x, fixed: () => fixed, call: () => call(1), swap: () => swap(1),
  box: (i) => new Box(i & 1).twice + new Case(3).v, main: () => main(4), total: () => total, star: () => star, nested: () => nested.count,
  many: () => many + zebra + apple, builtin: () => join('a', 'b') + path.sep, emitter: () => typeof new EventEmitter().on,
  data: () => data.size, common: () => common.plain + common.fn(1), space: () => source.count + again.total, ready: () => ready + done,
};
const all = (names = Object.keys(readers)) => Object.fromEntries(names.map((name) => [name, readers[name]]).map(([name, read]) => [name, hot(read)]));

const start = all();
assert.deepStrictEqual(start, {
  count: 1, later: undefined, late: undefined, fixed: 40, call: 2, swap: 2, box: 5, main: 8, total: 1, star: 1, nested: 1,
  many: 6, builtin: 'a/b/', emitter: 'function', data: 3, common: 106, space: 2, ready: 'yes9',
});

set('count', 10);
set('later', 'now');
set('lateObject', { x: 7 });
set('swap', (x) => x * 50);
set('many', 'm');
setStar(33);
const copied = ['total', 'star', 'space'];
const { total: _total, star: _star, space: _space, ...live } = start;
assert.deepStrictEqual(all(Object.keys(readers).filter((name) => !copied.includes(name))), {
  ...live, count: 10, later: 'now', late: 7, call: 11, swap: 50, nested: 10, many: 'm23',
});

for (const value of [undefined, null, 0, -0, NaN, '', false, 12, undefined, 'text', Symbol.iterator, 10n]) {
  set('count', value);
  assert.ok(Object.is(hot(readers.count, 500), value));
}

evaluate('count = 77; later = undefined');
assert.strictEqual(hot(readers.count), 77);
assert.strictEqual(hot(readers.later), undefined);

function during(n) {
  let sum = 0;
  for (let i = 0; i < n; i++) {
    sum += count;
    if (i === n >> 1) set('count', 1000);
    if (i === (n >> 1) + 5) evaluate('count = 1');
    sum += count;
  }
  return sum;
}
set('count', 2);
assert.strictEqual(during(20000), 2 * 20001 + 1000 * 10 + 19989);

assert.notStrictEqual(early, 'string');
assert.strictEqual(seen, 'b');
assert.strictEqual(readA(HOT), 'string');
rename(5);
assert.strictEqual(readA(HOT), 'number');
assert.strictEqual(walk(20000), 10001 + 5 * 9999);
assert.strictEqual(keys(), 'keys,step,walk');

assert.strictEqual(Object.keys(source).join(), 'Box,apple,call,count,default,evaluate,fixed,lateObject,later,mango,many,set,swap,zebra');
assert.throws(() => hot(() => { source.count = 5; }), TypeError);
assert.throws(() => hot(() => { delete source.count; }), TypeError);
assert.throws(() => hot(() => { source.extra = 5; }), TypeError);
assert.throws(() => evaluate('fixed = 1'), TypeError);

const dynamic = await import('./fixtures/esm-import-hot/source.mjs');
assert.strictEqual(dynamic, source);
assert.strictEqual(hot(() => dynamic.count), 1);

const before = common.counted;
hot(() => common.counted, 1000);
assert.strictEqual(common.counted, before + 1001);
common.setPlain('p');
assert.strictEqual(hot(readers.common), 'p101');

await assert.rejects(import('./missing_named_export_importer.mjs'), SyntaxError);
for (let round = 0; round < 3; round++) {
  const junk = [];
  for (let i = 0; i < 50000; i++) junk.push({ i, count, text: `${i}` });
  set('lateObject', { x: junk.length });
  assert.strictEqual(hot(readers.late), 50000);
}
console.log('ok');
