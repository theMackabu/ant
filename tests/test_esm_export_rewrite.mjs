import assert from 'node:assert';
import * as self from './test_esm_export_rewrite.mjs';

export let assigned = 'first';
export let looped = 'first';
export let destructured = 'first';
export function declared() { return 'first'; }
export default function fallback() { return 'first'; }
export function fixed(n) { return n < 2 ? n : fixed(n - 1) + fixed(n - 2); }

const readers = {
  assigned: () => assigned,
  looped: () => looped,
  destructured: () => destructured,
  declared: () => declared,
  default: () => fallback,
};
const writers = {
  assigned: (value) => { assigned = value; },
  looped: (value) => { for (looped of [value]); },
  destructured: (value) => { [destructured] = [value]; },
  declared: (value) => { declared = value; },
  default: (value) => { fallback = value; },
};

function read(reader, rounds) {
  let last;
  for (let i = 0; i < rounds; i++) last = reader();
  return last;
}

for (const [name, reader] of Object.entries(readers)) {
  const original = self[name];
  for (let i = 0; i < 200; i++) assert.strictEqual(read(reader, 1000), original, name);
  writers[name]('second');
  assert.deepStrictEqual([read(reader, 1000), self[name]], ['second', 'second'], name);
}
for (let i = 0; i < 20; i++) assert.strictEqual(fixed(15), 610);
console.log('ok');
