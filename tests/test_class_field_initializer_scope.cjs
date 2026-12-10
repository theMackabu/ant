const assert = require('node:assert');

const WARM = 3000;
const e = 'outer';
const x = 'outer';

{
  class K { constructor(e) { this.own = e; } v = e; f = () => e; }
  for (let i = 0; i < WARM; i++) {
    const k = new K(i);
    assert.strictEqual(k.v, 'outer');
    assert.strictEqual(k.f(), 'outer');
    assert.strictEqual(k.own, i);
  }
}

{
  class K { v = typeof hidden; constructor(hidden) { this.own = typeof hidden; } }
  const k = new K(1);
  assert.strictEqual(k.v, 'undefined');
  assert.strictEqual(k.own, 'number');
}

{
  class K { v = missing; constructor(missing) {} }
  assert.throws(() => new K(1), ReferenceError);
}

{
  let w = 'outer';
  class K { v = (w = 'field'); constructor(w) { this.seen = w; } }
  const k = new K('ctor');
  assert.strictEqual(w, 'field');
  assert.strictEqual(k.seen, 'ctor');
}

{
  let n = 5;
  class K { constructor(n) { this.own = n; } a = (n += 2); b = typeof n; c = n--; }
  const k = new K('ctor');
  assert.deepStrictEqual([n, k.own, k.a, k.b, k.c], [6, 'ctor', 7, 'number', 7]);
}

{
  function h() { return 'outer'; }
  class K {
    constructor() {
      const x = 'ctor';
      var late = 'ctor';
      function h() { return 'ctor'; }
      this.own = [x, late, h()];
    }
    a = x;
    b = () => x;
    c = typeof late;
    d = h();
    g = function () { return x; };
  }
  const k = new K();
  assert.deepStrictEqual([k.a, k.b(), k.c, k.d, k.g()], ['outer', 'outer', 'undefined', 'outer', 'outer']);
  assert.deepStrictEqual(k.own, ['ctor', 'ctor', 'ctor']);
}

{
  class K { v = typeof later; constructor() { let later = 1; this.own = later; } }
  assert.strictEqual(new K().v, 'undefined');
}

{
  class K { constructor({ e }, [x], ...rest) { this.own = [e, x, rest.length]; } v = [e, x, typeof rest]; }
  const k = new K({ e: 'ctor' }, ['ctor'], 1, 2);
  assert.deepStrictEqual(k.v, ['outer', 'outer', 'undefined']);
  assert.deepStrictEqual(k.own, ['ctor', 'ctor', 2]);
}

{
  class K { constructor(e, g = () => e) { this.own = g(); } v = e; }
  const k = new K('ctor');
  assert.deepStrictEqual([k.own, k.v], ['ctor', 'outer']);
}

