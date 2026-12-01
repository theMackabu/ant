const assert = require('node:assert');

const sym = Symbol('key');
const key = 'b';

function describe(object, name) {
  const { get, set, value, ...flags } = Object.getOwnPropertyDescriptor(object, name);
  return { ...flags, kind: get || set ? 'accessor' : 'data', value: typeof value === 'function' ? value() : value };
}

const data = { writable: true, enumerable: true, configurable: true, kind: 'data' };
const method = { writable: true, enumerable: false, configurable: true, kind: 'data' };

for (let round = 0; round < 400; round++) {
  assert.deepStrictEqual(describe({ get b() { return 1; }, b: 3 }, 'b'), { ...data, value: 3 });
  assert.deepStrictEqual(describe({ set b(v) {}, b: 3 }, 'b'), { ...data, value: 3 });
  assert.deepStrictEqual(describe({ get b() { return 1; }, set b(v) {}, b: 3 }, 'b'), { ...data, value: 3 });
  assert.deepStrictEqual(describe({ get b() { return 1; }, ['b']: 4 }, 'b'), { ...data, value: 4 });
  assert.deepStrictEqual(describe({ get [key]() { return 1; }, [key]: 8 }, 'b'), { ...data, value: 8 });
  assert.deepStrictEqual(describe({ get b() { return 1; }, b() { return 5; } }, 'b'), { ...data, value: 5 });
  assert.deepStrictEqual(describe({ get 1() { return 1; }, 1: 7 }, '1'), { ...data, value: 7 });
  assert.deepStrictEqual(describe({ get [sym]() { return 1; }, [sym]: 2 }, sym), { ...data, value: 2 });
  assert.strictEqual({ b: 3, get b() { return 1; } }.b, 1);
  assert.deepStrictEqual(Object.keys({ a: 1, get b() { return 1; }, c: 2, b: 3 }), ['a', 'b', 'c']);

  class Methods {
    get b() { return 1; }
    a() {}
    b() { return 2; }
    get [sym]() { return 1; }
    [sym]() { return 4; }
    static get q() { return 1; }
    static q() { return 3; }
    static name() { return 'n'; }
  }
  assert.deepStrictEqual(Object.getOwnPropertyNames(Methods.prototype), ['constructor', 'b', 'a']);
  assert.deepStrictEqual(describe(Methods.prototype, 'b'), { ...method, value: 2 });
  assert.deepStrictEqual(describe(Methods.prototype, sym), { ...method, value: 4 });
  assert.deepStrictEqual(describe(Methods, 'q'), { ...method, value: 3 });
  assert.deepStrictEqual(describe(Methods, 'name'), { ...method, value: 'n' });

  class Accessors { b() { return 2; } get b() { return 1; } }
  assert.strictEqual(new Accessors().b, 1);
}

console.log('ok');
