const assert = require('node:assert');

const updates = { times: 'c *= i ? true : i', minus: 'c -= i ? "2" : i', plus: 'c += i ? true : i', compared: 'c *= i > 2' };
const results = { sum: '(STEP) + b', sumBefore: 'b + (STEP)', difference: '(STEP) - b', product: '(STEP) * b' };

for (const [update, step] of Object.entries(updates)) for (const [result, expression] of Object.entries(results)) for (const b of [1, 3, 0.5]) {
  const build = (body) => new Function('on', `
    let last = 0;
    function run(n) {
      let b = ${b}, c = 0;
      for (let i = 0; i < n; i++) { c += b; if (on) { ${body} } else { c |= i; } }
      return c;
    }
    return (n) => [run(n), last];
  `)(1e300);
  const compiled = build(`last = ${expression.replace('STEP', step)};`);
  const reference = build(`eval(""); ${step}; last = ${expression.replace('STEP', 'c')};`);
  for (const rounds of [1500, 1501, 1502]) assert.deepStrictEqual(compiled(rounds), reference(rounds), `${update} ${result} ${b} ${rounds}`);
}

if (process.versions.ant && !process.env.ANT_DEBUG) {
  const { spawnSync } = require('node:child_process');
  const { status, stderr } = spawnSync(process.execPath, [__filename], { env: { ...process.env, ANT_DEBUG: 'opt:off' }, encoding: 'utf8' });
  assert.strictEqual(status, 0, stderr.slice(0, 2000));
}

console.log('ok');
