const assert = require('node:assert');
const vm = require('node:vm');

const pool = [
  ...Object.getOwnPropertyNames(Math).map((name) => Math[name]),
  ...Object.getOwnPropertyNames(Array.prototype).map((name) => Array.prototype[name]),
  ...Object.getOwnPropertyNames(String.prototype).filter((name) => name !== 'constructor').map((name) => String.prototype[name]),
].filter((value) => typeof value === 'function' && value !== Array);
const next = () => pool.shift();
const key = (name) => name;
const symbol = Symbol('symbol');

for (const name of ['hasOwnProperty', 'isPrototypeOf', 'toString', 'call', '__proto__']) assert.ok(next()[key(name)], name);
assert.strictEqual(next().__proto__, Function.prototype);
assert.strictEqual(next()[key('missing')], undefined);

const target = next();
assert.strictEqual(Object.assign(target, { a: 1, 5: 2, [symbol]: 3 }), target);
assert.deepStrictEqual([target.a, target[5], target[symbol]], [1, 2, 3]);
assert.deepStrictEqual({ ...target }, { 5: 2, a: 1, [symbol]: 3 });
assert.deepStrictEqual(Object.assign({}, target), { 5: 2, a: 1, [symbol]: 3 });
const { a, ...rest } = target;
assert.deepStrictEqual(rest, { 5: 2, [symbol]: 3 });
assert.deepStrictEqual({ ...next() }, {});

const accessor = next();
let written;
for (const name of ['value', symbol]) {
  Object.defineProperty(accessor, name, {
    configurable: true, enumerable: true, get() { return this === accessor; }, set() { written = this; },
  });
  assert.strictEqual(accessor[name], true);
  assert.strictEqual(accessor[key(name)], true);
  assert.strictEqual(Reflect.get(accessor, name), true);
  assert.strictEqual({ ...accessor }[name], true);
  assert.strictEqual(Object.assign({}, accessor)[name], true);
  for (const write of [() => { accessor[name] = 1; }, () => Reflect.set(accessor, name, 1), () => Object.assign(accessor, { [name]: 1 })]) {
    written = undefined;
    write();
    assert.strictEqual(written, accessor);
  }
}
assert.strictEqual(accessor.value, true);
assert.deepStrictEqual(Object.values(accessor), [true]);

const defined = next();
assert.strictEqual(Object.defineProperties(defined, { x: { value: 1, enumerable: true } }), defined);
assert.strictEqual(defined.x, 1);
assert.deepStrictEqual(Object.keys(Object.getOwnPropertyDescriptors(defined)).sort(), ['length', 'name', 'x']);
assert.deepStrictEqual(Object.keys(Object.getOwnPropertyDescriptors(next())).sort(), ['length', 'name']);
assert.throws(() => Object.defineProperties(5, {}), TypeError);

const prototype = { inherited: 1, self() { return this; } };
for (const set of [(value) => assert.strictEqual(Object.setPrototypeOf(value, prototype), value), (value) => { value.__proto__ = prototype; }, (value) => assert.ok(Reflect.setPrototypeOf(value, prototype))]) {
  const value = next();
  set(value);
  assert.strictEqual(Object.getPrototypeOf(value), prototype);
  assert.strictEqual(value.inherited, 1);
  assert.strictEqual(value[key('inherited')], 1);
  assert.strictEqual(value.self(), value);
  assert.strictEqual(value.call, undefined);
}

const scope = next();
scope.scoped = 7;
assert.strictEqual(Function('scope', 'with (scope) { scoped++; return scoped; }')(scope), 8);
assert.strictEqual(scope.scoped, 8);

const json = next();
json.toJSON = function (name) { return [this === json, name]; };
assert.strictEqual(JSON.stringify({ json, plain: next(), list: [next()] }), '{"json":[true,"json"],"list":[null]}');
for (let i = 0; i < 3; i++) {
  assert.strictEqual(JSON.stringify({ f() {}, g: isNaN }), '{}');
  Function.prototype.toJSON = function () { return this.name; };
  assert.strictEqual(JSON.stringify({ f() {}, g: isNaN }), '{"f":"f","g":"isNaN"}');
  const context = vm.runInNewContext('JSON.stringify({ f() {}, g: isNaN })');
  assert.strictEqual(context, '{}');
  delete Function.prototype.toJSON;
}

for (const [value, name] of [[5, 'Number'], ['ab', 'String'], [true, 'Boolean'], [5n, 'BigInt'], [symbol, 'Symbol']]) {
  const object = Object.assign(value, { a: 1 });
  assert.strictEqual(typeof object, 'object');
  assert.strictEqual(Object.getPrototypeOf(object), globalThis[name].prototype);
  assert.strictEqual(object.a, 1);
  assert.strictEqual(object.valueOf(), value);
}
assert.throws(() => Object.assign('ab', { 0: 'z' }), TypeError);
for (const value of [null, undefined]) assert.throws(() => Object.assign(value, {}), TypeError);

console.log('ok');
