import assert from 'node:assert';
import { inspect } from 'node:util';
import * as ns from './test_esm_namespace_uninitialized.mjs';
import * as index from './fixtures/esm-namespace-index.mjs';

const uninitialized = (read) => assert.throws(read, ReferenceError);
const names = ['Class', 'constant', 'default', 'variable'];

for (const [object, keys] of [[ns, names], [index, ['Class', 'renamed']]]) {
  for (const key of keys) {
    uninitialized(() => object[key]);
    uninitialized(() => Object.getOwnPropertyDescriptor(object, key));
    uninitialized(() => Object.hasOwn(object, key));
    uninitialized(() => Object.prototype.hasOwnProperty.call(object, key));
    uninitialized(() => Object.prototype.propertyIsEnumerable.call(object, key));
    assert.strictEqual(key in object, true);
    assert.strictEqual(Reflect.has(object, key), true);
    assert.strictEqual(Reflect.set(object, key, 1), false);
    assert.strictEqual(Reflect.deleteProperty(object, key), false);
    assert.throws(() => { object[key] = 1; }, TypeError);
    assert.throws(() => { delete object[key]; }, TypeError);
  }
  uninitialized(() => Object.keys(object));
  uninitialized(() => Object.values(object));
  uninitialized(() => Object.entries(object));
  uninitialized(() => Object.assign({}, object));
  uninitialized(() => ({ ...object }));
  uninitialized(() => JSON.stringify(object));
  uninitialized(() => Object.isFrozen(object));
  uninitialized(() => Object.isSealed(object));
  uninitialized(() => { for (const key in object) assert.fail(key); });
  assert.strictEqual(Object.hasOwn(object, 'missing'), false);
  assert.strictEqual(object.missing, undefined);
  assert.strictEqual(object.func(), 'func');
  assert.deepStrictEqual(Object.getOwnPropertyDescriptor(object, 'func'), { value: func, writable: true, enumerable: true, configurable: false });
}
assert.deepStrictEqual(Reflect.ownKeys(ns), ['Class', 'constant', 'default', 'func', 'legacy', 'variable', Symbol.toStringTag]);
assert.strictEqual(ns.legacy, undefined);
assert.match(inspect(ns), /constant: <uninitialized>/);

class Returns { constructor() { return ns; } }
class Writes extends Returns { constructor() { super(); super.constant = 1; } }
assert.throws(() => new Writes());

const read = (object) => { let last; for (let i = 0; i < 3000; i++) last = object.constant; return last; };
uninitialized(() => read(ns));
export const constant = 1;
assert.strictEqual(read(ns), 1);
assert.strictEqual(index.renamed, 1);
uninitialized(() => ns.variable);
uninitialized(() => Object.keys(ns));
export let variable = 2;
variable = 3;
assert.deepStrictEqual([ns.variable, read(ns)], [3, 1]);
export class Class {}
assert.strictEqual(index.Class, Class);
export default (function () {});
export var legacy = 4;
export function func() { return 'func'; }

assert.deepStrictEqual(Object.keys(ns), ['Class', 'constant', 'default', 'func', 'legacy', 'variable']);
assert.deepStrictEqual({ ...index }, { Class, func, renamed: 1 });
assert.deepStrictEqual(Object.getOwnPropertyDescriptor(ns, 'constant'), { value: 1, writable: true, enumerable: true, configurable: false });
assert.strictEqual(inspect(ns).includes('uninitialized'), false);
await null;
assert.deepStrictEqual(Object.values({ ...ns }).length, 6);
console.log('ok');
