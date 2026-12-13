const assert = require('node:assert');

const never = () => new Promise(() => {});
const turn = () => new Promise(resolve => setImmediate(resolve));

const makers = {
  await: () => (async () => { await never(); })(),
  then: () => { never().then(() => {}); },
  all: () => { Promise.all([never(), 1]).then(() => {}); },
  race: () => { Promise.race([never(), never()]).then(() => {}); },
  adopt: () => { new Promise(resolve => resolve(never())).then(() => {}); },
};

async function growth(make) {
  let keep = [];
  const round = async () => { keep = []; for (let i = 0; i < 2000; i++) keep.push(make()); await turn(); };
  for (let r = 0; r < 40; r++) await round();
  const before = process.memoryUsage().rss;
  for (let r = 0; r < 160; r++) await round();
  return (process.memoryUsage().rss - before) / 1048576;
}

(async () => {
  for (const [name, make] of Object.entries(makers)) {
    const grown = await growth(make);
    assert.ok(grown < 64, `${name}: abandoned waiters grew memory by ${grown.toFixed(0)} MB`);
  }

  let resumed = 0;
  let release;
  const gate = new Promise(resolve => { release = resolve; });
  const waiters = Array.from({ length: 500 }, async (_, i) => { await gate; resumed += i; });
  for (let r = 0; r < 40; r++) { let junk = []; for (let i = 0; i < 20000; i++) junk.push({ i, s: 'x' + i }); await turn(); }
  release();
  await Promise.all(waiters);
  assert.strictEqual(resumed, 499 * 500 / 2);
  console.log('abandoned promise waiters are collected');
})();
