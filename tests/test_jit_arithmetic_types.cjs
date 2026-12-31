const assert = require('node:assert');

const values = {
  number: () => 7, half: () => 0.5, yes: () => true, no: () => false, nul: () => null, undef: () => undefined,
  text: () => 'a', digits: () => '12', empty: () => '', big: () => 3n, symbol: () => Symbol('s'),
  object: () => ({}), array: () => [1, 2], date: () => new Date(5), value: () => ({ valueOf: () => 4, toString: () => 'no' }),
  string: () => ({ toString: () => 'str' }), bigValue: () => ({ valueOf: () => 2n }), broken: () => ({ valueOf() { throw new RangeError('valueOf'); } }),
};
const binary = ['+', '-', '*', '/', '%', '&', '|', '^', '<<', '>>', '>>>', '<', '<=', '>', '>='];
const attempt = (run) => {
  try {
    const result = run();
    return `${typeof result} ${Object.is(result, -0) ? '-0' : String(result)}`;
  } catch (error) {
    return error.name;
  }
};

let checked = 0;
const check = (body, left, right) => {
  const cold = attempt(() => new Function('l', 'r', `return ${body};`)(left, right));
  const hot = new Function('l', 'r', 'n', `let x; for (let i = 0; i < n; i++) x = ${body}; return x;`);
  const warm = new Function('l', 'r', `return ${body};`);
  for (let i = 0; i < 300; i++) warm(i, 2);
  for (let i = 0; i < 3; i++) assert.strictEqual(attempt(() => hot(left, right, 600)), cold, body);
  for (let i = 0; i < 3; i++) assert.strictEqual(attempt(() => warm(left, right)), cold, body);
  checked++;
};

for (const left of Object.values(values)) {
  for (const right of Object.values(values)) for (const op of binary) check(`l ${op} r`, left(), right());
  for (const op of ['+', '-', '~']) check(`${op}l`, left(), 0);
}
assert.strictEqual(checked, 18 * 18 * 15 + 18 * 3);

for (const right of Object.values(values)) {
  for (const op of binary) {
    for (const known of ['!l', '(l > 3)', 'true', 'false', 'null', 'undefined']) {
      check(`${known} ${op} r`, 5, right());
      check(`r ${op} ${known}`, 5, right());
      check(`${known} ${op} (r === l)`, 5, right());
    }
  }
}
for (const known of ['!l', '(l > 3)', 'true', 'false', 'null', 'undefined']) for (const op of ['+', '-', '~']) check(`${op}${known}`, 5, 0);

function becomesText(n, at, text) {
  let sum = 0;
  for (let i = 0; i < n; i++) {
    if (i === at) sum = text;
    if (i > at + 2) return sum;
    sum = sum + (i > 3);
  }
}
for (let i = 0; i < 5; i++) assert.strictEqual(becomesText(5000, 4000, 'a'), 'atruetruetrue');
assert.strictEqual(becomesText(5000, 4000, 2n ** 70n + ''), '1180591620717411303424truetruetrue');
assert.throws(() => becomesText(5000, 4000, 1n), TypeError);

assert.strictEqual('a' + true, 'atrue');
assert.strictEqual(null + 'a', 'nulla');
assert.strictEqual(true + true, 2);
assert.ok(Number.isNaN(1 + undefined));

function count(limit, n) {
  let above = 0;
  for (let i = 0; i < n; i++) above += i > limit;
  return above;
}
for (let i = 0; i < 5; i++) assert.strictEqual(count(3, 5000), 4996);

const order = [];
const noisy = (name, result) => ({ valueOf() { order.push(name); if (result instanceof Error) throw result; return result; } });
function add(left, right, n) {
  let kept = 'before';
  for (let i = 0; i < n; i++) {
    try {
      kept = 'in ' + i;
      left + right;
    } catch (error) {
      if (kept !== 'in ' + i) throw new Error('lost a local');
      order.push(error.message);
    }
  }
}
for (const n of [1, 3000]) {
  order.length = 0;
  add(noisy('left', 1), noisy('right', new Error('stop')), n);
  assert.strictEqual(order.length, n * 3);
  assert.deepStrictEqual(order.slice(-3), ['left', 'right', 'stop']);
}

function older(left, right, n) {
  let kept = 0, thrown = 0;
  for (let i = 0; i < n; i++) {
    try {
      if (left < right) kept++;
      if (left >= right) kept--;
    } catch { thrown++; }
  }
  return [kept, thrown];
}
for (let i = 0; i < 3; i++) {
  assert.deepStrictEqual(older(new Date(5), new Date(9), 2000), [2000, 0]);
  assert.deepStrictEqual(older(noisy('left', 1), noisy('right', new Error('stop')), 2000), [0, 2000]);
}

