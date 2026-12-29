const assert = require('node:assert');

const step = () => Promise.resolve();
const poll = async (n) => {
  await step();
  if (n % 4 === 1) throw new Error('busy');
  return n;
};
let closed = 0;
const source = () => ({
  i: 0,
  [Symbol.iterator]() { return this; },
  next() { return { value: this.i, done: this.i++ >= 6 }; },
  return() { closed++; return {}; },
});

const cases = {
  async breakBefore(stop) { let d = 0; for (let n = 0; n < 6; n++) { try { if (n === stop) break; await poll(n); d++; } catch { d += 10; } } return d; },
  async continueBefore(stop) { let d = 0; for (let n = 0; n < 6; n++) { try { if (n === stop) continue; await poll(n); d++; } catch { d += 10; } } return d; },
  async breakAfter(stop) { let d = 0; for (let n = 0; n < 6; n++) { try { await poll(n); d++; if (n === stop) break; } catch { d += 10; } } return d; },
  async returnBefore(stop) { let d = 0; for (let n = 0; n < 6; n++) { try { if (n === stop) return d; await poll(n); d++; } catch { d += 10; } } return d; },
  async throwBefore(stop) { let d = 0; for (let n = 0; n < 6; n++) { try { if (n === stop) throw 0; await poll(n); d++; } catch { d += 10; } } return d; },
  async whileLoop(stop) { let d = 0, n = 0; while (true) { const k = n++; try { if (k >= 6 || k === stop) break; await poll(k); d++; } catch { await step(); d += 10; } } return d; },
  async doLoop(stop) { let d = 0, n = 0; do { try { if (n === stop) continue; await poll(n); d++; } catch { d += 10; } } while (++n < 6); return d; },
  async ofLoop(stop) { let d = 0; for (const n of source()) { try { if (n === stop) break; await poll(n); d++; } catch { d += 10; } } return d; },
  async inLoop(stop) { let d = 0; for (const n in [0, 0, 0, 0, 0, 0]) { try { if (+n === stop) break; await poll(+n); d++; } catch { d += 10; } } return d; },
  async labelled(stop) { let d = 0; outer: for (let n = 0; n < 6; n++) { for (let k = 0; k < 2; k++) { try { if (n === stop) continue outer; if (n === stop + 1) break outer; await poll(n); d++; } catch { d += 10; } } } return d; },
  async block(stop) { let d = 0; for (let n = 0; n < 6; n++) { try { inner: { if (n === stop) break inner; d++; } await poll(n); d++; } catch { d += 10; } } return d; },
  async switched(stop) { let d = 0; for (let n = 0; n < 6; n++) { try { switch (n) { case stop: continue; case 2: d++; break; } await poll(n); d++; } catch { d += 10; } } return d; },
  async withFinally(stop) { let d = 0; for (let n = 0; n < 6; n++) { try { if (n === stop) break; await poll(n); d++; } catch { d += 10; } finally { d += 100; } } return d; },
  async finallyOnly(stop) { let d = 0; for (let n = 0; n < 6; n++) { try { try { if (n === stop) break; await poll(n); d++; } finally { d += 100; } } catch { d += 10; } } return d; },
  async nested(stop) { let d = 0; for (let n = 0; n < 6; n++) { try { try { if (n === stop) break; await poll(n); } catch { d += 1000; await poll(n); } d++; } catch { d += 10; } } return d; },
  async innerFirst(stop) { let d = 0; for (let n = 0; n < 6; n++) { try { try { if (n === stop) continue; d++; } catch { d += 1000; } await poll(n); d++; } catch { d += 10; } } return d; },
  async inCatch(stop) { let d = 0; for (let n = 0; n < 6; n++) { try { if (n === stop) break; try { null.x; } catch { await poll(n); } d++; } catch { d += 10; } } return d; },
  async keepsValue(stop) { let seen = 0; for (let n = 0; n < 6; n++) { let last = n; try { if (n === stop) break; last = 50; last = await poll(n); } catch { seen += last; } } return seen; },
  async disposes(stop) { let d = 0; for (let n = 0; n < 6; n++) { try { using held = { [Symbol.dispose]() { d += 100; } }; if (n === stop) break; await poll(n); d++; } catch { d += 10; } } return d; },
};

const expected = {
  breakBefore: [24, 12], continueBefore: [24, 23], breakAfter: [24, 13], returnBefore: [24, 12],
  throwBefore: [24, 33], whileLoop: [24, 12], doLoop: [24, 23], ofLoop: [24, 12], inLoop: [24, 12],
  labelled: [48, 24], block: [30, 29], switched: [25, 24], withFinally: [624, 412], finallyOnly: [624, 412],
  nested: [2024, 1012], innerFirst: [30, 28], inCatch: [24, 12], keepsValue: [100, 50], disposes: [624, 412],
};

(async () => {
  for (const [name, run] of Object.entries(cases)) for (let r = 0; r < 3200; r++) {
    const stop = r % 5 === 2 ? 3 : 9;
    let result;
    try { result = await run(stop); } catch (error) { result = `escaped: ${error.message}`; }
    assert.strictEqual(result, expected[name][stop === 9 ? 0 : 1], `${name}, call ${r}, stop ${stop}`);
  }
  assert.strictEqual(closed, 3200 / 5);
  console.log('ok');
})();
