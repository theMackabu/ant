const assert = require('node:assert');

const N = 20000;

class Box {
  #hidden = 0;
  raw = 0;
  calls = 0;
  set value(next) { this.calls++; this.raw = next; }
  get value() { return this.raw; }
  set hidden(next) { this.#hidden = next; }
  get hidden() { return this.#hidden; }
  get fixed() { return 7; }
}

class Child extends Box { extra = 1; }

{
  const run = (target) => {
    let result = 0;
    for (let i = 0; i < N; i++) result += (target.value = i) + (target.value += 1) + target.value++;
    return result;
  };
  const box = new Box(), child = new Child(), expected = 3 * (N * (N - 1) / 2) + 2 * N;
  assert.strictEqual(run(box), expected);
  assert.strictEqual(run(child), expected);
  assert.strictEqual(run(Object.create(child)), expected);
  assert.deepStrictEqual([box.raw, box.calls, child.raw, child.calls], [N + 1, 3 * N, N + 1, 3 * N]);
}

{
  const box = new Box();
  const run = (i) => { box.hidden = i; return box.hidden; };
  for (let i = 0; i < N; i++) assert.strictEqual(run(i), i);
  assert.strictEqual(run('text'), 'text');
}

{
  const seen = [];
  const make = (tag) => ({ set x(v) { seen.push(tag + v); } });
  const targets = [make('a'), Object.create(make('b')), { x: 0 }, Object.create({ x: 0 }), Object.create(Object.create(make('c')))];
  const run = (target, v) => { target.x = v; return target; };
  for (let i = 0; i < N; i++) run(targets[i % 5], i);
  assert.strictEqual(seen.length, 3 * N / 5);
  assert.deepStrictEqual(seen.slice(-3), ['a' + (N - 5), 'b' + (N - 4), 'c' + (N - 1)]);
  assert.deepStrictEqual([targets[2].x, targets[3].x, Object.keys(targets[3])], [N - 3, N - 2, ['x']]);
}

{
  let log = [];
  const proto = { set x(v) { log.push('first', v); } }, target = Object.create(proto);
  const run = (v) => { target.x = v; };
  for (let i = 0; i < N; i++) run(i);
  log = [];
  Object.defineProperty(proto, 'x', { set(v) { log.push('second', v); }, configurable: true });
  run(1);
  for (let i = 0; i < N; i++) run(i);
  log = [];
  Object.defineProperty(target, 'x', { set(v) { log.push('own', v); }, configurable: true });
  run(2);
  delete target.x;
  run(3);
  delete proto.x;
  run(4);
  assert.deepStrictEqual(log, ['own', 2, 'second', 3]);
  assert.strictEqual(target.x, 4);
  delete target.x;
  Object.setPrototypeOf(target, { set x(v) { log.push('moved', v); } });
  run(5);
  assert.deepStrictEqual(log.slice(-2), ['moved', 5]);
}

{
  const strict = (target, v) => { 'use strict'; target.fixed = v; };
  const sloppy = new Function('target', 'v', 'return target.fixed = v;');
  const box = new Box();
  for (let i = 0; i < 3000; i++) {
    assert.throws(() => strict(box, i), TypeError);
    assert.strictEqual(sloppy(box, i), i);
  }
  assert.strictEqual(box.fixed, 7);
  assert.deepStrictEqual(Object.keys(box), ['raw', 'calls']);
}

{
  let deep = 0;
  const target = {
    total: 0,
    set add(v) {
      if (v === 'throw') throw new RangeError('stop');
      if (v > 1e9) deep++;
      this.total = this.total + v;
    },
  };
  const run = (v) => {
    let before = 'before', result = 'none';
    try {
      result = [before, (target.add = v), 'after'];
    } catch (error) {
      result = [before, error.message];
    } finally {
      before = 'done';
    }
    return [before, ...result];
  };
  for (let i = 0; i < N; i++) run(1);
  assert.deepStrictEqual(run(0.5), ['done', 'before', 0.5, 'after']);
  assert.deepStrictEqual(run(2e9), ['done', 'before', 2e9, 'after']);
  assert.deepStrictEqual(run('throw'), ['done', 'before', 'stop']);
  assert.deepStrictEqual(run('text'), ['done', 'before', 'text', 'after']);
  assert.strictEqual(target.total, N + 0.5 + 2e9 + 'text');
  assert.strictEqual(deep, 1);
}

{
  const uses = [
    '[a, (target.add = v), "after"]',
    '[a, [a + 1, (target.add = v)], a + 2]',
    '[a, Math.max(a, (target.add = v, 1), 2), target.total]',
    '[a, (target.add += v), "after"]',
    '(() => { const all = [a]; for (const item of [a, a + 1]) all.push(item, (target.add = v)); return all; })()',
    '[a, `${a}${(target.add = v, a)}`, { a, b: (target.add = v), c: a }]',
    '[a, (outer.pass = v), outer.kept]',
  ];
  const guards = ['return USE;', 'let all = [a]; try { all.push(a, USE); } catch (error) { all.push(error.message); } finally { all.push("end"); } return all;'];
  const late = ['0.5', '"x"', '2147483647', 'undefined', 'null', '1n', 'Symbol.iterator', '{ valueOf: () => 3 }', '{ valueOf() { throw new Error("convert"); } }'];
  const show = (value) => Array.isArray(value) ? `[${value.map(show)}]` : `${typeof value}:${typeof value === 'object' && value ? Object.keys(value) : String(value)}`;
  const build = (use, guard, value, rounds) => new Function(`
    const target = { total: 0, seen: 0, set add(v) { this.total = this.total + v; this.seen = this.total; }, get add() { return this.total; } };
    const outer = { set pass(x) { target.add = x; this.kept = x; } };
    const run = (a, v) => { ${guard.replace('USE', use)} };
    const late = [];
    for (let i = 0; i < ${rounds} + 2; i++) {
      if (i < ${rounds}) { run(1, 0); continue; }
      try { late.push(run(1, ${value})); } catch (error) { late.push(error.name); }
    }
    return [...late, target.total, target.seen, outer.kept];
  `)();
  for (const use of uses) for (const guard of guards) for (const value of late) {
    const [hot, cold] = [3000, 1].map((rounds) => build(use, guard, value, rounds));
    assert.strictEqual(show(hot), show(cold), `${use} ${guard} ${value}`);
  }
}

{
  const inner = { set b(v) { this.last = v * 2; } };
  const outer = { inner, set a(v) { this.inner.b = v + 1; this.last = this.inner.last; } };
  const run = (v) => { const kept = [1, 2]; outer.a = v; return kept.length + outer.last; };
  for (let i = 0; i < N; i++) assert.strictEqual(run(i), 2 + (i + 1) * 2);
  assert.strictEqual(run(0.25), 4.5);
  assert.strictEqual(run('1'), 24);
}

{
  let count = 0, self;
  const target = { set x([first, second = 5] = []) { self = this; count = arguments.length * 100 + first + second; } };
  const run = (v) => { target.x = v; return count; };
  for (let i = 0; i < N; i++) assert.strictEqual(run([i]), 105 + i);
  assert.strictEqual(self, target);
  assert.throws(() => run(null), TypeError);
}

{
  let self;
  Object.defineProperty(Number.prototype, 'viaNumber', { set(v) { 'use strict'; self = [typeof this, v]; }, configurable: true });
  const run = (target, v) => { target.viaNumber = v; };
  for (let i = 0; i < N; i++) run(5, i);
  assert.deepStrictEqual(self, ['number', N - 1]);
  delete Number.prototype.viaNumber;
}

{
  const seen = [];
  class Base { static set config(v) { seen.push([this.name, v]); } static set name2(v) { seen.push(v); } }
  class Derived extends Base {}
  const run = (target, v) => { target.config = v; };
  for (let i = 0; i < N; i++) run(i & 1 ? Derived : Base, i);
  assert.strictEqual(seen.length, N);
  assert.deepStrictEqual(seen.slice(-2), [['Base', N - 2], ['Derived', N - 1]]);
}

{
  const seen = [];
  class List { set length(v) { seen.push(v); } }
  const run = (target, v) => { target.length = v; };
  const list = new List(), array = [1, 2, 3], wrapper = Object(''), typed = new Uint8Array(2);
  Object.setPrototypeOf(array, List.prototype);
  Object.setPrototypeOf(wrapper, List.prototype);
  Object.setPrototypeOf(typed, List.prototype);
  for (let i = 0; i < N; i++) run(list, i);
  run(array, 1);
  run(typed, 9);
  assert.throws(() => { 'use strict'; wrapper.length = 4; }, TypeError);
  assert.strictEqual(seen.length, N + 1);
  assert.strictEqual(array.length, 1);
}

{
  const seen = [];
  const proxy = new Proxy({}, { set(target, key, v, receiver) { seen.push([key, v, receiver === child]); return true; } });
  const child = Object.create(proxy), plain = Object.create({ set x(v) { seen.push(v); } });
  const run = (target, v) => { target.x = v; };
  for (let i = 0; i < N; i++) run(plain, i);
  run(child, 1);
  run(Object.freeze(Object.create(plain)), 2);
  assert.deepStrictEqual(seen.slice(-2), [['x', 1, true], 2]);
}

{
  const target = { set x(v) { if (v === 1e6) this.where = new Error('here').stack.split('\n').slice(1, 3).map((line) => /at (?:Object\.|set |Function\.)*(?:set )?([\w.<>]+)/.exec(line)?.[1]); } };
  function outerName(v) { target.x = v; }
  for (let i = 0; i < N; i++) outerName(i);
  outerName(1e6);
  assert.match(target.where[0], /x$/);
  assert.match(target.where[1], /outerName$/);
}

{
  const box = new Box();
  function* writes() { for (let i = 0; ; i++) { box.value = i; yield box.value; } }
  const steps = writes();
  for (let i = 0; i < N; i++) assert.strictEqual(steps.next().value, i);
  const key = 'value';
  for (let i = 0; i < N; i++) { box[key] = i; assert.strictEqual(box.raw, i); }
}

{
  class A {
    p = 0;
    q = 5;
    set y(v) { const i = 1; this.s = v; }
    set z(v) { const i = 1; this.r = this.q; }
  }
  class B extends A { e = 1; }
  const targets = [new A(), new B(), Object.assign(new A(), { p: 1 })];
  const run = (target, i) => { target.z = i; target.y = i; target.y = i; };
  for (let i = 0; i < 300; i++) run(targets[1], i);
  for (let i = 0; i < 3000; i++) run(targets[i % 3], i);
  for (let i = 0; i < 3000; i++) run(targets[0], i);
  assert.deepStrictEqual(targets.map((target) => [target.s, target.r]), [[2999, 5], [2998, 5], [2999, 5]]);
}

if (process.versions.ant && !process.env.ANT_DEBUG) {
  const { spawnSync } = require('node:child_process');
  const { status, stderr } = spawnSync(process.execPath, [__filename], { env: { ...process.env, ANT_DEBUG: 'opt:verify' }, encoding: 'utf8' });
  assert.strictEqual(status, 0, stderr.slice(0, 2000));
}

console.log('ok');