function addLocal(value, n) {
  let sum = 1, caught = 0;
  for (let i = 0; i < n; i++) {
    try { sum += value; } catch { caught++; }
  }
  return [sum, caught];
}
for (let i = 0; i < 3; i++) {
  assert.deepStrictEqual(addLocal(noisy('local', new Error('stop')), 2000), [1, 2000]);
  assert.deepStrictEqual(addLocal(true, 2000), [2001, 0]);
}

function captured(n) {
  let sum = 0;
  const change = { valueOf() { sum = 100; return 1; } };
  for (let i = 0; i < n; i++) sum = sum + change;
  return [sum, () => sum];
}
for (let i = 0; i < 3; i++) assert.strictEqual(captured(2000)[0], 2000);

const updates = {
  post: (sign) => `let v = l; const old = v${sign}; seen = [old, v];`,
  pre: (sign) => `let v = l; const now = ${sign}v; seen = [now, v];`,
  loop: (sign) => `let v = l; for (let k = l, stop = 0; stop < 3; k${sign}) { stop++; v = k; } seen = [v];`,
  captured: (sign) => `let v = l; const get = () => v; v${sign}; seen = [get(), v];`,
  property: (sign) => `const o = { v: l }; const old = o.v${sign}; seen = [old, o.v];`,
};
const text = (seen) => seen.map((value) => `${typeof value} ${Object.is(value, -0) ? '-0' : String(value)}`).join();
for (const [name, build] of Object.entries(updates)) {
  for (const sign of ['++', '--']) {
    const run = (n) => new Function('l', 'n', `let seen; for (let i = 0; i < n; i++) { ${build(sign)} } return seen;`);
    for (const value of Object.values(values)) {
      const cold = attempt(() => text(run(1)(value(), 1))), hot = run(1);
      for (let i = 0; i < 3; i++) assert.strictEqual(attempt(() => text(hot(value(), 1500))), cold, name + sign);
    }
  }
}

function countBig(from, to) {
  let sum = 0n, steps = 0;
  for (let i = from; i < to; i++) { sum += i; steps++; }
  return [sum, steps];
}
for (let i = 0; i < 5; i++) assert.deepStrictEqual(countBig(0n, 3000n), [4498500n, 3000]);
assert.throws(() => countBig(0, 3000), TypeError);

function changing(value, n) {
  let v = 0;
  const seen = [];
  for (let i = 0; i < n; i++) {
    if (i === n - 3) v = value;
    v++;
    if (i >= n - 3) seen.push(v);
  }
  return seen;
}
for (let i = 0; i < 3; i++) {
  assert.deepStrictEqual(changing(5n, 2000), [6n, 7n, 8n]);
  assert.deepStrictEqual(changing('5', 2000), [6, 7, 8]);
  assert.deepStrictEqual(changing(true, 2000), [2, 3, 4]);
  assert.deepStrictEqual(changing(null, 2000), [1, 2, 3]);
  assert.deepStrictEqual(changing(0, 2000), [1, 2, 3]);
}

function keepsValue(value, n) {
  let v = value, caught = 0;
  for (let i = 0; i < n; i++) {
    try { v++; } catch { caught++; }
    try { -v; } catch { caught++; }
  }
  return [v === value, caught];
}
for (let i = 0; i < 3; i++) assert.deepStrictEqual(keepsValue(noisy('value', new Error('stop')), 2000), [true, 4000]);

{
  const plus = (a, b) => a + b;
  const addends = ['true', 'false', 'null', 'undefined', 'i > 3', 'i % 3 ? true : i', 'i % 5 ? 1 : null', 'i * 0.5'];
  const late = ['true', '"x"', '{ valueOf: () => 2 }', '[3]', '{ valueOf() { converted++; return true; } }'];
  const shapes = {
    local: ['n += v;', ''],
    used: ['last = (n += v) + n;', ''],
    captured: ['n += v;', 'const read = () => n; n = read();'],
    mixed: ['n += v; n++; if (i % 50 === 0) n = 7;', ''],
  };
  for (const [name, [step, capture]] of Object.entries(shapes)) for (const start of ['7', '0.5', '-0', 'null', 'true']) for (const addend of addends) for (const end of late) {
    const run = (rounds, body) => new Function('plus', `
      let n = ${start}, last = 0, converted = 0; ${capture}
      for (let i = 0; i < ${rounds}; i++) { const v = i < ${rounds} - 3 ? ${addend} : ${end}; ${body} }
      return [n, last, converted];
    `)(plus);
    for (const rounds of [150, 1500]) assert.deepStrictEqual(run(rounds, step), run(rounds, step.replace('n += v', 'n = plus(n, v)')), `${name} ${start} ${addend} ${end} ${rounds}`);
  }
}

if (process.versions.ant && !process.env.ANT_DEBUG) {
  const { spawnSync } = require('node:child_process');
  const { status, stderr } = spawnSync(process.execPath, [__filename], { env: { ...process.env, ANT_DEBUG: 'opt:off' }, encoding: 'utf8' });
  assert.strictEqual(status, 0, stderr.slice(0, 2000));
}

console.log('ok');
