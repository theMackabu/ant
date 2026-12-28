import assert from 'node:assert';

const count = 24, names = Array.from({ length: count }, (_, i) => `v${i}`);
const pick = [(x) => x, (x) => x ?? null, (x) => (x === undefined ? null : x)];
const touch = [(x) => x, (x) => x || 0];
let sink = 0;

const plant = new Function('pick', 'touch', `return function plant(victim, rounds) {
  ${names.map((name, i) => `const ${name} = pick[${i} % 3](victim);`).join('\n  ')}
  let seen = 0;
  for (let i = 0; i < rounds; i++) seen += touch[i & 1](i);
  return ${names.map((name) => `(touch[seen & 1](1), ${name} === victim ? 1 : 0)`).join(' + ')};
};`)(pick, touch);

const hold = new Function('pick', 'touch', `return function hold(rounds, value) {
  let kept = null, seen = 0;
  for (let i = 0; i < rounds; i++) {
    kept = { i, previous: i % 50 ? kept : null };
    seen += touch[i & 1](kept.i & 1);
  }
  ${names.map((name, i) => `const ${name} = pick[${i} % 3](value);`).join('\n  ')}
  for (let i = 0; i < 2; i++) seen += touch[i & 1](i);
  return seen + ${names.map((name) => `(touch[seen & 1](1), ${name} === value ? 1 : 0)`).join(' + ')};
};`)(pick, touch);

function warm() {
  const object = {};
  for (let i = 0; i < 6000; i++) sink += plant(object, 3) + hold(3, object);
}
function make() { return new WeakRef({ big: new Array(10).fill(0) }); }
const turn = () => new Promise((resolve) => setImmediate(resolve));
function call(f, a, b) { sink += f(a, b); }

warm();
let survivors = 0;
for (let round = 0; round < 6; round++) {
  const ref = make();
  await turn();
  call(plant, ref.deref(), 3);
  await turn();
  call(hold, 600000, 1);
  await turn();
  if (ref.deref()) survivors++;
}
assert.ok(survivors <= 1, `${survivors} of 6 dead objects survived collections inside a compiled function`);
console.log('ok', sink > 0);
