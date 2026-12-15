const assert = require('node:assert');

const never = () => new Promise(() => {});
const turn = () => new Promise(resolve => setImmediate(resolve));

async function churn(rounds = 12) {
  for (let r = 0; r < rounds; r++) {
    let junk = [];
    for (let i = 0; i < 60000; i++) junk.push({ i, s: 'x' + i, a: [i] });
    junk = null;
    await turn();
  }
}

const cases = {
  async asyncGeneratorAfterAbandon() {
    const gens = [], reads = [];
    for (let i = 0; i < 1200; i++) {
      let local = i;
      const g = (async function* () { const pad = [i, i + 1]; reads.push(() => ++local + pad.length - 2); yield i; await never(); yield -1; })();
      gens.push(g);
      const first = await g.next();
      assert.strictEqual(first.value, i);
      g.next();
    }
    await churn();
    let pendingOk = 0;
    for (let i = 0; i < gens.length; i += 7) {
      let settled = false;
      gens[i].next().then(() => { settled = true; });
      gens[i].return(5).then(() => { settled = true; });
      await turn();
      if (!settled) pendingOk++;
      assert.strictEqual(reads[i](), i + 1);
    }
    await churn(10);
    for (let i = 0; i < gens.length; i += 7) assert.strictEqual(reads[i](), i + 2);
    return pendingOk === Math.ceil(gens.length / 7);
  },
  async forAwaitAbandonThenTouchIterator() {
    const its = [];
    for (let i = 0; i < 1200; i++) {
      const it = { n: 0, [Symbol.asyncIterator]() { return this; }, next() { this.n++; return never(); }, return() { this.n = -1; return Promise.resolve({ done: true }); } };
      (async () => { for await (const _ of it) {} })();
      its.push(it);
    }
    await churn();
    return its.every(it => it.n === 1);
  },
  async resultPromiseStaysUsable() {
    const results = [];
    for (let i = 0; i < 1200; i++) results.push((async () => { await never(); return i; })());
    await churn();
    let fired = 0;
    for (const r of results) r.then(() => fired++, () => fired++);
    await churn(5);
    return fired === 0 && results.every(r => r instanceof Promise);
  },
  async waitersOnLivePromiseAcrossGenerations() {
    let release; const gate = new Promise(r => { release = r; });
    let sum = 0; const waiters = [];
    for (let i = 0; i < 1500; i++) waiters.push((async () => { const o = { i, pad: 'p'.repeat(30) }; await gate; sum += o.i; const again = await gate; return o.pad.length + (again === 'go' ? 0 : 1); })());
    await churn(40);
    release('go');
    const lens = await Promise.all(waiters);
    return sum === 1499 * 1500 / 2 && lens.every(l => l === 30);
  },
  async nestedAsyncChainAbandoned() {
    const outer = [];
    const leaf = async i => { const big = new Array(50).fill(i); await never(); return big; };
    const mid = async i => { try { return await leaf(i); } finally { globalThis.__ran = true; } };
    for (let i = 0; i < 1200; i++) outer.push(mid(i));
    await churn();
    return globalThis.__ran === undefined;
  },
  async weakRefTargetWithWaiter() {
    const refs = []; let cleaned = 0;
    const reg = new FinalizationRegistry(() => { cleaned++; });
    for (let i = 0; i < 1000; i++) { const p = never(); reg.register(p, i); refs.push(new WeakRef(p)); (async () => { await p; })(); }
    let alive = refs.length;
    for (let round = 0; round < 40 && alive === refs.length; round++) {
      await churn(5);
      alive = refs.filter(r => r.deref() !== undefined).length;
    }
    return alive < refs.length && refs.every(r => r.deref() === undefined || r.deref() instanceof Promise);
  },
  async reusedWaiterAwaitsLivePromiseNext() {
    let ok = 0;
    for (let round = 0; round < 60; round++) {
      const fs = [];
      for (let i = 0; i < 500; i++) fs.push((async () => { const v = await new Promise(r => setImmediate(() => r(i))); const w = await Promise.resolve(v + 1); return w; })());
      for (let i = 0; i < 500; i++) (async () => { await never(); })();
      const out = await Promise.all(fs);
      if (out.every((v, i) => v === i + 1)) ok++;
    }
    return ok === 60;
  },
  async queuedReturnBehindLiveAwait() {
    let release;
    const gate = new Promise(resolve => { release = resolve; });
    const nexts = [], returns = [];
    for (let i = 0; i < 1000; i++) {
      const g = (async function* () { const v = await gate; yield v + i; })();
      nexts.push(g.next());
      returns.push(g.return(-i));
    }
    await churn();
    release(10);
    const first = await Promise.all(nexts);
    const second = await Promise.all(returns);
    return first.every((r, i) => r.value === 10 + i && r.done === false) && second.every((r, i) => r.value === -i && r.done === true);
  },
  async queuedRequestsBehindAbandonedAwait() {
    let settled = 0;
    const gens = [];
    for (let i = 0; i < 1000; i++) {
      const g = (async function* () { await never(); yield i; })();
      g.next().then(() => { settled++; }, () => { settled++; });
      g.return(i).then(() => { settled++; }, () => { settled++; });
      gens.push(g);
    }
    await churn();
    return settled === 0 && gens.length === 1000;
  },
  async raceLosersAndAllSettled() {
    let ok = 0;
    for (let i = 0; i < 1200; i++) { const v = await Promise.race([never(), Promise.resolve(i), never()]); if (v === i) ok++; }
    await churn(5);
    const r = await Promise.allSettled([Promise.resolve(1), Promise.reject(new Error('x'))]);
    return ok === 1200 && r.length === 2;
  },
  async deepClosureGraph() {
    const readers = [];
    for (let i = 0; i < 1500; i++) {
      await (async () => { let a = i, b = { v: i * 2 }, c = [i, i, i]; readers.push(() => (a++, b.v + c.length + a)); (async () => { const inner = () => a + b.v; readers.push(inner); await never(); })(); })();
    }
    await churn(30);
    let good = 0;
    for (let k = 0; k < readers.length; k += 2) { const i = k / 2; const got = readers[k](); const inner = readers[k + 1](); if (got === i * 2 + 3 + i + 1 && inner === i + 1 + i * 2) good++; }
    return good === 1500;
  },
};

async function child() {
  for (const [name, run] of Object.entries(cases)) {
    const result = await run();
    assert.notStrictEqual(result, false, name);
  }
  console.log('ok');
}

if (process.argv[2] === 'child') {
  child().then(() => process.exit(0), error => { console.error(error); process.exit(1); });
} else {
  const { spawnSync } = require('node:child_process');
  const base = { ...process.env };
  delete base.ANT_DEBUG;

  for (const [debug, args] of [['', []], ['gc:lazy-always', []], ['gc:lazy-always', ['--jitless']], ['gc:lazy-always opt:off', []]]) {
    const result = spawnSync(process.execPath, [...args, __filename, 'child'], {
      encoding: 'utf8',
      env: { ...base, ANT_DEBUG: debug, NO_COLOR: '1' },
      timeout: 480000,
    });
    assert.strictEqual(result.status, 0, `${debug} ${args.join(' ')}: ${result.stdout}${result.stderr.slice(-4000)}`);
    assert.strictEqual(result.stdout, 'ok\n', `${debug} ${args.join(' ')}`);
  }

  console.log('abandoned waiter edge cases ok');
}
