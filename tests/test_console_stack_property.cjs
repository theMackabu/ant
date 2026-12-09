const assert = require('node:assert');
const { spawnSync } = require('node:child_process');

function run(source) {
  const result = spawnSync(process.execPath, ['-e', source], { encoding: 'utf8', env: { ...process.env, NO_COLOR: '1' } });
  if (result.error) throw result.error;
  return result;
}

const plain = [
  ["console.log({ stack: 'x\\n  at y', a: 1 })", "{ stack: 'x\\n  at y', a: 1 }"],
  ["console.log({ stack: '', a: 1 })", "{ stack: '', a: 1 }"],
  ["console.log('%s', 'a', { stack: 's' })", "a { stack: 's' }"],
  ["console.log(new Proxy({ stack: 'p' }, {}))", "Proxy({ stack: 'p' })"],
  ["console.log(Object.create(Error.prototype))", '[Error]'],
];

for (const [source, expected] of plain) {
  const result = run(source);
  assert.equal(result.status, 0, result.stderr);
  assert.equal(result.stdout.trim(), expected, source);
}

const getter = run("let calls = 0; const o = { a: 1 }; Object.defineProperty(o, 'stack', { get() { calls++; return 's'; } }); console.log(o); console.log(calls);");
assert.equal(getter.status, 0, getter.stderr);
assert.equal(getter.stdout.trim(), '{ a: 1 }\n0');

const errors = [
  "console.log(new Error('boom'))",
  "class E extends Error {}; console.log(new E('boom'))",
  "console.log(Object.create(new Error('boom')))",
  "console.log([Object.create(new Error('boom'))])",
];

for (const source of errors) {
  const result = run(source);
  assert.equal(result.status, 0, result.stderr);
  assert.match(result.stdout, /Error\]?: boom\n\s+at /, source);
}

const thrown = run("throw Object.create(new Error('boom'))");
assert.notEqual(thrown.status, 0);
assert.match(thrown.stderr, /Error: boom/);

console.log('console stack property ok');
