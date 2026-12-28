export const graphs = {
  two: {
    files: {
      'main.mjs': `
        import { label } from './b.mjs';
        log('main', label);
        export function format(x) { return '[' + x + ']'; }
      `,
      'b.mjs': `
        import { format } from './main.mjs';
        log('b start');
        export const label = format('ready');
        log('b end');
      `,
    },
    expected: [
      'b start',
      'b end',
      'main [ready]',
    ],
  },
  self: {
    files: {
      'main.mjs': `
        log('start', typeof f2, typeof g2, f2(), g2.name);
        import { f as f2, g as g2, default as d } from './main.mjs';
        import * as ns from './main.mjs';
        export function f() { return 77; }
        export default function named() { return 78; }
        function inner() { return 5; }
        export { inner as g };
        log(d(), ns.f(), ns.g());
        export let late = 1; export class K {}
        log(ns.late, typeof ns.K);
      `,
    },
    expected: [
      'start function function 77 inner',
      '78 77 5',
      '1 function',
    ],
  },
  three: {
    files: {
      'main.mjs': `
        import { mid } from './mid.mjs';
        log('main');
        export function top() { return 'top ' + mid(); }
      `,
      'mid.mjs': `
        import { out } from './leaf.mjs';
        log('mid', out);
        export function mid() { return 'mid'; }
      `,
      'leaf.mjs': `
        import { top } from './main.mjs';
        log('leaf', t(top));
        export let out = top();
      `,
    },
    expected: [
      'leaf top mid',
      'mid top mid',
      'main',
    ],
  },
  later: {
    files: {
      'main.mjs': `
        import './p.mjs';
        log('main');
        export function m() { return 'm'; }
      `,
      'p.mjs': `
        import './e.mjs';
        import { m } from './main.mjs';
        log('p', m());
        export function p() { return 'p' + m(); }
      `,
      'e.mjs': `
        import { p } from './p.mjs';
        log('e', t(p));
      `,
    },
    expected: [
      'e pm',
      'p m',
      'main',
    ],
  },
  five: {
    files: {
      'main.mjs': `
        import { f1, v1 } from './m1.mjs';
        log('m0', t(() => f1(3)), t(() => v1));
        export function f0(d) { return d ? '0' + f1(d - 1) : '0'; }
        export let v0 = 0;
        log('m0 end', f1(6));
      `,
      'm1.mjs': `
        import { f2, v2 } from './m2.mjs';
        log('m1', t(() => f2(3)), t(() => v2));
        export function f1(d) { return d ? '1' + f2(d - 1) : '1'; }
        export let v1 = 1;
        log('m1 end', f2(6));
      `,
      'm2.mjs': `
        import { f3, v3 } from './m3.mjs';
        log('m2', t(() => f3(3)), t(() => v3));
        export function f2(d) { return d ? '2' + f3(d - 1) : '2'; }
        export let v2 = 2;
        log('m2 end', f3(6));
      `,
      'm3.mjs': `
        import { f4, v4 } from './m4.mjs';
        log('m3', t(() => f4(3)), t(() => v4));
        export function f3(d) { return d ? '3' + f4(d - 1) : '3'; }
        export let v3 = 3;
        log('m3 end', f4(6));
      `,
      'm4.mjs': `
        import { f0, v0 } from './main.mjs';
        log('m4', t(() => f0(3)), t(() => v0));
        export function f4(d) { return d ? '4' + f0(d - 1) : '4'; }
        export let v4 = 4;
        log('m4 end', f0(6));
      `,
    },
    expected: [
      'm4 0123 ReferenceError: TDZ',
      'm4 end 0123401',
      'm3 4012 4',
      'm3 end 4012340',
      'm2 3401 3',
      'm2 end 3401234',
      'm1 2340 2',
      'm1 end 2340123',
      'm0 1234 1',
      'm0 end 1234012',
    ],
  },
  entry_a: {
    files: {
      'main.mjs': `
        import { a } from './a.mjs';
        log('main', a());
      `,
      'a.mjs': `
        import { b } from './b.mjs';
        log('a', t(b));
        export function a() { return 'a'; }
      `,
      'b.mjs': `
        import { c } from './c.mjs';
        import { a } from './a.mjs';
        log('b', t(c), t(a));
        export function b() { return 'b' + a(); }
      `,
      'c.mjs': `
        import { a } from './a.mjs';
        import { b } from './b.mjs';
        log('c', t(a), t(b));
        export function c() { return 'c' + b(); }
      `,
    },
    expected: [
      'c a ba',
      'b cba a',
      'a ba',
      'main a',
    ],
  },
  entry_b: {
    files: {
      'main.mjs': `
        import { b } from './b.mjs';
        log('main', b());
      `,
      'a.mjs': `
        import { b } from './b.mjs';
        log('a', t(b));
        export function a() { return 'a'; }
      `,
      'b.mjs': `
        import { c } from './c.mjs';
        import { a } from './a.mjs';
        log('b', t(c), t(a));
        export function b() { return 'b' + a(); }
      `,
      'c.mjs': `
        import { a } from './a.mjs';
        import { b } from './b.mjs';
        log('c', t(a), t(b));
        export function c() { return 'c' + b(); }
      `,
    },
    expected: [
      'a ba',
      'c a ba',
      'b cba a',
      'main ba',
    ],
  },
  entry_c: {
    files: {
      'main.mjs': `
        import { c } from './c.mjs';
        log('main', c());
      `,
      'a.mjs': `
        import { b } from './b.mjs';
        log('a', t(b));
        export function a() { return 'a'; }
      `,
      'b.mjs': `
        import { c } from './c.mjs';
        import { a } from './a.mjs';
        log('b', t(c), t(a));
        export function b() { return 'b' + a(); }
      `,
      'c.mjs': `
        import { a } from './a.mjs';
        import { b } from './b.mjs';
        log('c', t(a), t(b));
        export function c() { return 'c' + b(); }
      `,
    },
    expected: [
      'b cba a',
      'a ba',
      'c a ba',
      'main cba',
    ],
  },
  index: {
    files: {
      'main.mjs': `
        import { Widget, helper } from './index.mjs';
        log('main', new Widget().name(), helper(1));
      `,
      'index.mjs': `
        log('index');
        export { helper, default as hd } from './helper.mjs';
        export * from './widget.mjs';
        export * as all from './widget.mjs';
      `,
      'helper.mjs': `
        import { Widget } from './index.mjs';
        import * as idx from './index.mjs';
        log('helper', t(() => typeof Widget), typeof idx);
        export function helper(x) { return '<' + x + '>'; }
        export default function () { return 'anon'; }
        export function build() { return new Widget(); }
      `,
      'widget.mjs': `
        import { helper, hd } from './index.mjs';
        log('widget', t(() => helper('w')), t(hd), hd.name);
        export function made(x) { return helper(x) + '!'; }
        export class Widget { name() { return helper('w'); } }
      `,
    },
    expected: [
      'helper ReferenceError: TDZ object',
      'widget <w> anon default',
      'index',
      'main <w> <1>',
    ],
  },
  index_back: {
    files: {
      'main.mjs': `
        import { one } from './index.mjs';
        log('main', one());
      `,
      'index.mjs': `
        import { x } from './x.mjs';
        export * from './one.mjs';
        log('index', x());
        export function fromIndex() { return 'fi'; }
      `,
      'x.mjs': `
        import { fromIndex, one } from './index.mjs';
        log('x', t(fromIndex));
        export function x() { return 'x' + one(); }
      `,
      'one.mjs': `
        import { fromIndex, renamed } from './index2.mjs';
        log('one', t(fromIndex), t(renamed));
        export function one() { return 'one'; }
      `,
      'index2.mjs': `
        export { fromIndex, fromIndex as renamed } from './index.mjs';
        log('index2');
      `,
    },
    expected: [
      'x fi',
      'index2',
      'one fi fi',
      'index xone',
      'main one',
    ],
  },
  larger: {
    files: {
      'main.mjs': `
        import './first.mjs';
        import { a } from './a.mjs';
        import './last.mjs';
        log('main', a());
      `,
      'first.mjs': `
        import './shared.mjs';
        log('first');
      `,
      'shared.mjs': `
        log('shared');
        export function shared() { return 's'; }
      `,
      'a.mjs': `
        import './pre.mjs';
        import { b } from './b.mjs';
        import { shared } from './shared.mjs';
        import './post.mjs';
        log('a', b());
        export function a() { return 'a' + shared(); }
      `,
      'pre.mjs': `
        log('pre');
      `,
      'post.mjs': `
        import { b } from './b.mjs';
        import { a } from './a.mjs';
        log('post', t(b), t(a));
      `,
      'b.mjs': `
        import { c } from './c.mjs';
        import { shared } from './shared.mjs';
        log('b', t(c));
        export function b() { return 'b' + shared(); }
      `,
      'c.mjs': `
        import './leaf.mjs';
        import { a } from './a.mjs';
        import { b } from './b.mjs';
        log('c', t(a), t(b));
        export function c() { return 'c' + a() + b(); }
      `,
      'leaf.mjs': `
        log('leaf');
      `,
      'last.mjs': `
        import { a } from './a.mjs';
        log('last', a());
      `,
    },
    expected: [
      'shared',
      'first',
      'pre',
      'leaf',
      'c as bs',
      'b casbs',
      'post bs as',
      'a bs',
      'last as',
      'main as',
    ],
  },
  kinds: {
    files: {
      'main.mjs': `
        import './b.mjs';
        log('main');
        export default function def() { return 'def'; }
        export function plain() { return 'plain'; }
        export function* gen() { yield 1; yield 2; }
        export async function later() { return 'later'; }
        export async function* agen() { yield 'ag'; }
        function hidden() { return 'hidden'; }
        export { hidden as shown, hidden as 'a string name', hidden as twice };
        export var v = 'v', { w } = { w: 'w' };
        export let l = 'l';
        export const c = 'c';
        export class K { static s = 1; }
        export const arrow = () => 'arrow';
        export function dup() { return 1; }
      `,
      'b.mjs': `
        import def, { plain, gen, later, agen, shown, twice, v, w, l, c, K, arrow, dup } from './main.mjs';
        import { 'a string name' as str } from './main.mjs';
        import * as ns from './main.mjs';
        log(t(def), t(plain), t(() => [...gen()].join()), t(shown), t(twice), t(str), t(dup), shown === twice, def.name, gen.name, later.name);
        log(t(() => String(v)), t(() => String(w)), t(() => l), t(() => c), t(() => K), t(() => arrow()), t(() => typeof l), t(() => typeof K));
        log(Object.keys({ ...{} }).length, t(() => ns.plain()), t(() => String(ns.v)), t(() => 'l' in ns), Reflect.ownKeys(ns).map(String).join());
        later().then((x) => log('then', x)); agen().next().then((x) => log('ag', x.value));
      `,
    },
    expected: [
      'def plain 1,2 hidden hidden hidden 1 true def gen later',
      'undefined undefined ReferenceError: TDZ ReferenceError: TDZ ReferenceError: TDZ ReferenceError: TDZ ReferenceError: TDZ ReferenceError: TDZ',
      '0 plain undefined true K,a string name,agen,arrow,c,default,dup,gen,l,later,plain,shown,twice,v,w,Symbol(Symbol.toStringTag)',
      'main',
      'then later',
      'ag ag',
    ],
  },
  defaults: {
    files: {
      'main.mjs': `
        import './b.mjs';
        export default function () { return 'anon'; }
        log('main');
      `,
      'b.mjs': `
        import f from './main.mjs';
        import C from './cls.mjs';
        import e from './expr.mjs';
        log('b', t(f), f.name, t(() => typeof C), t(() => typeof e));
      `,
      'cls.mjs': `
        import { probe } from './probe.mjs';
        export default class {}
        log('cls', probe());
      `,
      'expr.mjs': `
        import { probe } from './probe.mjs';
        export default (() => 1);
        log('expr', probe());
      `,
      'probe.mjs': `
        import C from './cls.mjs';
        import e from './expr.mjs';
        log('probe', t(() => typeof C), t(() => typeof e));
        export function probe() { return t(() => typeof C) + '/' + t(() => typeof e); }
      `,
    },
    expected: [
      'expr ReferenceError: TDZ/function',
      'probe ReferenceError: TDZ function',
      'cls function/function',
      'b anon default function function',
      'main',
    ],
  },
  state: {
    files: {
      'main.mjs': `
        import { calls } from './b.mjs';
        log('main', calls, t(() => n), t(total));
        export let n = 5;
        var hidden = 1;
        export function bump() { hidden = (hidden || 0) + 1; return hidden; }
        export function setN(v) { n = v; return n; }
        export function total() { return hidden + ':' + t(() => n) + ':' + typeof K2; }
        function outer() { return inner() + 1; function inner() { return 41; } }
        export { outer };
        class K2 {}
        hidden += 100; log('after', bump(), setN(9), n);
      `,
      'b.mjs': `
        import { bump, setN, total, outer, n } from './main.mjs';
        log('b', bump(), bump(), t(() => setN(1)), t(total), outer(), t(() => n));
        export const calls = bump();
      `,
    },
    expected: [
      'b 1 2 ReferenceError: TDZ ReferenceError: TDZ 42 ReferenceError: TDZ',
      'main 3 ReferenceError: TDZ ReferenceError: TDZ',
      'after 102 9 9',
    ],
  },
  tla_in: {
    files: {
      'main.mjs': `
        import { b } from './b.mjs';
        log('main', b());
        await 1;
        log('main after');
        export function m() { return 'm'; }
      `,
      'b.mjs': `
        import { m } from './main.mjs';
        log('b', t(m));
        await 0;
        log('b after', m());
        export function b() { return 'b'; }
      `,
    },
    expected: [
      'b m',
      'b after m',
      'main b',
      'main after',
    ],
  },
  tla_main: {
    files: {
      'main.mjs': `
        import { b } from './b.mjs';
        log('main', b());
        const v = await Promise.resolve('v');
        log('main', v);
        for (let i = 0; i < 2; i++) { await null; log('loop', i); }
        export function m() { return 'm' + t(() => v); }
      `,
      'b.mjs': `
        import { m } from './main.mjs';
        log('b', t(m));
        export function b() { return 'b'; }
      `,
    },
    expected: [
      'b mReferenceError: TDZ',
      'main b',
      'main v',
      'loop 0',
      'loop 1',
    ],
  },
  tla_leaf: {
    dynamicOnly: true,
    files: {
      'main.mjs': `
        import { b } from './b.mjs';
        import { s } from './s.mjs';
        log('main', b(), s());
        export function m() { return 'm' + b(); }
      `,
      'b.mjs': `
        import { m } from './main.mjs';
        import { tla } from './tla.mjs';
        log('b', t(m), tla);
        export function b() { return 'b'; }
      `,
      'tla.mjs': `
        log('tla');
        await 0; await 0;
        log('tla after');
        export const tla = 't';
      `,
      's.mjs': `
        import { m } from './main.mjs';
        log('s', t(m));
        export function s() { return 's' + m(); }
      `,
    },
    expected: [
      'tla',
      's mb',
      'tla after',
      'b mb t',
      'main b smb',
    ],
  },
  tla_next: {
    dynamicOnly: true,
    files: {
      'main.mjs': `
        import './t1.mjs';
        import { a } from './a.mjs';
        import './t2.mjs';
        log('main', a());
      `,
      't1.mjs': `
        log('t1'); await 0; log('t1 after');
      `,
      't2.mjs': `
        log('t2'); await 0; log('t2 after');
      `,
      'a.mjs': `
        import { b } from './b.mjs';
        log('a', b());
        export function a() { return 'a'; }
      `,
      'b.mjs': `
        import { a } from './a.mjs';
        log('b', t(a));
        export function b() { return 'b'; }
      `,
    },
    expected: [
      't1',
      'b a',
      'a b',
      't2',
      't1 after',
      't2 after',
      'main a',
    ],
  },
  tla_reject: {
    files: {
      'main.mjs': `
        const r = await import('./a.mjs').then(() => 'ok', (e) => e.message);
        log(r);
        log(await import('./a.mjs').then(() => 'ok', (e) => e.message));
        log(await import('./b.mjs').then(() => 'ok', (e) => e.message));
      `,
      'a.mjs': `
        import { b } from './b.mjs';
        log('a', b());
        export function a() { return 'a'; }
      `,
      'b.mjs': `
        import { a } from './a.mjs';
        log('b', t(a));
        await Promise.reject(new Error('boom'));
        export function b() { return 'b'; }
      `,
    },
    expected: [
      'b a',
      'boom',
      'boom',
      'boom',
    ],
  },
  throw_leaf: {
    files: {
      'main.mjs': `
        for (const f of ['a', 'b', 'c', 'b', 'a']) log(f, await import(\`./\${f}.mjs\`).then((m) => 'ok ' + Object.keys(m), (e) => e.message));
      `,
      'a.mjs': `
        import { b } from './b.mjs';
        log('a');
        export function a() { return 'a'; }
      `,
      'b.mjs': `
        import { a } from './a.mjs';
        import './c.mjs';
        log('b', t(a));
        export function b() { return 'b'; }
        throw new Error('from b');
      `,
      'c.mjs': `
        import { a } from './a.mjs';
        log('c', t(a));
        export function c() { return 'c'; }
      `,
    },
    expected: [
      'c a',
      'b a',
      'a from b',
      'b from b',
      'c from b',
      'b from b',
      'a from b',
    ],
  },
  throw_root: {
    files: {
      'main.mjs': `
        for (const f of ['a', 'b', 'out', 'a']) log(f, await import(\`./\${f}.mjs\`).then((m) => 'ok ' + Object.keys(m), (e) => e.message));
      `,
      'a.mjs': `
        import { b } from './b.mjs';
        import './out.mjs';
        log('a', b());
        export function a() { return 'a'; }
        throw new Error('from a');
      `,
      'b.mjs': `
        import { a } from './a.mjs';
        log('b', t(a));
        export function b() { return 'b'; }
      `,
      'out.mjs': `
        log('out');
      `,
    },
    expected: [
      'b a',
      'out',
      'a b',
      'a from a',
      'b from a',
      'out ok ',
      'a from a',
    ],
  },
  dynamic: {
    files: {
      'main.mjs': `
        const p = import('./a.mjs'), q = import('./b.mjs');
        log('asked');
        log((await q).b(), (await p).a());
        import('./main.mjs').then((m) => log(m.own()));
        export function own() { return 'own'; }
      `,
      'a.mjs': `
        import { b } from './b.mjs';
        log('a', b());
        export function a() { return 'a'; }
      `,
      'b.mjs': `
        import { a } from './a.mjs';
        log('b', t(a));
        export const again = import('./a.mjs').then((m) => log('again', m.a()));
        export function b() { return 'b'; }
      `,
    },
    expected: [
      'asked',
      'b a',
      'a b',
      'again a',
      'b a',
      'own',
    ],
  },
  dynamic_mid: {
    files: {
      'main.mjs': `
        import { b } from './b.mjs';
        log('main', b());
        export function m() { return 'm'; }
      `,
      'b.mjs': `
        import { m } from './main.mjs';
        import('./main.mjs').then((n) => log('dyn', n.m()));
        log('b', t(m));
        export function b() { return 'b'; }
      `,
    },
    expected: [
      'b m',
      'main b',
      'dyn m',
    ],
  },
  cjs: {
    files: {
      'main.mjs': `
        import { b } from './b.mjs';
        import c from './c.cjs';
        import data from './d.json' with { type: 'json' };
        import fs from 'node:fs';
        import { join } from 'node:path';
        log('main', b(), c.v, data.v);
        export function m() { return 'm'; }
        export function useCjs() { return c.v; }
        export function useFs() { return typeof fs.readFileSync + join('a', 'b'); }
      `,
      'b.mjs': `
        import { m, useFs, useCjs } from './main.mjs';
        import c from './c.cjs';
        log('b', t(m), t(useFs), t(useCjs), c.v);
        export function b() { return 'b'; }
      `,
      'c.cjs': `
        console.log('cjs'); exports.v = 'cv';
      `,
      'd.json': `
        {"v":"json"}
      `,
    },
    expected: [
      'cjs',
      'b m functiona/b cv cv',
      'main b cv json',
    ],
  },
  siblings: {
    files: {
      'main.mjs': `
        import './x.mjs';
        import './y.mjs';
        import { z } from './z.mjs';
        log('main', z());
        export function m() { return 'm'; }
      `,
      'x.mjs': `
        import { y } from './y.mjs';
        import { m } from './main.mjs';
        log('x', t(y), t(m));
        export function x() { return 'x'; }
      `,
      'y.mjs': `
        import { x } from './x.mjs';
        import { z } from './z.mjs';
        log('y', t(x), t(z));
        export function y() { return 'y' + x() + z(); }
      `,
      'z.mjs': `
        import { x } from './x.mjs';
        import { y } from './y.mjs';
        log('z', t(x), t(y));
        export function z() { return 'z'; }
      `,
    },
    expected: [
      'z x yxz',
      'y x z',
      'x yxz m',
      'main z',
    ],
  },
  eval: {
    files: {
      'main.mjs': `
        import { b } from './b.mjs';
        log('main', b, t(() => eval('typeof m + n')));
        export let n = 1;
        export function m() { return eval('typeof n2'); }
        export var n2 = 3;
        export function look() { return t(() => eval('n')); }
      `,
      'b.mjs': `
        import { m, look } from './main.mjs';
        export const b = 'b';
        log('b', t(m), look());
      `,
    },
    expected: [
      'b undefined ReferenceError: TDZ',
      'main b ReferenceError: TDZ',
    ],
  },
};
