const assert = require('node:assert/strict');
const { Worker, isMainThread, parentPort, workerData } = require('node:worker_threads');

function show(v) {
  if (typeof v === 'number') return Object.is(v, -0) ? '-0' : String(v);
  if (typeof v === 'string') return JSON.stringify(v);
  if (Array.isArray(v)) return '[' + v.map(show).join(',') + ']';
  if (v && typeof v === 'object') {
    const keys = Object.keys(v).sort();
    return '{' + keys.map(k => JSON.stringify(k) + ':' + show(v[k])).join(',') + '}';
  }
  return String(v);
}

function workerLoop(n) {
  let s = 0;
  for (let i = 0; i < n; i++) s = (s + (i * 3) + (i & 7)) | 0;
  return s;
}

function workerSpin(seed) {
  let x = seed | 0;
  while (x >= 0) x = (x + 1) & 0x3fffffff;
  return x;
}

if (!isMainThread) {
  if (workerData === 'spin') {
    const warmed = workerLoop(50000);
    parentPort.postMessage({ warmed });
    workerSpin(0);
  }
  process.exit(0);
}

function optChainField(o) {
  return o?.x;
}

function optChainElem(o, idx, onEval) {
  return o?.[onEval(idx)];
}

function runOptionalChaining() {
  let evals = 0;
  const bump = i => { evals++; return i; };
  const shapes = [];
  for (let i = 0; i < 8; i++) {
    const o = {};
    o['k' + i] = i;
    o.x = i * 10 + 1;
    shapes.push(o);
  }
  const protoGetter = Object.create({ get x() { return 77; } });
  const dense = [10, 20, 30, 40];
  const sparse = [];
  sparse[2] = 99;

  let sum = 0;
  for (let i = 0; i < 1500; i++) {
    const r = i % 11 === 0 ? null
      : i % 11 === 1 ? undefined
      : i % 11 === 2 ? protoGetter
      : shapes[i % shapes.length];
    const v = optChainField(r);
    if (v !== undefined) sum += v;

    const e = i % 5 === 0 ? null
      : i % 5 === 1 ? undefined
      : i % 5 === 2 ? dense
      : i % 5 === 3 ? sparse
      : 'abcd';
    const ev = optChainElem(e, i & 3, bump);
    if (typeof ev === 'number') sum += ev;
    else if (typeof ev === 'string') sum += ev.charCodeAt(0);
  }
  return [sum, evals];
}

function readOwn(o) { return o.val; }
function writeOwn(o, v) { o.val = v; return o.val; }
function readProto(o) { return o.inherited; }

function SplayNode(k) { this.key = k; }
SplayNode.prototype.left = null;
SplayNode.prototype.right = null;
function linkNode(parent, child, dir) {
  if (dir) parent.right = child;
  else parent.left = child;
  return parent.left ? parent.left.key : parent.right ? parent.right.key : -1;
}

function runPropertyFeedback() {
  const objs = [];
  for (let i = 0; i < 9; i++) {
    const o = {};
    o['tag' + i] = i;
    o.val = i + 1;
    objs.push(o);
  }
  let getterHits = 0;
  const withAccessor = {
    _v: 5,
    get val() { getterHits++; return this._v; },
    set val(x) { this._v = x + 1; },
  };
  const proto = { inherited: 10 };
  const child = Object.create(proto);
  const unrelatedProto = {};

  let total = 0;
  for (let i = 0; i < 2000; i++) {
    if (i % 100 === 50) unrelatedProto['bump' + i] = i;
    if (i === 1200) proto.inherited = 42;
    const o = i % 13 === 0 ? withAccessor : objs[i % objs.length];
    total += readOwn(o);
    total += writeOwn(o, (i & 15) + 1);
    total += readProto(child);
  }

  let splaySum = 0;
  for (let i = 0; i < 2000; i++) {
    const p = new SplayNode(i);
    const c = new SplayNode(i + 1);
    if (i % 7 === 0) p.extra = 1;
    splaySum += linkNode(p, c, i & 1);
    splaySum += linkNode(p, null, (i & 1) ^ 1);
  }
  return [total, getterHits, splaySum];
}

function makeClass(init) {
  function Ctor() { return this.initialize.apply(this, arguments); }
  Ctor.prototype.initialize = init;
  return Ctor;
}

const Classes = Array.from({ length: 8 }, (_, k) =>
  makeClass(function (a, b) { this.v = a * (k + 1) + b; })
);
const MonoClass = Classes[0];

function constructPoly(C, a, b) { return new C(a, b).v; }
function constructMono(a, b) { return new MonoClass(a, b).v; }

function runPolymorphicCalls() {
  let sum = 0;
  for (let i = 0; i < 1500; i++) {
    sum += constructPoly(Classes[i % Classes.length], i & 7, i & 3);
  }
  for (let i = 0; i < 1500; i++) {
    sum += constructMono(i & 7, i & 3);
  }
  return sum;
}

function buildAccessorObj(seed) {
  let captured = seed;
  const obj = {
    get y() { return captured * 2; },
    set x(v) { captured += v; },
  };
  obj.x = 3;
  return obj.y + captured;
}

function spreadAndRest(src) {
  const { skip, ...rest } = src;
  const merged = { a: 1, ...rest, b: skip ?? 0 };
  return merged;
}

