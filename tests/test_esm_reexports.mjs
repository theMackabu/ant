import assert from 'node:assert';
import nodePath from 'node:path';
import { n, count, bump, setWord, evaluate, Item, main, space } from './fixtures/esm-reexports/index.mjs';
import indexMain from './fixtures/esm-reexports/index.mjs';
import { n as outerN, deep, deepMain, imported, word, importedMain, whole, own, other, setOther } from './fixtures/esm-reexports/outer.mjs';
import * as outer from './fixtures/esm-reexports/outer.mjs';
import * as source from './fixtures/esm-reexports/source.mjs';
import * as both from './fixtures/esm-reexports/both.mjs';
import * as above from './fixtures/esm-reexports/above.mjs';
import * as chosen from './fixtures/esm-reexports/chosen.mjs';
import { setShared } from './fixtures/esm-reexports/shared.mjs';
import { Base, Derived, helper, LEVEL } from './fixtures/esm-reexports/barrel.mjs';
import { make } from './fixtures/esm-reexports/helper.mjs';
import * as first from './fixtures/esm-reexports/ring-first.mjs';
import * as second from './fixtures/esm-reexports/ring-second.mjs';
import { result, again } from './fixtures/esm-reexports/early.mjs';
import { plain, fn, common, data, join, separator, path, state, setState } from './fixtures/esm-reexports/mixed.mjs';

const hot = (read, times = 6000) => { let last; for (let i = 0; i < times; i++) last = read(i); return last; };
const counts = () => [n, count, outerN, deep, imported, space.n, whole.n, outer.count, outer.deep, outer.imported];
const everywhere = (value) => assert.deepStrictEqual(hot(counts), Array(10).fill(value));

everywhere(0);
bump(); bump();
everywhere(2);
evaluate('n = 40');
everywhere(40);
let sum = 0;
for (let i = 0; i < 20000; i++) { sum += deep - outerN + count; if (i === 9999) bump(); }
assert.strictEqual(sum, 40 * 10000 + 41 * 10000);
everywhere(41);

setWord('second');
assert.strictEqual(hot(() => word), 'second');
assert.deepStrictEqual([main(), indexMain(), deepMain(), importedMain()], Array(4).fill('main41'));
assert.strictEqual(new Item(3).v, 3);
assert.strictEqual(space, source);
assert.strictEqual(whole, source);
assert.strictEqual(own, 'outer');
setOther('o');
assert.strictEqual(hot(() => other), 'o');

assert.strictEqual(Object.keys(outer).join(), 'Item,bump,count,deep,deepMain,evaluate,imported,importedMain,main,n,other,own,setOther,setWord,space,whole,word');
assert.strictEqual('default' in outer, false);
assert.deepStrictEqual(Object.getOwnPropertyDescriptor(outer, 'n'), { value: 41, writable: true, enumerable: true, configurable: false });
assert.throws(() => { outer.n = 1; }, TypeError);

assert.strictEqual(Object.keys(both).join(), 'left,right,setShared,shared');
assert.strictEqual(Object.keys(above).join(), 'left,right,setShared,shared,top');
assert.strictEqual(both.dup, undefined);
assert.strictEqual(Object.keys(chosen).join(), 'dup,left,right,setShared,shared');
assert.strictEqual(chosen.dup, 'chosen');
setShared('changed');
assert.deepStrictEqual([both.shared, above.shared, chosen.shared], Array(3).fill('changed'));
for (const name of ['missing-dup', 'missing-name'])
  await assert.rejects(import(`./fixtures/esm-reexports/${name}.mjs`), SyntaxError, name);

assert.strictEqual(new Derived().name(), '<base:3>');
assert.ok(make() instanceof Base && LEVEL === 3 && helper('x') === '<x:3>');

assert.strictEqual(Object.keys(first).join(), 'first,second,setFirst,setSecond');
assert.strictEqual(Object.keys(second).join(), 'first,second,setFirst,setSecond');
first.setFirst(10);
second.setSecond(20);
assert.deepStrictEqual([first.first, second.first, first.second, second.second], [10, 10, 20, 20]);

assert.strictEqual(result, 'ReferenceError,ReferenceError,ReferenceError,undefined,ReferenceError,ReferenceError,ReferenceError');
assert.strictEqual(again, 'string,string,function,string,function,string,function');

assert.deepStrictEqual([plain, fn(1), common.plain, data.size], [5, 101, 5, 3]);
assert.strictEqual(join('a', 'b') + separator, `a${path.sep}b${nodePath.sep}`);
assert.strictEqual(hot(() => state), 'after');
setState('again');
assert.strictEqual(hot(() => state), 'again');
console.log('ok');
