const assert = require('node:assert');
const { spawnSync } = require('node:child_process');

const children = {
  workers: `
    const { Worker } = require('node:worker_threads');
    (async () => {
      for (let i = 0; i < 6; i++) {
        const w = new Worker(\`
          const never = () => new Promise(() => {});
          const keep = [];
          const spin = () => {
            for (let i = 0; i < 500; i++) { const p = never(); if (i & 1) keep.push(p); (async () => { await p; })(); }
            let junk = [];
            for (let i = 0; i < 20000; i++) junk.push({ i });
            setImmediate(spin);
          };
          spin();
          require('node:worker_threads').parentPort.postMessage('up');
        \`, { eval: true });
        await new Promise(resolve => w.once('message', resolve));
        await new Promise(resolve => setTimeout(resolve, 40 + i * 10));
        await w.terminate();
      }
      console.log('done');
    })();
  `,
  contexts: `
    const vm = require('node:vm');
    let total = 0;
    for (let i = 0; i < 120; i++) {
      const ctx = vm.createContext({ out: [] }, { microtaskMode: 'afterEvaluate' });
      vm.runInContext('for (let i = 0; i < 100; i++) { const p = new Promise(() => {}); (async () => { out.push(1); await p; out.push(2); })(); } (async () => { await 1; out.push(3); })()', ctx);
      total += ctx.out.length;
      if (i % 20 === 0) { let junk = []; for (let k = 0; k < 100000; k++) junk.push({ k }); }
    }
    if (total !== 120 * 101) throw new Error('wrong total ' + total);
    console.log('done');
  `,
  exit: `
    const never = () => new Promise(() => {});
    globalThis.keep = [];
    for (let r = 0; r < 30; r++) {
      for (let i = 0; i < 2000; i++) { const p = never(); if (r > 25) keep.push(p); (async () => { await p; })(); }
      let junk = [];
      for (let i = 0; i < 40000; i++) junk.push({ i });
    }
    setImmediate(() => {
      for (let i = 0; i < 2000; i++) (async () => { await never(); })();
      console.log('done');
      process.exit(0);
    });
  `,
  topLevelAwait: `
    console.log('done');
    await new Promise(() => {});
    console.log('resumed');
  `,
};

const base = { ...process.env };
delete base.ANT_DEBUG;

for (const debug of ['', 'gc:lazy-always']) {
  for (const [name, source] of Object.entries(children)) {
    const flag = name === 'topLevelAwait' ? ['--input-type=module', '-e'] : ['-e'];
    const result = spawnSync(process.execPath, [...flag, source], {
      encoding: 'utf8',
      env: { ...base, ANT_DEBUG: debug, NO_COLOR: '1' },
      timeout: 240000,
    });
    assert.strictEqual(result.signal, null, `${name} ${debug}: ${result.stderr.slice(-2000)}`);
    assert.strictEqual(result.stdout, 'done\n', `${name} ${debug}: ${result.stderr.slice(-2000)}`);
    if (name !== 'topLevelAwait') assert.strictEqual(result.status, 0, `${name} ${debug}: ${result.stderr.slice(-2000)}`);
  }
}

console.log('promise waiter lifetimes ok');
