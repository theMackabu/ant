const assert = require('node:assert');

const iterable = (...items) => ({ [Symbol.iterator]: () => items[Symbol.iterator]() });
const failing = { get [Symbol.iterator]() { throw new EvalError('mine'); } };

const makers = {
  Headers: (init) => new Headers(init),
  Request: (init) => new Request('http://localhost/', { headers: init }).headers,
  Response: (init) => new Response(null, { headers: init }).headers,
  URLSearchParams: (init) => new URLSearchParams(init),
};

for (const [name, make] of Object.entries(makers)) {
  const check = (init, expected) => assert.deepStrictEqual([...make(init)], expected, name);

  check([['a', '1'], ['b', '2']], [['a', '1'], ['b', '2']]);
  check(new Map([['a', '1'], ['b', '2']]), [['a', '1'], ['b', '2']]);
  check([new Set(['a', '1']), iterable('b', '2')], [['a', '1'], ['b', '2']]);
  check(iterable(['a', '1'], new Map([['b', 0]]).entries().next().value), [['a', '1'], ['b', '0']]);
  check((function* () { yield ['a', '1']; })(), [['a', '1']]);
  check(new URLSearchParams('a=1&b=2'), [['a', '1'], ['b', '2']]);
  check(new Headers({ a: '1' }).entries(), [['a', '1']]);
  check({ a: '1' }, [['a', '1']]);
  check([], []);

  const growing = [['a', { toString: () => (growing.push(['b', '2']), '1') }]];
  check(growing, [['a', '1'], ['b', '2']]);

  for (const pair of [['a'], ['a', '1', '2'], 'ab', 5, null, {}, new Set(['a']), iterable('a', '1', '2'), ['a', Symbol('s')]]) {
    assert.throws(() => make([pair]), TypeError, name);
    assert.throws(() => make(iterable(pair)), TypeError, name);
  }
  assert.throws(() => make(failing), EvalError, name);
  assert.throws(() => make([failing]), EvalError, name);
  if (name === 'URLSearchParams') continue;
  check([new (class extends Array { *[Symbol.iterator]() { yield 'a'; yield '1'; } })(5)], [['a', '1']]);
  for (const init of [null, 5, 'ab']) assert.throws(() => make(init), TypeError, name);
}

console.log('ok');
