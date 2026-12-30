const assert = require('node:assert');
const vm = require('node:vm');

const setup = `
  const text = () => [{ a: 1, n: { b: [2] } }, [1, { c: 3 }], { f() {}, m: Math.cos, k: 1 }, [Math.sin]].map((value) => JSON.stringify(value)).join(' ');
  const method = function () { return 'J'; };
  const holders = { object: Object.prototype, array: Array.prototype, function: Function.prototype };
  const store = (object, value) => { object.toJSON = value; };
  const plain = text();
  for (let i = 0; i < 200; i++) { text(); store({ a: i }, 1); store([], 1); store(function () {}, 1); }
`;

const plain = '{"a":1,"n":{"b":[2]}} [1,{"c":3}] {"k":1} [null]';
const marked = {
  object: '"J" "J" "J" "J"',
  array: '{"a":1,"n":{"b":"J"}} "J" {"k":1} "J"',
  function: '{"a":1,"n":{"b":[2]}} [1,{"c":3}] {"f":"J","m":"J","k":1} ["J"]',
};

const ways = {
  store: 'store(holder, method)',
  direct: 'holder.toJSON = method',
  computed: "holder[['toJSON'][0]] = method",
  reflect: "Reflect.set(holder, 'toJSON', method)",
  assign: 'Object.assign(holder, { toJSON: method })',
  define: "Object.defineProperty(holder, 'toJSON', { value: method, configurable: true })",
  defines: 'Object.defineProperties(holder, { toJSON: { value: method, configurable: true } })',
  getter: "Object.defineProperty(holder, 'toJSON', { get() { return method; }, configurable: true })",
  legacyGetter: "holder.__defineGetter__('toJSON', () => method)",
  proxy: 'new Proxy(holder, {}).toJSON = method',
  with: "Function('holder', 'method', 'with (holder) { this.x = 1; } with ({ holder }) { holder.toJSON = method; }').call({}, holder, method)",
  evaluated: "(0, eval)('(holder, method) => { holder.toJSON = method; }')(holder, method)",
};

for (const [way, code] of Object.entries(ways)) {
  for (const holder of ['object', 'array', 'function']) {
    const context = vm.createContext({});
    vm.runInContext(setup, context);
    const run = (source) => vm.runInContext(source, context);
    assert.strictEqual(run('text()'), plain, `${way} ${holder} before`);
    run(`{ const holder = holders.${holder}; ${code}; }`);
    for (let i = 0; i < 3; i++) assert.strictEqual(run('text()'), marked[holder], `${way} ${holder}`);
    assert.strictEqual(JSON.stringify({ a: [1] }), '{"a":[1]}');
    run(`delete holders.${holder}.toJSON`);
    assert.strictEqual(run('text()'), plain, `${way} ${holder} deleted`);
    run(`{ const holder = holders.${holder}; ${code}; }`);
    assert.strictEqual(run('text()'), marked[holder], `${way} ${holder} again`);
  }
}

for (const holder of ['array', 'function']) {
  for (const set of ['Object.setPrototypeOf(holder, parent)', 'Reflect.setPrototypeOf(holder, parent)', 'holder.__proto__ = parent']) {
    for (const parent of ['{ toJSON: method }', '{}', 'new Proxy({}, { get: (target, key) => key === "toJSON" ? method : undefined })']) {
      const context = vm.createContext({});
      vm.runInContext(setup, context);
      vm.runInContext(`{ const holder = holders.${holder}; globalThis.parent = ${parent}; ${set}; }`, context);
      if (parent === '{}') {
        assert.strictEqual(vm.runInContext('text()', context), plain);
        vm.runInContext('parent.toJSON = method', context);
      }
      assert.strictEqual(vm.runInContext('text()', context), marked[holder], `${holder} ${set} ${parent}`);
    }
  }
}

for (const holder of ['object', 'array', 'function']) {
  const context = vm.createContext({});
  vm.runInContext(setup, context);
  const prototype = vm.runInContext(`holders.${holder}`, context);
  prototype.toJSON = () => 'J';
  assert.strictEqual(vm.runInContext('text()', context), marked[holder], `${holder} from outside`);
  assert.strictEqual(JSON.stringify([{ a: 1 }]), '[{"a":1}]');
}

const during = (value) => {
  const context = vm.createContext({});
  vm.runInContext(setup, context);
  return vm.runInContext(`JSON.stringify(${value})`, context);
};
assert.strictEqual(during('{ first: { a: 1 }, get change() { Object.prototype.toJSON = method; return 1; }, last: { a: 1 }, list: [1] }'), '{"first":{"a":1},"change":1,"last":"J","list":"J"}');
assert.strictEqual(during('[[1], { toJSON() { Array.prototype.toJSON = method; return 2; } }, [1], { a: [1] }]'), '[[1],2,"J",{"a":"J"}]');
assert.strictEqual(during('{ f() {}, get change() { Function.prototype.toJSON = method; return 1; }, g() {}, h: Math.cos }'), '{"change":1,"g":"J","h":"J"}');
assert.strictEqual(during('{ a: [1], get change() { Object.setPrototypeOf(Array.prototype, { toJSON: method }); return 1; }, b: [1] }'), '{"a":[1],"change":1,"b":"J"}');

const outer = vm.createContext({ cosine: Math.cos, inner: [1], object: { a: 1 } });
assert.strictEqual(vm.runInContext("Function.prototype.toJSON = Array.prototype.toJSON = () => 'J'; JSON.stringify({ cosine, inner, object, own: Math.cos, list: [1] })", outer), '{"inner":[1],"object":{"a":1},"own":"J","list":"J"}');

BigInt.prototype.toJSON = String.prototype.toJSON = function () { return `${typeof this}`; };
assert.strictEqual(JSON.stringify({ a: 1n, b: 's', c: [1] }), '{"a":"object","b":"s","c":[1]}');
delete BigInt.prototype.toJSON;
delete String.prototype.toJSON;

console.log('ok');
