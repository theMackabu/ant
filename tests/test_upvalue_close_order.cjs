const assert = require('node:assert');

// Keep many outer VM captures alive while short interpreted calls return and
// close block captures. Mutating the outer cells must remain visible.
const count = 128;
const names = Array.from({ length: count }, (_, i) => `cell${i}`);
const make = Function(`
  let ${names.map((name, i) => `${name}=${i}`).join(',')};
  const readOuter = () => [${names.join(',')}];
  function visit(value, fail) {
    let result;
    for (let i = 0; i < 2; i++) {
      let local = +value + i;
      result = () => local;
      if (fail) throw result;
    }
    return result;
  }
  let last;
  for (let i = 0; i < 400; i++) {
    +i;
    last = visit(i, false);
    try { visit(i, true); } catch (read) {
      if (read() !== i) throw new Error('throw closed the wrong capture');
    }
    cell0 = i;
    if (readOuter()[0] !== i || last() !== i + 1) throw new Error('capture changed');
  }
  return [readOuter, last];
`);
const [readOuter, last] = make();
assert.deepStrictEqual(readOuter(), [399, ...Array.from({ length: count - 1 }, (_, i) => i + 1)]);
assert.strictEqual(last(), 400);

// Reuse a block's stack slots while readers and writers from earlier
// iterations are still live. Leave a gap between the two groups of captures.
const wide = Array.from({ length: 256 }, (_, i) => `v${i}`);
const keep = [...wide.slice(192).reverse(), ...wide.slice(0, 64).reverse()];
const makePairs = Function(`
  let ${wide.map((v, i) => `${v}=${i}`).join(',')};
  const anchors = () => [${keep.join(',')}];
  const pairs = [];
  for (let i = 0; i < 4; i++) {
    let x = i;
    pairs.push([() => v0 + v64 + v128 + x, () => ++x]);
  }
  v0 = anchors()[0];
  v64++; v128++;
  return pairs;
`);
for (const [i, [read, bump]] of makePairs().entries()) {
  assert.strictEqual(read(), 255 + 65 + 129 + i);
  assert.strictEqual(bump(), i + 1);
  assert.strictEqual(read(), 255 + 65 + 129 + i + 1);
}

// Two activations reuse the same VM stack addresses while their escaped
// closures must continue to see different mutable cells.
const wideGenerator = Function(`return function* (seed) {
  let ${names.map((name, i) => `${name}=seed+${i}`).join(',')};
  const read = () => [${[...names].reverse().join(',')}];
  yield read;
  cell0 += 7;
  return () => cell0;
}`)();
const first = wideGenerator(10), second = wideGenerator(100);
const readFirst = first.next().value, readSecond = second.next().value;
assert.strictEqual(second.next().value(), 107);
assert.strictEqual(first.next().value(), 17);
assert.strictEqual(readFirst().pop(), 17);
assert.strictEqual(readSecond().pop(), 107);

// Resume a suspended activation while its caller has live captures, then close
// its inner block and finally return its own escaped closure.
function* suspended(seed) {
  let state = seed;
  const read = () => state;
  yield read;
  for (let i = 0; i < 3; i++) {
    let block = state + i;
    yield () => block;
  }
  state += 10;
  return read;
}
function caller(seed) {
  let outer = seed;
  const read = () => outer;
  const iter = suspended(seed);
  const inner = iter.next().value;
  const blocks = [iter.next().value, iter.next().value, iter.next().value];
  const final = iter.next();
  outer += 100;
  assert.strictEqual(read(), seed + 100);
  assert.strictEqual(inner(), seed + 10);
  assert.strictEqual(final.value(), seed + 10);
  assert.strictEqual(final.done, true);
  assert.deepStrictEqual(blocks.map(fn => fn()), [seed, seed + 1, seed + 2]);
}
for (let i = 0; i < 300; i++) caller(i);
console.log('upvalue close order: ok');
