const assert = require('node:assert');
const vm = require('node:vm');

const sources = {
  sloppy: '(function () { return arguments; })',
  strict: '(function () { "use strict"; return arguments; })',
  mapped: '(function (a) { a = 1; return arguments; })',
  arrow: '(function () { return (() => arguments)(); })',
};

function world(evaluate) {
  const functions = Object.fromEntries(Object.entries(sources).map(([name, source]) => [name, evaluate(source)]));
  return { proto: evaluate('Object.prototype'), functions };
}

const contexts = [0, 1].map(() => vm.createContext({}));
const [first, second] = contexts.map((context) => world((source) => vm.runInContext(source, context)));
const main = world((source) => (0, eval)(source));
const thrower = (object) => Object.getOwnPropertyDescriptor(object, 'callee').get;

for (const { proto, functions } of [first, main, second, first, main]) {
  for (const [name, make] of Object.entries(functions)) {
    for (let i = 0; i < 3000; i++) make(i);
    assert.strictEqual(Object.getPrototypeOf(make(1)), proto, name);
  }
  assert.strictEqual(thrower(functions.strict()), thrower(functions.strict()));
}
assert.notStrictEqual(thrower(main.functions.strict()), thrower(first.functions.strict()));
assert.notStrictEqual(thrower(first.functions.strict()), thrower(second.functions.strict()));

[main, first, second].forEach(({ proto }, i) => Object.defineProperty(proto, 5, { value: `world ${i}`, configurable: true }));
[main, first, second].forEach(({ proto, functions }, i) => {
  for (const make of Object.values(functions)) assert.strictEqual(make(1)[5], `world ${i}`);
  delete proto[5];
});
console.log('ok');
