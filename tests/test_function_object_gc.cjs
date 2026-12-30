const assert = require('node:assert');

const makers = {
  function: () => function named(a) { return a; },
  arrow: () => (a) => a,
  method: () => ({ named(a) { return a; } }).named,
  async: () => async (a) => a,
  class: () => class { constructor(a) { this.a = a; } },
};

function churn(count) {
  const garbage = [];
  for (let i = 0; i < count; i++) garbage[i % 100] = { i };
}

for (const [kind, make] of Object.entries(makers)) {
  for (let round = 0; round < 6; round++) {
    const functions = Array.from({ length: 6000 }, make);
    churn(60000 + round * 37);
    functions.forEach((fn, i) => { fn.tag = i; });
    churn(60000);
    functions.forEach((fn, i) => {
      assert.strictEqual(fn.tag, i, kind);
      assert.strictEqual(fn.length, 1, kind);
    });
  }
}

console.log('ok');
