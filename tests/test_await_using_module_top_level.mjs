import assert from 'node:assert';

const log = [];
const resource = (name) => ({ async [Symbol.asyncDispose]() { log.push('dispose ' + name); } });

{
  await using block = resource('block');
  void block;
  log.push('block body');
}

for (let i = 0; i < 2; i++) {
  await using looped = resource('loop' + i);
  void looped;
}

for (const x of [1]) {
  await using inner = resource('of' + x);
  void inner;
}

{ await using nothing = null; void nothing; }

assert.deepStrictEqual(log, ['block body', 'dispose block', 'dispose loop0', 'dispose loop1', 'dispose of1']);

for (const source of [
  '{ await using a = null; }',
  'for (await using x of []) {}',
  'for (await using x = null; false;) {}',
  'function* g() { await using a = null; }',
]) assert.throws(() => new Function(source), SyntaxError);

for (const source of [
  'async function f() { { await using a = null; } }',
  'async () => { await using a = null; }',
  'function f() { async function g() { await using a = null; } }',
]) new Function(source);

console.log('ok');
