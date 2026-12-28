import assert from 'node:assert';
import fn, { again, swap } from './fixtures/esm-default/own-name.mjs';
import * as ns from './fixtures/esm-default/own-name.mjs';
import arrow from './fixtures/esm-default/arrow.mjs';
import async_ from './fixtures/esm-default/async.mjs';
import classExpression from './fixtures/esm-default/class-expression.mjs';
import class_ from './fixtures/esm-default/class.mjs';
import expression from './fixtures/esm-default/expression.mjs';
import function_ from './fixtures/esm-default/function.mjs';
import generator from './fixtures/esm-default/generator.mjs';
import named from './fixtures/esm-default/named.mjs';
import static_ from './fixtures/esm-default/static.mjs';
import self from './test_esm_default_function.mjs';

export default function factorial(n) { return n < 2 ? 1 : n * factorial(n - 1); }

assert.strictEqual(fn, again);
assert.strictEqual(fn, ns.default);
assert.strictEqual(fn.mark, 1);
assert.strictEqual(fn(), 'function');
assert.strictEqual(swap(2), 2);
assert.deepStrictEqual([fn, again, ns.default], [2, 2, 2]);

assert.deepStrictEqual(
  [arrow, async_, classExpression, class_, expression, function_, generator].map((value) => value.name),
  new Array(7).fill('default'),
);
assert.strictEqual(named.name, 'q');
assert.strictEqual(typeof static_.name, 'function');
assert.strictEqual(self, factorial);
assert.strictEqual(self(5), 120);
console.log('ok');
