const assert = require('node:assert');

if (process.versions.ant && !process.env.ANT_DEBUG) {
  const { spawnSync } = require('node:child_process');
  const { status, stderr } = spawnSync(process.execPath, [__filename], { env: { ...process.env, ANT_DEBUG: 'opt:force' }, encoding: 'utf8' });
  assert.strictEqual(status, 0, stderr.slice(0, 2000));
}

const divisor = { value: 0 };
const forms = {
  stored: (n) => { let a = 0, c = 1; for (let i = 0; i < n; i++) { c %= 0; c++; a = !c; } return a; },
  counted: (n) => { let a = 0, c = 1; for (let i = 0; i < n; i++) { c %= divisor.value; c++; a += !c; } return a === n; },
  branched: (n) => { let a = 0, c = 1; for (let i = 0; i < n; i++) { c %= divisor.value; c++; if (!c) a++; } return a === n; },
  subtracted: (n) => { let a = 0, c = 1; for (let i = 0; i < n; i++) { c %= divisor.value; c -= 1; a = !c; } return a; },
  late: (n) => { let a = 0, c = 1; for (let i = 0; i < n; i++) { c %= i < n - 5 ? 7 : 0; c++; a = !c; } return a; },
  twice: (n) => { let a = 0, c = 1; for (let i = 0; i < n; i++) { c %= 0; c++; a = !!c; } return !a; },
  zero: (n) => { let a = 0, c = 1; for (let i = 0; i < n; i++) { c %= 1; a = !c; c++; } return a; },
};
for (const [name, form] of Object.entries(forms)) for (const rounds of [10, 3000, 3000, 60000]) assert.strictEqual(form(rounds), true, `${name} ${rounds}`);

const equalsZero = (n) => { let a = 0, c = 1; for (let i = 0; i < n; i++) { c %= 0; c++; a = c === 0; } return a; };
for (const rounds of [10, 3000, 3000, 60000]) assert.strictEqual(equalsZero(rounds), false);

console.log('ok');
