const assert = require('node:assert');
const vm = require('node:vm');

const realm = () => vm.runInContext('this', vm.createContext({}));
const other = realm();
const C = new other.Function();
C.prototype = null;

const natives = {
  RegExp: [], Map: [], Set: [], WeakMap: [], Array: [], Error: [], TypeError: [], Date: [], Object: [],
  Boolean: [], Number: [], String: [], ArrayBuffer: [], SharedArrayBuffer: [], Uint8Array: [],
  DataView: [new ArrayBuffer(1)], Promise: [() => {}], WeakRef: [{}], Function: [],
};
for (const [name, args] of Object.entries(natives)) {
  const made = Reflect.construct(globalThis[name], args, C);
  assert.strictEqual(Object.getPrototypeOf(made), other[name].prototype, name);
}

const GeneratorFunction = Object.getPrototypeOf(function* () {}).constructor;
const OtherGeneratorFunction = Object.getPrototypeOf(other.eval('(function* () {})')).constructor;
assert.strictEqual(Object.getPrototypeOf(Reflect.construct(GeneratorFunction, [], C)), OtherGeneratorFunction.prototype);

class Plain {}
function Old() {}
class Derived extends Map {}
assert.strictEqual(Object.getPrototypeOf(Reflect.construct(Plain, [], C)), other.Object.prototype);
assert.strictEqual(Object.getPrototypeOf(Reflect.construct(Old, [], C)), other.Object.prototype);
assert.strictEqual(Object.getPrototypeOf(Reflect.construct(Derived, [], C)), other.Map.prototype);

const Foreign = other.Function('return function G() {}')();
Foreign.prototype = 1;
assert.strictEqual(Object.getPrototypeOf(new Foreign()), other.Object.prototype);

assert.strictEqual(Object.getPrototypeOf(Reflect.construct(Map, [], C.bind(null))), other.Map.prototype);
assert.strictEqual(Object.getPrototypeOf(Reflect.construct(Map, [], new Proxy(C, {}))), other.Map.prototype);

const r1 = realm(), r2 = realm(), r3 = realm(), r4 = realm();
const target = new r1.Function();
target.prototype = 1;
const twice = r3.Function.prototype.bind.call(r2.Function.prototype.bind.call(target));
assert.strictEqual(Object.getPrototypeOf(Reflect.construct(r4.Object, [], twice)), r1.Object.prototype);
assert.strictEqual(Object.getPrototypeOf(Reflect.construct(r4.Map, [], twice)), r1.Map.prototype);

const revocable = other.Proxy.revocable(function () {}, { get() { revocable.revoke(); } });
assert.throws(() => new revocable.proxy(), TypeError);

class Local extends Map {}
assert.strictEqual(Object.getPrototypeOf(Reflect.construct(Map, [], Local)), Local.prototype);
function NoProto() {}
NoProto.prototype = 5;
assert.strictEqual(Object.getPrototypeOf(Reflect.construct(Map, [], NoProto)), Map.prototype);
assert.strictEqual(Object.getPrototypeOf(new NoProto()), Object.prototype);
assert.strictEqual(String(Object), 'function Object() { [native code] }');

console.log('construct realm fallback ok');
