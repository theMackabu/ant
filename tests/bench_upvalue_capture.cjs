// Run with --jitless to time the interpreter's open-upvalue lookup.
const assert = require('node:assert/strict');
const count = 800;
const stride = 35;
const locals = Array.from({ length: count * stride }, (_, i) => `v${i}`).join(',');
const frame = `var ${locals}; v0 = 0;`;

function captures(spacing, descending) {
  const group = Array.from({ length: count }, (_, i) => `() => ++v${i * spacing}`);
  return `[${(descending ? group.reverse() : group).join(',')}]`;
}

function benchmark(name, body, check) {
  const run = new Function(frame + body);
  for (let i = 0; i < 3; i++) check(run());
  const samples = [];
  for (let sample = 0; sample < 5; sample++) {
    let result;
    const start = performance.now();
    for (let i = 0; i < 25; i++) result = run();
    samples.push(performance.now() - start);
    check(result);
  }
  samples.sort((a, b) => a - b);
  console.log(`${name}: ${samples[2].toFixed(2)} ms for 25 calls`);
}

for (const spacing of [1, stride]) {
  benchmark(`descending, stride ${spacing}`, `return ${captures(spacing, true)};`, readers => {
    assert.equal(readers[count - 1](), 1);
  });
}

const ascending = captures(stride, false);
const writers = Array.from({ length: count }, (_, i) => `value => v${i * stride} = value`);
benchmark('sparse ascending recapture', `return [[${writers}], ${ascending}];`, ([set, increment]) => {
  for (let i = 0; i < count; i++) set[i](i);
  for (let i = 0; i < count; i++) assert.equal(increment[i](), i + 1);
});

const block = Array.from({ length: 40 }, (_, i) => `b${i}`);
benchmark('per-iteration block close', `
  const outer = ${ascending};
  let last, sum = 0;
  for (let i = 0; i < 100; i++) {
    let local = i;
    {
      let ${block.map(name => `${name} = i`).join(',')};
      const inner = [${block.map(name => `() => ${name}`).join(',')}];
      last = () => ++local;
      sum += last() + inner.length;
    }
  }
  return [outer, last, sum];
`, ([outer, last, sum]) => {
  assert.equal(outer[0](), 1);
  assert.equal(last(), 101);
  assert.equal(sum, 5050 + 100 * block.length);
});
