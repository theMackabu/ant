const assert = require('node:assert');

function child() {
  const never = () => new Promise(() => {});
  const closures = [];

  async function counter(start, out) {
    let x = start;
    const pad = [start, start + 1, start + 2];
    out.f = () => ++x + pad.length - 3;
    await never();
    return x;
  }

  async function withArguments(start, out) {
    let x = arguments[0];
    out.f = () => ++x;
    for await (const _ of { [Symbol.asyncIterator]: () => ({ next: never }) }) x = -1;
  }

  for (let i = 0; i < 20000; i++) {
    const entry = { base: i * 10, calls: 0, f: null };
    (i & 1 ? withArguments : counter)(i * 10, entry);
    closures.push(entry);
  }

  let junk = null;
  for (let round = 0; round < 30; round++) {
    for (let i = 0; i < 200000; i++) junk = { round, i, next: (i & 3) ? junk : null };
    junk = null;

    for (let k = 0; k < closures.length; k += 97) {
      const entry = closures[k];
      entry.calls++;
      const got = entry.f();
      if (got !== entry.base + entry.calls) throw new Error(`closure ${k} read ${got}, expected ${entry.base + entry.calls} in round ${round}`);
    }
  }

  console.log('ok');
}

if (process.argv[2] === 'child') {
  child();
} else {
  const { spawnSync } = require('node:child_process');
  const base = { ...process.env };
  delete base.ANT_DEBUG;

  for (const [debug, args] of [['', []], ['gc:lazy-always', []], ['gc:lazy-always', ['--jitless']], ['gc:lazy-always opt:off', []]]) {
    const result = spawnSync(process.execPath, [...args, __filename, 'child'], {
      encoding: 'utf8',
      env: { ...base, ANT_DEBUG: debug, NO_COLOR: '1' },
      timeout: 240000,
    });
    assert.strictEqual(result.status, 0, `${debug} ${args.join(' ')}: ${result.stdout}${result.stderr.slice(-4000)}`);
    assert.strictEqual(result.stdout, 'ok\n', `${debug} ${args.join(' ')}`);
  }
}
