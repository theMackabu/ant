import assert from 'node:assert';

class Default extends Promise {}
class Deeper extends Default {}
class Field extends Default { field = 5; }
class Counted extends Promise { constructor(executor) { super(executor); this.count = 1; } }

for (const Type of [Default, Deeper, Field, Counted]) {
  const derived = Type.resolve(1).then((x) => x + 1);
  assert.strictEqual(Object.getPrototypeOf(derived), Type.prototype);
  assert.strictEqual(derived.field, Type === Field ? 5 : undefined);
  assert.strictEqual(derived.count, Type === Counted ? 1 : undefined);
  assert.strictEqual(await derived, 2);
  assert.strictEqual(await Type.reject('no').catch((reason) => reason), 'no');

  const { promise, resolve, reject } = Type.withResolvers();
  resolve(4);
  reject(5);
  assert.strictEqual(Object.getPrototypeOf(promise), Type.prototype);
  assert.strictEqual(await promise, 4);
  assert.deepStrictEqual(await Type.all([1, Type.resolve(2), Promise.resolve(3)]), [1, 2, 3]);
}
assert.throws(() => Promise.withResolvers.call({}), TypeError);
assert.throws(() => (0, Promise.withResolvers)(), TypeError);

const viaBound = Promise.resolve(1);
viaBound.constructor = { [Symbol.species]: Default.bind(null) };
assert.ok(viaBound.then() instanceof Default);

const reparented = Default.resolve(1);
Object.setPrototypeOf(Default, Counted);
assert.strictEqual(reparented.then().count, 1);
Object.setPrototypeOf(Default, Promise);
assert.strictEqual(reparented.then().count, undefined);

let saved;
class Leaky extends Promise {
  constructor(executor) { super((resolve, reject) => { saved = resolve; executor(resolve, reject); }); }
}
const early = Leaky.resolve(1).then((x) => x + 1);
saved('early');
assert.strictEqual(await early, 'early');

let executor, second;
class Reused extends Promise {
  constructor(given) { super(given); executor = given; second = new Promise(given).catch((error) => error.name); }
}
const reused = Reused.resolve(1).then((x) => x + 1);
assert.throws(() => executor(1, 2), TypeError);
assert.deepStrictEqual([await second, await reused], ['TypeError', 2]);

let replacement;
class Replaced extends Promise { constructor(given) { super(given); if (replacement) return replacement; } }
const source = Replaced.resolve(1);
replacement = Promise.resolve('other');
assert.strictEqual(source.then(), replacement);
replacement = undefined;

const order = [];
for (const [name, Type] of [['default', Default], ['counted', Counted], ['plain', Promise]])
  Type.resolve().then(() => order.push(`${name} 1`)).then(() => Type.resolve()).then(() => order.push(`${name} 2`));
await new Promise((resolve) => setTimeout(resolve, 1));
assert.deepStrictEqual(order, ['default 1', 'counted 1', 'plain 1', 'default 2', 'counted 2', 'plain 2']);

for (let i = 0; i < 3000; i++) {
  assert.strictEqual(await Counted.resolve(i).then((x) => x + 1), i + 1);
  assert.strictEqual(await Default.resolve(i).then(() => { throw i; }).catch((x) => x), i);
}
console.log('ok');
