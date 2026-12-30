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

console.log('ok');
