const assert = require('node:assert');

const abc = () => ({ a: 1, b: 2, c: 3 });
const visit = (object, edit) => {
  const seen = [];
  for (const key in object) {
    seen.push(key);
    if (seen.length === 1) edit(object);
    if (seen.length > 60) break;
  }
  return seen.join();
};

const cases = [
  ['next name', abc, (o) => { delete o.b; }, 'a,c'],
  ['current name', abc, (o) => { delete o.a; }, 'a,b,c'],
  ['all names', abc, (o) => { for (const key of Object.keys(o)) delete o[key]; }, 'a'],
  ['deleted and added again', abc, (o) => { delete o.b; o.b = 5; }, 'a,b,c'],
  ['added', abc, (o) => { o.d = 1; }, 'a,b,c'],
  ['hidden', abc, (o) => { Object.defineProperty(o, 'b', { enumerable: false }); }, 'a,b,c'],
  ['unrelated deletion', abc, () => { const other = abc(); delete other.b; }, 'a,b,c'],
  ['inherited name', () => Object.create(abc()), (o) => { delete Object.getPrototypeOf(o).b; }, 'a,c'],
  ['own name over an inherited one', () => Object.assign(Object.create({ b: 9 }), abc()), (o) => { delete o.b; }, 'a,b,c'],
  ['new prototype', () => Object.create(abc()), (o) => { Object.setPrototypeOf(o, null); }, 'a'],
  ['element', () => [1, 2, 3], (o) => { delete o[1]; }, '0,2'],
  ['length', () => [1, 2, 3], (o) => { o.length = 1; }, '0'],
  ['pop', () => [1, 2, 3], (o) => { o.pop(); }, '0,1'],
  ['push', () => [1, 2, 3], (o) => { o.push(4); }, '0,1,2'],
  ['holes', () => [1, , 3, , 5], (o) => { delete o[2]; }, '0,4'],
  ['long array', () => Array(12).fill(0), (o) => { delete o[10]; }, '0,1,2,3,4,5,6,7,8,9,11'],
  ['names on an array', () => Object.assign([1, 2], { x: 1, '01': 2 }), (o) => { delete o['01']; }, '0,1,x'],
  ['arguments', () => (function () { return arguments; })(1, 2, 3), (o) => { delete o[1]; }, '0,2'],
  ['function', () => Object.assign(function () {}, abc()), (o) => { delete o.b; }, 'a,c'],
  ['map', () => Object.assign(new Map(), abc()), (o) => { delete o.b; }, 'a,c'],
  ['string object', () => Object.assign(new String('ab'), abc()), (o) => { delete o.b; }, '0,1,a,c'],
  ['proxy', () => new Proxy(abc(), {}), (o) => { delete o.b; }, 'a,c'],
  ['typed array', () => new Uint8Array(3), () => {}, '0,1,2'],
  ['string', () => 'héy', () => {}, '0,1,2'],
  ['long string', () => 'x'.repeat(12), () => {}, '0,1,2,3,4,5,6,7,8,9,10,11'],
  ['number', () => 5, () => {}, ''],
  ['null', () => null, () => {}, ''],
  ['undefined', () => undefined, () => {}, ''],
];

for (let round = 0; round < 400; round++)
  for (const [name, make, edit, expected] of cases) assert.strictEqual(visit(make(), edit), expected, name);

const arrays = Array.from({ length: 40 }, (_, i) => Array(i).fill(0));
for (let round = 0; round < 50; round++)
  for (const array of arrays) assert.strictEqual(visit(array, () => {}), [...array.keys()].join());

for (let length = 1; length <= 256; length++) {
  assert.strictEqual(visit(Array(length).fill(0), (o) => { o.length = 1; }), '0');
  assert.strictEqual(visit(Object.create(Array.prototype), () => {}), '');
}

const plain = [1, 2];
assert.strictEqual(visit(plain, () => {}), '0,1');
Array.prototype.extra = 1;
assert.strictEqual(visit(plain, () => {}), '0,1,extra');
delete Array.prototype.extra;
assert.strictEqual(visit(plain, () => {}), '0,1');
Array.prototype[5] = 1;
assert.strictEqual(visit(plain, () => {}), '0,1,5');
Array.prototype.length = 0;
assert.strictEqual(visit(plain, () => {}), '0,1');
Object.prototype.extra = 1;
assert.strictEqual(visit(abc(), () => {}), 'a,b,c,extra');
delete Object.prototype.extra;
assert.strictEqual(visit(abc(), () => {}), 'a,b,c');

function control(object) {
  let text = '';
  outer: for (const a in object) {
    for (const b in object) {
      if (b === 'b') continue;
      if (a === 'b') continue outer;
      if (a === 'c') break outer;
      try { text += a + b; } finally { text += '!'; }
    }
  }
  return text;
}

const early = (object) => { for (const key in object) for (const inner in object) if (inner === 'b') return key + inner; };
const closures = (object) => { const list = []; for (let key in object) list.push(() => key); return list.map((get) => get()).join(); };
function* names(object) { for (const key in object) yield key; }

for (let i = 0; i < 3000; i++) {
  assert.strictEqual(control(abc()), 'aa!ac!');
  assert.strictEqual(early(abc()), 'ab');
  assert.strictEqual(closures(abc()), 'a,b,c');
  const object = abc(), iterator = names(object);
  iterator.next();
  delete object.b;
  assert.deepStrictEqual([...iterator], ['c']);
}

(async () => {
  const object = abc(), seen = [];
  for (const key in object) {
    await null;
    seen.push(key);
    delete object.b;
  }
  assert.deepStrictEqual(seen, ['a', 'c']);

  const target = {};
  for (target.key in object);
  assert.strictEqual(target.key, 'c');
  let letters = '';
  for (const [first, { length }] of Object.entries({ xy: 'abc' })) letters += first + length;
  for (const { length } in { word: 1 }) letters += length;
  assert.strictEqual(letters, 'xy34');
  console.log('ok');
})();
