const assert = require('node:assert');
const vm = require('node:vm');

let seen;
const note = (name) => (target, key, ...rest) => {
  if (typeof key === 'string') seen = key;
  return Reflect[name](target, key, ...rest);
};
const traps = Object.fromEntries(['get', 'has', 'deleteProperty', 'defineProperty', 'getOwnPropertyDescriptor'].map((name) => [name, note(name)]));
const proxy = new Proxy({ inWith: 0 }, { ...traps, set(target, key, value) { seen = key; target[key] = value; return true; } });
const child = Object.create(proxy);
const putInWith = new Function('proxy', 'with (proxy) { inWith = 1; }');

const check = (name, use) => {
  seen = undefined;
  use();
  assert.strictEqual(seen, name);
};

for (let i = 0; i < 60; i++) {
  const name = 'name' + i;
  check('field', () => { proxy.field = i; });
  check('added', () => { proxy.added += i; });
  check('target', () => { ({ value: proxy.target } = { value: i }); });
  check('inherited', () => { child.inherited = i; });
  check('inWith', () => putInWith(proxy));
  check(String(i), () => { proxy[i] = i; });
  check(String(i), () => { child[i] = i; });
  check(String(i + 0.5), () => { proxy[i + 0.5] = i; });
  check(name, () => { proxy[name] = i; });
  check(name, () => { child['name' + i] = i; });
  check('true', () => { assert.ok(!(true in proxy)); });
  check(String(i + 0.25), () => { assert.ok(!(i + 0.25 in proxy)); });
  check(name + '?', () => { assert.ok(!(name + '?' in child)); });
  check('read', () => proxy.read);
  check('gone', () => delete proxy.gone);

  const context = vm.createContext({});
  vm.runInContext('globalThis.shared = { value: 1 };', context);
  assert.deepStrictEqual(Object.keys(context), ['shared']);
  assert.strictEqual(vm.runInContext('shared.value', context), 1);
}

console.log('ok');
