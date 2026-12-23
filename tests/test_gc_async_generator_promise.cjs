const assert = require('node:assert');

const COUNT = 30000;
let release;
const gate = new Promise(resolve => { release = resolve; });

async function* waiting(p) {
  await gate;
  yield p;
}

async function* yielding(p) {
  yield p;
}

function churn(n) {
  let keep = null;
  for (let i = 0; i < n; i++) keep = { i, list: [i] };
  return keep;
}

function start(make) {
  const seen = new Uint8Array(COUNT);
  for (let i = 0; i < COUNT; i++) {
    make({ i }).next().then(r => { seen[r.value.i]++; });
    if (i % 7 === 0) churn(i % 61);
  }
  churn(200000);
  return seen;
}

const held = start(waiting);
const ticked = start(yielding);

setTimeout(() => {
  churn(200000);
  release();
  setTimeout(() => {
    for (const seen of [held, ticked]) assert.strictEqual(seen.reduce((lost, n) => lost + (n !== 1), 0), 0);
    console.log('ok');
  }, 20);
}, 1);
