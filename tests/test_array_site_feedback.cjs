const assert = require('node:assert');

const COUNT = 4000;

function reaches3() {
  const a = [];
  for (let i = 0; i < 3; i++) a.push(i);
  return a;
}

function reaches8() {
  const a = [];
  for (let i = 0; i < 8; i++) a.push(i);
  return a;
}

function reaches12() {
  const a = [];
  for (let i = 0; i < 12; i++) a.push(i);
  return a;
}

function reaches20() {
  const a = [];
  for (let i = 0; i < 20; i++) a.push(i);
  return a;
}

function reachesLater(size) {
  const a = [];
  for (let i = 0; i < size; i++) a.push(i);
  return a;
}

function batch(size, count, keep) {
  for (let i = 0; i < count; i++) keep.push(reachesLater(size));
}

const kept = [];

function tenThenMore(extra) {
  const a = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9];
  for (let i = 0; i < extra; i++) a.push(i);
  return a;
}

function largeBatch(extra, count, keep) {
  for (let i = 0; i < count; i++) keep.push(tenThenMore(extra));
}

function objectBytesPerArray(make) {
  for (let i = 0; i < 8; i++) make();
  const keep = new Array(COUNT);
  const before = Ant.stats().alloc;
  for (let i = 0; i < COUNT; i++) keep[i] = make();
  const after = Ant.stats().alloc;
  kept.push([keep, make]);
  return (after.objects - before.objects) / (after.objectCount - before.objectCount);
}

function phaseChange(smallBytes) {
  const keep = [];
  for (let i = 0; i < 50; i++) batch(2, 100, keep);
  const before = Ant.stats().alloc;
  batch(2, 100, keep);
  batch(20, 200, keep);
  const after = Ant.stats().alloc;
  kept.push([keep.slice(-200), () => reachesLater(20)]);
  return (after.objects - before.objects - 100 * smallBytes) / (after.objectCount - before.objectCount - 100);
}

function fourNamed() {
  return [];
}

function assignedNamed() {
  return [];
}

function definedNamed() {
  return [];
}

function threeNamed() {
  return [];
}

function growDecorated(make, decorate) {
  const a = make();
  const names = decorate(a);
  for (let i = 0; i < 20; i++) a.push(i * 2);
  const expected = [...Array.from({ length: 20 }, (_, i) => String(i)), 'length', ...names];
  assert.deepStrictEqual(Object.getOwnPropertyNames(a).sort(), expected.sort());
  for (let i = 0; i < 20; i++) assert.strictEqual(a[i], i * 2);
  const clone = structuredClone(a);
  for (const name of Object.getOwnPropertyNames(clone)) assert.ok(name in a, `structuredClone invented ${name}`);
  assert.strictEqual(JSON.stringify(a), JSON.stringify(Array.from({ length: 20 }, (_, i) => i * 2)));
  return a;
}

const four = growDecorated(fourNamed, a => {
  a.p0 = 'a';
  a.p1 = 'b';
  a.p2 = 'c';
  a.p3 = 'd';
  return ['p0', 'p1', 'p2', 'p3'];
});
assert.deepStrictEqual([four.p0, four.p1, four.p2, four.p3], ['a', 'b', 'c', 'd']);

const assigned = growDecorated(assignedNamed, a => {
  Object.assign(a, { ...{ q0: 1, q1: 2 }, q2: 3, q3: 4 });
  return ['q0', 'q1', 'q2', 'q3'];
});
assert.deepStrictEqual([assigned.q0, assigned.q1, assigned.q2, assigned.q3], [1, 2, 3, 4]);

const defined = growDecorated(definedNamed, a => {
  a.r0 = 0;
  a.r1 = 1;
  Object.setPrototypeOf(a, Object.create(Array.prototype));
  a.r2 = 2;
  Object.defineProperty(a, 'r3', { get() { return 'getter'; }, enumerable: true, configurable: true });
  return ['r0', 'r1', 'r2', 'r3'];
});
assert.deepStrictEqual([defined.r0, defined.r1, defined.r2, defined.r3], [0, 1, 2, 'getter']);

const three = growDecorated(threeNamed, a => {
  a.s0 = 's0';
  a.s1 = 's1';
  a.s2 = 's2';
  return ['s0', 's1', 's2'];
});
assert.deepStrictEqual([three.s0, three.s1, three.s2], ['s0', 's1', 's2']);

function largeOutgrown(largeBytes) {
  const keep = [];
  const unsited = [];
  for (let i = 0; i < 50; i++) largeBatch(2, 100, keep);
  const before = Ant.stats().alloc;
  for (let i = 0; i < 200; i++) {
    largeBatch(10, 10, keep);
    for (let k = 0; k < 10; k++) unsited.push(new Array());
  }
  const after = Ant.stats().alloc;
  kept.push([keep.slice(-2000), () => tenThenMore(10)]);
  const unsitedCount = unsited.length;
  return (after.objects - before.objects - unsitedCount * largeBytes) / (after.objectCount - before.objectCount - unsitedCount);
}

const [b20, b12, b8, b3] = [reaches20, reaches12, reaches8, reaches3].map(objectBytesPerArray);
const [bFour, bAssigned, bDefined, bThree] = [fourNamed, assignedNamed, definedNamed, threeNamed].map(objectBytesPerArray);
const later = phaseChange(b3);
const outgrown = largeOutgrown(b12);
for (const [arrays, make] of kept) {
  const expected = make();
  for (const array of arrays) assert.deepStrictEqual(array, expected);
}

const report = `3:${b3} 8:${b8} 12:${b12} 20:${b20} later:${later} outgrown:${outgrown} named4:${bFour}/${bAssigned}/${bDefined} named3:${bThree} bytes per array`;

if (!process.env.ANT_GC_STRESS) {
  assert.ok(b3 < b8 && b8 < b12, `each site should size its arrays by how far they grow: ${report}`);
  assert.ok(b20 < b3, `a site whose arrays always outgrow inline storage should stop allocating an inline element area: ${report}`);
  assert.ok(later < b20 + (b3 - b20) / 8, `compiled code for a site whose arrays start outgrowing inline storage should stop allocating an inline element area: ${report}`);
  assert.ok(outgrown < b20 + (b12 - b20) / 16, `compiled code for a large site whose arrays start outgrowing it should switch to external storage: ${report}`);
  for (const bytes of [bFour, bAssigned, bDefined])
    assert.ok(bytes < (b3 + b8) / 2, `an array that took its fourth named property no longer reports growth to its site: ${report}`);
  assert.ok(bThree < b20 + (b3 - b20) / 8, `an array with three named properties still reports growth to its site: ${report}`);
}

console.log('ok', report);