function deleteSloppy(obj) {
  const before = obj.a;
  const ok = delete obj.a;
  return [before, ok, 'a' in obj, obj.a];
}

function deleteStrict(obj) {
  'use strict';
  return delete obj.locked;
}

function runNativeLowering() {
  let accSum = 0;
  for (let i = 0; i < 1200; i++) accSum += buildAccessorObj(i & 15);

  const sym = Symbol('s');
  let order = [];
  const src = {};
  Object.defineProperty(src, 'hidden', { value: 99, enumerable: false });
  Object.defineProperty(src, 'g', { enumerable: true, get() { order.push('g'); return 7; } });
  src.skip = 5;
  src.keep = 12;
  src[sym] = 33;

  let lastMerged;
  for (let i = 0; i < 1200; i++) {
    order = [];
    lastMerged = spreadAndRest(src);
  }
  const spreadNull = { a: 1, ...null, ...undefined, b: 2 };

  const delResults = [];
  for (let i = 0; i < 1200; i++) {
    const o = { a: i, b: 2 };
    const r = deleteSloppy(o);
    if (i === 1199) delResults.push(r);
  }
  const locked = {};
  Object.defineProperty(locked, 'a', { value: 9, configurable: false });
  Object.defineProperty(locked, 'locked', { value: 9, configurable: false });
  delResults.push(deleteSloppy(locked));
  let strictThrew = '';
  for (let i = 0; i < 1200; i++) {
    try { deleteStrict(locked); } catch (e) { strictThrew = e.name; }
  }
  return [accSum, order.length, lastMerged, lastMerged[sym], spreadNull, delResults, strictThrew];
}

function numOverflow(n, start) {
  let a = start | 0;
  for (let i = 0; i < n; i++) {
    a = (a * 7 + 35) | 0;
  }
  let x = start;
  let y = x * 1000000000;
  let z = y + 1000000000;
  let w = z - 2000000000;
  return [a, y, z, w, -0 * start];
}

function runNumericOverflow() {
  const samples = [];
  for (let i = 0; i < 1200; i++) {
    const r = numOverflow(10, i - 5);
    if (i === 0 || i === 5 || i === 6 || i === 1199) samples.push(r);
  }
  return samples;
}

async function runWorkerCheck() {
  const w = new Worker(__filename, { workerData: 'spin' });
  const msg = await new Promise((resolve, reject) => {
    w.once('message', resolve);
    w.once('error', reject);
  });
  await new Promise(r => setTimeout(r, 15));
  const t0 = Date.now();
  const code = await w.terminate();
  const elapsed = Date.now() - t0;
  assert.equal(code, 1, 'worker.terminate() should exit spinning opt loop with code 1');
  assert.ok(elapsed < 5000, `worker.terminate() took too long (${elapsed} ms)`);
  return msg.warmed;
}

async function child() {
  const workerWarmed = await runWorkerCheck();
  console.log('worker', show(workerWarmed));
  console.log('optional', show(runOptionalChaining()));
  console.log('property', show(runPropertyFeedback()));
  console.log('calls', show(runPolymorphicCalls()));
  console.log('lowering', show(runNativeLowering()));
  console.log('numeric', show(runNumericOverflow()));
}

if (process.argv[2] === 'child') {
  child().catch(e => { console.error(e); process.exit(1); });
} else {
  const { spawnSync } = require('node:child_process');
  const base = { ...process.env };
  delete base.ANT_DEBUG;
  const run = (env, args = []) => spawnSync(process.execPath, [...args, __filename, 'child'], {
    encoding: 'utf8',
    env: { ...base, ...env, NO_COLOR: '1' },
    timeout: 60000,
    maxBuffer: 16 * 1024 * 1024,
  });

  const interp = run({}, ['--jitless']);
  assert.equal(interp.status, 0, interp.stdout + interp.stderr);

  const tier = (process.arch === 'arm64' || process.arch === 'x64') &&
    (process.platform === 'darwin' || process.platform === 'linux');

  for (const [name, debug] of [
    ['default', 'dump/vm:op-warn'],
    ['verify', 'opt:verify dump/vm:op-warn'],
    ['off', 'opt:off dump/vm:op-warn'],
  ]) {
    const res = run({ ANT_DEBUG: debug });
    assert.equal(res.status, 0, `${name}: ${res.error || res.stdout + res.stderr}`);
    assert.equal(res.stdout, interp.stdout, `${name}: output differs from --jitless`);
    assert.doesNotMatch(res.stderr, /codegen-failed func=/, `${name}: codegen failed`);

    if (tier && (name === 'default' || name === 'verify')) {
      for (const fn of [
        'workerLoop',
        'workerSpin',
        'optChainField',
        'optChainElem',
        'readOwn',
        'writeOwn',
        'linkNode',
        'constructMono',
        'buildAccessorObj',
        'spreadAndRest',
        'deleteSloppy',
        'numOverflow',
      ]) {
        assert.match(res.stderr, new RegExp(`jit: opt compiled func=${fn} `), `${name}: ${fn} must compile on opt`);
        assert.doesNotMatch(res.stderr, new RegExp(`^jit: compiled func=${fn} `, 'm'), `${name}: ${fn} must not fall back to template JIT`);
      }
    }
    console.log(`PASS opt tiering and lowering ${name}`);
  }
  console.log('ok');
}
