const assert = require('node:assert');

const WINDOW = 2048n;
const MASK = (1n << 22n) - 1n;
const COUNT = 16000;

function collect(clustered) {
  const keys = [];
  for (let i = 0; keys.length < COUNT; i++) {
    const key = 'k' + i.toString(36);
    if (clustered && (Ant.raw.hash(key) & MASK) >= WINDOW) continue;
    keys.push(key);
  }
  return keys;
}

function build(keys) {
  return '{' + keys.map(key => JSON.stringify(key) + ':1').join(',') + '}';
}

function measure(text) {
  let best = Infinity;
  for (let round = 0; round < 3; round++) {
    const start = performance.now();
    const parsed = JSON.parse(text);
    best = Math.min(best, performance.now() - start);
    assert.strictEqual(Object.keys(parsed).length, COUNT);
  }
  return best;
}

assert.strictEqual(Ant.raw.hash('abc'), Ant.raw.hash('abc'));
assert.strictEqual(typeof Ant.raw.hash('abc'), 'bigint');

function fillMap(keys) {
  let best = Infinity;
  for (let round = 0; round < 3; round++) {
    const start = performance.now();
    const map = new Map();
    for (const key of keys) map.set(key, 1);
    best = Math.min(best, performance.now() - start);
    assert.strictEqual(map.size, COUNT);
  }
  return best;
}

const plainKeys = collect(false);
const clusteredKeys = collect(true);

const plainTime = measure(build(plainKeys));
const clusteredTime = measure(build(clusteredKeys));
const plainMapTime = fillMap(plainKeys);
const clusteredMapTime = fillMap(clusteredKeys);

assert.ok(
  clusteredTime < plainTime * 10 + 20,
  `keys chosen against the public hash key parsed in ${clusteredTime.toFixed(1)} ms, ordinary keys in ${plainTime.toFixed(1)} ms`
);
assert.ok(
  clusteredMapTime < plainMapTime * 10 + 20,
  `Map inserts of those keys took ${clusteredMapTime.toFixed(1)} ms, ordinary keys ${plainMapTime.toFixed(1)} ms`
);

console.log('ok');
