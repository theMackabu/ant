const assert = require('node:assert');

const STATEMENTS = 600;

function source(kind) {
  const lines = ['return function big(o, arr, x, on) {', '  let s = x | 0;'];
  lines.push(kind === 'if' ? '  if (on) {' : '  while (on--) {');
  for (let i = 0; i < STATEMENTS; i++)
    lines.push(`    s = (s + o.a + o.b + arr[${i % 8}] + (o.c | 0) + ${i}) | 0; if (s > ${i * 7}) s = (s - o.d) | 0;`);
  lines.push('  }', '  return s;', '};');
  return lines.join('\n');
}

function reference(o, arr, x, rounds) {
  let s = x | 0;
  while (rounds--) {
    for (let i = 0; i < STATEMENTS; i++) {
      s = (s + o.a + o.b + arr[i % 8] + (o.c | 0) + i) | 0;
      if (s > i * 7) s = (s - o.d) | 0;
    }
  }
  return s;
}

const arr = [1, 2, 3, 4, 5, 6, 7, 8];
const o = { a: 1, b: 2, c: 3, d: 4 };

for (const kind of ['if', 'while']) {
  const big = new Function(source(kind))();
  for (let i = 0; i < 400; i++) {
    const on = kind === 'if' ? i % 2 : i % 3;
    assert.strictEqual(big(o, arr, i, on), reference(o, arr, i, on), `${kind} call ${i} on=${on}`);
  }
}

console.log('PASS jit long branches');
