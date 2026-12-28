const assert = require('node:assert');

class A { #a = 1; #x = 'A'; a() { return this.#a++; } ax() { return this.#x; } }
class B extends A { #b = 2; #x = 'B'; b() { return (this.#b += this.a()); } bx() { return this.#x + this.ax(); } }
class C extends B { #c = 3; #x = 'C'; #m() { return this.#c; } c() { return (this.#c += this.b()) + this.#m(); } cx() { return this.#x + this.bx(); } }
class D extends C { static #count = 0; #d = 4; #x = 'D'; d() { D.#count++; return (this.#d += this.c()); } dx() { return this.#x + this.cx(); } static count() { return D.#count; } }
const E = class extends D { #e = 5; #x = 'E'; get #sum() { return this.#e + this.d(); } e() { return this.#sum; } ex() { return this.#x + this.dx(); } has(o) { return #e in o; } };
const holder = { Parent: E };
class F extends holder.Parent { #f = 6; #x = 'F'; f() { return this.#f + this.e(); } fx() { return this.#x + this.ex(); } }

const f = new F(), other = new F();
const seen = [];
for (let i = 0; i < 3000; i++) seen.push(f.f());
assert.deepStrictEqual(seen.slice(0, 4), [27, 49, 87, 149]);
assert.strictEqual(other.f(), 27);
assert.strictEqual(f.fx(), 'FEDCBA');
assert.strictEqual(D.count(), 3001);
assert.deepStrictEqual([f.has(f), f.has(new D())], [true, false]);
assert.throws(() => A.prototype.a.call({}), TypeError);
assert.throws(() => E.prototype.e.call(new D()), TypeError);

function shadowed() {
  class A { #only = 'inner'; get() { return this.#only; } }
  return class B extends A { #own = 'own'; both() { return this.get() + this.#own; } };
}
assert.strictEqual(new (shadowed())().both(), 'innerown');

class Root { #id = 'root'; id() { return this.#id; } }
const Counting = (Root) => class extends Root { #count = 0; tick() { return ++this.#count; } };
function Naming(Root) { return class Named extends Root { #name = 'n'; #alias = 'a'; label() { return this.#name + this.#alias; } rename(to) { this.#name = to; } }; }
const Mixed = Naming(Counting(Root));
class User extends Mixed { #own = 'user'; own() { return this.#own; } }
class Admin extends Naming(Counting(Mixed)) { #level = 9; level() { return this.#level--; } all() { return [this.id(), this.tick(), this.label(), this.level()].join(); } }
const user = new User(), admin = new Admin();
for (let i = 1; i <= 2000; i++) assert.strictEqual(user.tick() + admin.level(), i + 10 - i);
admin.rename('x');
assert.strictEqual(admin.all(), 'root,1,xa,-1991');
assert.deepStrictEqual([user.id(), user.label(), user.own()], ['root', 'na', 'user']);

let source = 'const all = [];\n';
for (let i = 0; i < 300; i++) source += `class K${i}${i % 4 ? ` extends K${i - 1}` : ''} { #v = ${i}; #w = ${i} + 1; v${i % 4}() { return this.#v + this.#w; } }\nall.push(K${i});\n`;
const all = new Function(`${source}return all;`)();
for (let i = 0; i < all.length; i++) {
  const instance = new all[i]();
  for (let level = 0; level <= i % 4; level++) assert.strictEqual(instance[`v${level}`](), 2 * (i - (i % 4) + level) + 1);
}
console.log('ok');