{
  class K { constructor(e) {} #p = () => e; #q = e; read() { return [this.#p(), this.#q]; } }
  assert.deepStrictEqual(new K('ctor').read(), ['outer', 'outer']);
}

{
  let key = 'outerKey';
  class K { constructor(key) {} [key] = key; }
  assert.deepStrictEqual(Object.entries(new K('ctor')), [['outerKey', 'outerKey']]);
}

{
  class Name { static Z = 7; constructor(Name, t) { this.own = Name; } ke = t => Name.Z; v = Name.name; }
  const k = new Name('ctor', 2);
  assert.deepStrictEqual([k.ke(), k.v, k.own], [7, 'Name', 'ctor']);
}

{
  class K { constructor(Inner) { this.own = Inner; } v = class Inner { static n = Inner.name; }; }
  const k = new K('ctor');
  assert.deepStrictEqual([k.v.n, k.own], ['Inner', 'ctor']);
}

{
  class K {
    constructor(e) {}
    v = class { static s = e; g = e; };
    w = new (class { constructor(x) { this.own = x; } inner = [e, x]; })('inner');
  }
  const k = new K('ctor');
  assert.deepStrictEqual([k.v.s, new k.v().g], ['outer', 'outer']);
  assert.deepStrictEqual([k.w.inner, k.w.own], [['outer', 'outer'], 'inner']);
}

{
  class B { m() { return 'base'; } }
  class K extends B {
    constructor(e) { super(); this.own = e; }
    v = e;
    f = () => e;
    s = super.m();
    t = this instanceof K;
  }
  for (let i = 0; i < WARM; i++) {
    const k = new K(i);
    assert.deepStrictEqual([k.v, k.f(), k.s, k.t, k.own], ['outer', 'outer', 'base', true, i]);
  }
}

{
  class B {}
  class K extends B {
    constructor(e) {
      const x = 'ctor';
      (() => (() => super())())();
      this.own = [e, x];
    }
    v = [e, x];
    f = () => () => [e, x];
  }
  const k = new K('ctor');
  assert.deepStrictEqual([k.v, k.f()(), k.own], [['outer', 'outer'], ['outer', 'outer'], ['ctor', 'ctor']]);
}

{
  class B {}
  class K extends B {
    constructor(e) {
      { let x = 'ctor'; if (e) super(); else super(); this.own = [e, x]; }
    }
    v = [e, x];
  }
  assert.deepStrictEqual(new K('ctor').v, ['outer', 'outer']);
  assert.deepStrictEqual(new K('').v, ['outer', 'outer']);
  assert.deepStrictEqual(new K('ctor').own, ['ctor', 'ctor']);
}

{
  class B {}
  class K extends B {
    constructor(e) { const x = 'ctor'; eval('super()'); this.own = [e, x]; }
    v = [e, x];
    f = () => [e, x];
  }
  const k = new K('ctor');
  assert.deepStrictEqual([k.v, k.f(), k.own], [['outer', 'outer'], ['outer', 'outer'], ['ctor', 'ctor']]);
}

{
  class K {
    constructor(e, hidden) {
      const x = 'ctor';
      var late = 1;
      this.first = eval('[e, x]');
      this.second = eval('[e, x]');
    }
    v = eval('[e, x]');
    u = eval('[e, x, typeof hidden, typeof late]');
    f = () => eval('[e, x]');
  }
  const k = new K('ctor', 1);
  assert.deepStrictEqual(k.first, ['ctor', 'ctor']);
  assert.deepStrictEqual(k.second, ['ctor', 'ctor']);
  assert.deepStrictEqual(k.v, ['outer', 'outer']);
  assert.deepStrictEqual(k.u, ['outer', 'outer', 'undefined', 'undefined']);
  assert.deepStrictEqual(k.f(), ['outer', 'outer']);
}

{
  let q = 'outer';
  class K { constructor(q) { this.own = q; } v = eval("q = 'field'"); }
  const k = new K('ctor');
  assert.deepStrictEqual([q, k.own], ['field', 'ctor']);
}

{
  class B { m() { return 'base'; } }
  class K extends B {
    constructor(e) { const before = eval('e'); super(); this.own = [before, eval('e')]; }
    a = eval('this') === this;
    b = () => eval('this') === this;
    c = eval('super.m()');
    d = eval('e');
  }
  const k = new K('ctor');
  assert.deepStrictEqual([k.a, k.b(), k.c, k.d, k.own], [true, true, 'base', 'outer', ['ctor', 'ctor']]);
}

{
  const made = [];
  for (let i = 0; i < 3; i++) {
    class K { constructor(i) { this.own = i; } f = () => i; }
    made.push(new K('ctor' + i));
  }
  assert.deepStrictEqual(made.map(k => [k.f(), k.own]), [[0, 'ctor0'], [1, 'ctor1'], [2, 'ctor2']]);
}

{
  let decls = '';
  for (let i = 0; i < 33000; i++) decls += `let v${i} = ${i};`;
  const run = new Function(`
    const v32990 = 'outer';
    const e = 'outer';
    class K {
      constructor(e) { ${decls} this.own = [v32990, e]; this.ev = eval('v32990'); }
      a = v32990;
      b = () => v32990;
      c = e;
      d = eval('[v32990, e]');
    }
    const k = new K('ctor');
    return [k.own, k.ev, k.a, k.b(), k.c, k.d];
  `);
  assert.deepStrictEqual(run(), [[32990, 'ctor'], 32990, 'outer', 'outer', 'outer', ['outer', 'outer']]);
}

console.log('ok');
