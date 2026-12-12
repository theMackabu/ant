import assert from 'node:assert';

const settled = promise => promise.then(value => ['fulfilled', value], error => ['rejected', error.message]);
const failure = message => Promise.reject(new Error(message));

assert.deepStrictEqual(await settled(Promise.race([Promise.resolve(1), failure('late')])), ['fulfilled', 1]);
assert.deepStrictEqual(await settled(Promise.race([1, failure('late')])), ['fulfilled', 1]);
assert.deepStrictEqual(await settled(Promise.race([Promise.resolve(1), failure('mid'), Promise.resolve(3)])), ['fulfilled', 1]);
assert.deepStrictEqual(await settled(Promise.race([failure('early'), Promise.resolve(2)])), ['rejected', 'early']);

class Derived extends Promise {}
assert.deepStrictEqual(await settled(Derived.race([Derived.resolve(1), Derived.reject(new Error('late'))])), ['fulfilled', 1]);

const order = [];
const fulfilled = Promise.resolve();
const rejected = failure('handled');
fulfilled.then(() => order.push('fulfilled'));
rejected.catch(() => order.push('rejected'));
await new Promise(resolve => setTimeout(resolve, 1));
assert.deepStrictEqual(order, ['fulfilled', 'rejected']);

console.log('promise reaction order ok');
