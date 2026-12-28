const assert = require('node:assert');

const hot = (read, rounds = 3000) => { let last; for (let i = 0; i < rounds; i++) last = read(i); return last; };

class Base { #a = 'a'; #b = 'b'; #join() { return this.#a + this.#b; } base() { return this.#join(); } static has(o) { return #a in o && #join in o; } }
class Child extends Base { #a = 'c'; #b = 'd'; child() { return this.#a + this.#b + this.base(); } set(v) { this.#a = v; } static has(o) { return #a in o; } }
class Grand extends Child { #a = 'e'; #c = 'f'; grand() { return this.#a + this.#c + this.child(); } }
const grand = new Grand();
assert.strictEqual(hot(() => grand.grand()), 'efcdab');
grand.set('C');
assert.strictEqual(hot(() => grand.grand()), 'efCdab');
assert.deepStrictEqual([Base.has(grand), Child.has(grand), Base.has(new Base()), Child.has(new Base()), Base.has({})], [true, true, true, false, false]);

const Mixin = (Parent) => class extends Parent { #m = 'm'; #n = 'n'; mixed() { return (super.mixed?.() ?? '') + this.#m + this.#n; } };
const Other = (Parent) => class extends Parent { #o = 'o'; #p = 'p'; other() { return this.#o + this.#p; } };
class Mixed extends Other(Mixin(Mixin(Base))) { #q = 'q'; all() { return this.#q + this.other() + this.mixed() + this.base(); } }
const mixed = new Mixed();
assert.strictEqual(hot(() => mixed.all()), 'qopmnmnab');

const keyed = {
  1: class { #x = 1; #y = 2; sum() { return this.#x + this.#y; } },
  0x10: class { #x = 3; sum() { return this.#x; } },
  1e999: class { #x = 4; sum() { return this.#x; } },
  'quoted': class { #x = 5; sum() { return this.#x; } },
  ['com' + 'puted']: class { #x = 6; sum() { return this.#x; } },
};
class Holder { 7 = class { #x = 7; sum() { return this.#x; } }; static 8 = class { #x = 8; sum() { return this.#x; } }; }
class I extends keyed[1] { #z = 10; total() { return this.#z + this.sum(); } }
class Late extends I { #z = 20; #w = 30; more() { return this.#z + this.#w + this.total(); } }
assert.deepStrictEqual([keyed[1], keyed[16], keyed.Infinity, keyed.quoted, keyed.computed, new Holder()[7], Holder[8]].map((K) => hot(() => new K().sum())), [3, 3, 4, 5, 6, 7, 8]);
assert.deepStrictEqual([keyed[1].name, keyed[16].name, keyed.Infinity.name], ['1', '16', 'Infinity']);
assert.strictEqual(hot(() => new Late().more()), 63);

const shadowed = [];
for (let i = 0; i < 3; i++) {
  class Same extends (shadowed[i - 1] ?? Object) { #v = i; own() { return this.#v; } chain() { return [...(super.chain?.() ?? []), this.#v]; } }
  shadowed.push(Same);
}
assert.deepStrictEqual(hot(() => new shadowed[2]().chain()), [0, 1, 2]);

const fields = Array.from({ length: 40 }, (_, i) => `#f${i} = ${i};`).join(' '), sum = Array.from({ length: 40 }, (_, i) => `this.#f${i}`).join(' + ');
const Wide = new Function(`return class { ${fields} sum() { return ${sum}; } }`)();
const Wider = new Function('Wide', `return class extends Wide { ${fields} both() { return ${sum} + this.sum(); } }`)(Wide);
assert.strictEqual(hot(() => new Wider().both(), 1500), 1560);

class Stamp extends (function (o) { return o; }) { #mark = 'stamped'; static read(o) { return o.#mark; } }
const plain = {};
new Stamp(plain);
assert.strictEqual(Stamp.read(plain), 'stamped');
assert.throws(() => new Stamp(plain), TypeError);
assert.throws(() => Stamp.read({}), TypeError);
console.log('ok');
